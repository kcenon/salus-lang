"""Crash the journaled public TCP receiver at each durability boundary and restart it.

Every crash is an abrupt SIGKILL of the receiver's whole process group, taken
at a point the test observes directly (a blocked fixture request or a marker
written by a test-only wrapper), never at a guessed instant.
"""
import argparse
from contextlib import closing
import copy
import json
import os
from pathlib import Path
import re
import select
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_network import END, M2, ROOT, SALUS, START, Fixture

sys.path.insert(0, str(M2))
import compare
from a01_journal import Journal, JournalError

RECEIVER = M2 / "tcp_transport.py"
FHIR_TIMEOUT = "5"
READY_WAIT = 25.0
STOP_WAIT = 20.0
EVENT_WAIT = 12.0
JOURNAL_IN_USE, JOURNAL_MISMATCH = 5, 6
ACCEPTED = b"\rMSA|AA|IN-A01-01\r"

# The test child pauses just before SQLite runs COMMIT or just after finish()
# returns. The marker contains the exact ACK planned by the real worker.
WRAPPER_SOURCE = r'''
import os
from pathlib import Path
import runpy
import sys
import threading

receiver, marker, boundary = sys.argv[1:4]
sys.path.insert(0, str(Path(receiver).resolve().parent))
import a01_journal

_original = a01_journal.Journal.finish


def finish(self, intent):
    def pause():
        partial = marker + ".partial"
        with open(partial, "wb") as handle:
            handle.write(intent.ack)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(partial, marker)
        threading.Event().wait(60)
        os._exit(70)
    if boundary == "during_commit":
        self.db.set_trace_callback(lambda sql: pause() if sql == "COMMIT" else None)
    _original(self, intent)
    if boundary == "after_commit":
        pause()


a01_journal.Journal.finish = finish
sys.argv = [receiver] + sys.argv[4:]
runpy.run_path(receiver, run_name="__main__")
'''

RUST = None
WRAPPER = None
MESSAGE = None
WORKERS = []
FHIR_BASE = None


def setUpModule():
    global RUST, WRAPPER, MESSAGE
    tmp = tempfile.TemporaryDirectory(prefix="m2-restart-")
    unittest.addModuleCleanup(tmp.cleanup)
    work = Path(tmp.name)
    RUST = work / "a01-rust"
    subprocess.run(["rustc", "--edition=2021", M2 / "processor.rs", "-o", RUST], check=True, timeout=60)
    subprocess.run(["make", "-s", "-C", ROOT / "compiler/prototype", "all"],
                   check=True, stdout=subprocess.PIPE, timeout=300)
    native = work / "admission"
    source = M2 / "admission.sal"
    subprocess.run([SALUS, "build", "-o", native, source], check=True, timeout=60)
    WORKERS[:] = [("rust", [RUST, "--worker"]), ("ast", [SALUS, "run", "--engine", "ast", source]),
                  ("mir", [SALUS, "run", "--engine", "mir", source]), ("native", [native])]
    WRAPPER = work / "finish_wrapper.py"
    WRAPPER.write_text(WRAPPER_SOURCE, encoding="utf-8")
    MESSAGE = json.loads((M2 / "examples/reference.json").read_bytes())["inputs"][0].encode()


def kill_group(proc):
    """SIGKILL the whole session/process group and wait, bounded."""
    if proc.poll() is None:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    proc.wait(timeout=STOP_WAIT)


class Receiver:
    def __init__(self, test, journal, base, worker, marker=None, point=None):
        test.started += 1
        self.capture = Path(tempfile.mkdtemp(prefix="capture-", dir=test.root))
        self.stderr_path = test.root / ("receiver-%d.stderr" % test.started)
        argv = [sys.executable, "-IB"]
        argv += [str(WRAPPER), str(RECEIVER), str(marker), point] if marker else [str(RECEIVER)]
        argv += ["--journal", str(journal), str(self.capture), base, FHIR_TIMEOUT, *map(str, worker)]
        with open(self.stderr_path, "wb") as err:
            self.proc = subprocess.Popen(argv, cwd=test.root, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         stderr=err, start_new_session=True)
        self.test = test
        test.addCleanup(self.stop)

    def diag(self):
        try:
            return self.stderr_path.read_text("utf-8", "replace")[-4000:]
        except OSError:
            return ""

    def wait_ready(self):
        """Return the listening address, or None if stdout closed without READY."""
        deadline = time.monotonic() + READY_WAIT
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                self.test.fail("no READY within %ss: %s" % (READY_WAIT, self.diag()))
            if select.select([self.proc.stdout], [], [], left)[0]:
                line = self.proc.stdout.readline()
                break
        if not line:
            return None
        match = re.fullmatch(rb"READY (\d+)\n", line)
        self.test.assertIsNotNone(match, line)
        return ("127.0.0.1", int(match.group(1)))

    def ready(self):
        address = self.wait_ready()
        self.test.assertIsNotNone(address, "exited before READY (%s): %s" % (self.proc.poll(), self.diag()))
        return address

    def refused(self, code):
        self.test.assertIsNone(self.wait_ready(), "READY despite expected refusal")
        try:
            returncode = self.proc.wait(timeout=STOP_WAIT)
        except subprocess.TimeoutExpired:
            self.test.fail("refusing receiver did not exit")
        self.test.assertEqual(returncode, code, self.diag())
        self.test.assertEqual(list(self.capture.iterdir()), [])

    def finish(self):
        self.proc.stdin.close()
        try:
            return self.proc.wait(timeout=STOP_WAIT)
        except subprocess.TimeoutExpired:
            self.test.fail("receiver did not stop after closing control input")

    def kill(self):
        self.test.assertIsNone(self.proc.poll(), "receiver exited before the crash point: " + self.diag())
        kill_group(self.proc)
        self.test.assertEqual(self.proc.returncode, -signal.SIGKILL)

    def audit(self):
        return json.loads((self.capture / "audit.json").read_bytes())

    def stop(self):
        if self.proc.poll() is None:
            kill_group(self.proc)
        for stream in (self.proc.stdin, self.proc.stdout):
            try:
                if stream:
                    stream.close()
            except OSError:
                pass


class CrashRestart(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="restart-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.state = self.root / "state"   # journal lives apart from every capture
        self.state.mkdir()
        self.started = 0

    def fixture(self):
        http = Fixture()
        self.addCleanup(http.close)
        return http

    def start(self, journal, base, worker, marker=None, point=None):
        return Receiver(self, journal, base, worker, marker, point)

    def exchange(self, address, *messages):
        with socket.create_connection(address, timeout=STOP_WAIT) as sock:
            sock.sendall(b"".join(START + m + END for m in messages))
            sock.shutdown(socket.SHUT_WR)
            return self.drain(sock)

    def send(self, address, *messages):
        raw = self.exchange(address, *messages)
        self.assertTrue(raw.startswith(START) and raw.endswith(END), raw)
        acks = [frame.removeprefix(START) for frame in raw[:-len(END)].split(END)]
        self.assertEqual(len(acks), len(messages), raw)
        return acks

    def drain(self, sock):
        sock.settimeout(STOP_WAIT)
        data = b""
        try:
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                data += chunk
        except ConnectionResetError:
            pass
        return data

    def wait_for_file(self, path, receiver):
        deadline = time.monotonic() + EVENT_WAIT
        while not path.exists():
            if receiver.proc.poll() is not None:
                self.fail("receiver exited before local commit: " + receiver.diag())
            if time.monotonic() > deadline:
                self.fail("local commit marker never appeared")
            time.sleep(0.02)

    def crash(self, name, worker, point):
        expected = json.loads((M2 / "examples/reference.json").read_bytes())
        if FHIR_BASE:
            from hapi_relay import HapiRelay
            http = HapiRelay(FHIR_BASE)
            self.addCleanup(http.close)
        else:
            http = self.fixture()
        journal = self.state / ("%s-%s.journal" % (name, point))
        marker = self.root / ("ack-%s.marker" % name) if point in ("during_commit", "after_commit") else None
        rx = self.start(journal, http.base, worker, marker, point)
        address = rx.ready()
        if marker is None:
            http.action = point
        with socket.create_connection(address, timeout=STOP_WAIT) as peer:
            peer.sendall(START + MESSAGE + END)
            if marker is None:
                self.assertTrue(http.entered.wait(EVENT_WAIT), "fixture boundary never reached: " + rx.diag())
            else:
                self.wait_for_file(marker, rx)
            rx.kill()
            http.release.set()
            self.assertEqual(self.drain(peer), b"", "ACK escaped before the crash")
        self.assertTrue(journal.exists(), "nothing was durably staged")
        if point == "before_lookup":
            self.assertEqual((http.puts, http.rows), ([], {}))
        else:
            self.assertEqual(len(http.puts), 1)
            self.assertEqual(len(http.rows), 1)
        if point == "during_commit":
            # Let the new receiver be the first SQLite connection after SIGKILL.
            self.assertGreater(Path(str(journal) + "-journal").stat().st_size, 0)
            planned_ack = marker.read_bytes()
        else:
            with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                pending = db.execute("SELECT request, ack FROM intents").fetchall()
                recorded = db.execute("SELECT count(*) FROM audit").fetchone()[0]
                if point == "after_commit":
                    self.assertEqual((pending, recorded), ([], 1))
                    planned_ack = marker.read_bytes()
                else:
                    self.assertEqual((len(pending), recorded), (1, 0))
                    self.assertEqual(pending[0][0], MESSAGE)
                    planned_ack = pending[0][1]

        audits = []
        for send_retry in (False, True, True):
            rx = self.start(journal, http.base, worker)
            address = rx.ready()
            self.assertEqual(len(http.puts), 1)
            rid, = http.rows
            if send_retry:
                self.assertEqual(self.send(address, MESSAGE, MESSAGE), [planned_ack, planned_ack])
            self.assertEqual(rx.finish(), 0, rx.diag())
            saved, = json.loads((rx.capture / "patients.json").read_bytes())
            self.assertEqual((saved["id"], saved["meta"]["versionId"]), (rid, "1"))
            gold = expected["patients"]["case-a"]
            self.assertEqual(compare.normalize_patient(saved, {rid: "case-a"}),
                             compare.normalize_patient(gold, {gold["id"]: "case-a"}))
            event, = rx.audit()
            body = copy.deepcopy(expected["audit"][0]["body"])
            body["subject"]["reference"] = "Patient/" + rid
            self.assertEqual(event["body"], body)
            audits.append(event)
        self.assertEqual(audits, [audits[0]] * 3)
        self.assertEqual(http.puts, [rid])
        if FHIR_BASE:
            self.assertEqual(http.versions(rid), ["1"])

    def test_kill_after_staging_before_first_put(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "before_lookup")

    def test_kill_after_http_store_before_response(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "after_store")

    def test_kill_after_local_commit_before_tcp_ack(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "after_commit")

    def test_kill_inside_local_receipt_and_audit_transaction(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "during_commit")

    def test_conflicting_store_row_is_not_overwritten_on_recovery(self):
        worker = [RUST, "--worker"]
        http = self.fixture()
        journal = self.state / "conflict.journal"
        rx = self.start(journal, http.base, worker)
        address = rx.ready()
        http.action = "after_store"
        with socket.create_connection(address, timeout=STOP_WAIT) as peer:
            peer.sendall(START + MESSAGE + END)
            self.assertTrue(http.entered.wait(EVENT_WAIT), rx.diag())
            rx.kill()
            http.release.set()
            self.assertEqual(self.drain(peer), b"")
        rid, = http.rows
        conflicting = copy.deepcopy(http.rows[rid])
        conflicting["active"] = not conflicting["active"] if "active" in conflicting else False
        conflicting["meta"].update(versionId="2", lastUpdated="2026-11-19T11:00:00+09:00")
        http.rows[rid] = copy.deepcopy(conflicting)
        puts = list(http.puts)

        rx = self.start(journal, http.base, worker)
        address = rx.ready()
        rejected, = self.send(address, MESSAGE)
        self.assertIn(b"\rMSA|AR|IN-A01-01\r", rejected)
        self.assertEqual(rx.finish(), 4, rx.diag())
        self.assertEqual(list(rx.capture.iterdir()), [])
        self.assertEqual(http.rows[rid], conflicting)
        self.assertEqual(http.puts, puts)

    def test_lock_excludes_second_receiver_and_is_released_by_kill(self):
        worker = [RUST, "--worker"]
        http = self.fixture()
        journal = self.state / "lock.journal"
        holder = self.start(journal, http.base, worker)
        address = holder.ready()
        self.start(journal, http.base, worker).refused(JOURNAL_IN_USE)
        ack, = self.send(address, MESSAGE)
        self.assertIn(ACCEPTED, ack)
        holder.kill()
        successor = self.start(journal, http.base, worker)
        replay, = self.send(successor.ready(), MESSAGE)
        self.assertEqual(replay, ack)
        self.assertEqual(successor.finish(), 0, successor.diag())
        self.assertEqual(len(http.puts), 1)
        self.assertEqual(http.rows[http.puts[0]]["meta"]["versionId"], "1")

    def test_public_cli_resumes_four_independent_receipts_across_runs(self):
        http = self.fixture()
        old = self.root / "first"
        new = self.root / "second"
        args = [sys.executable, "-IB", M2 / "rehearse.py", "--engine", "all", "--processor", RUST,
                "--fhir-base", http.base, "--timeout", "35", "--state-dir", self.state]
        for index, out in ((1, old), (8, new)):
            run = subprocess.run([*args, "--restart-after", str(index), "--output", out],
                                 capture_output=True, timeout=120)
            self.assertEqual((run.returncode, run.stderr), (0, b""), run.stdout)
            report = json.loads(run.stdout)
            self.assertEqual(report["status"], "equivalent")
            self.assertEqual(len(report["expected"]), 4)
            self.assertEqual(len(report["against_rust"]), 3)
            self.assertEqual(len(http.puts), 12)
        for engine in ("rust", "ast", "mir", "native"):
            a, b = [json.loads((out / (engine + ".json")).read_bytes()) for out in (old, new)]
            self.assertEqual(a["acks"][:4], b["acks"][:4])  # exact accepted receipts, including the duplicate
            self.assertEqual(a["patients"], b["patients"])
            self.assertEqual(a["audit"], b["audit"])
            self.assertEqual(len(a["audit"]), 3)
            self.assertTrue((self.state / "retry-and-rejection" / (engine + ".sqlite3")).is_file())
        invalid = subprocess.run([*args, "--restart-after", "9"], capture_output=True, timeout=10)
        self.assertEqual((invalid.returncode, json.loads(invalid.stdout)["reason"]), (2, "invalid_restart"))

    def test_pending_control_id_rejects_different_input(self):
        http = self.fixture()
        rx = self.start(self.state / "pending", http.base, [RUST, "--worker"])
        address = rx.ready()
        http.action = "unavailable"
        rejected, = self.send(address, MESSAGE)
        self.assertIn(b"\rMSA|AR|IN-A01-01\r", rejected)
        self.assertEqual(self.exchange(address, MESSAGE.replace(b"TEST-001", b"TEST-002")), b"")
        self.assertEqual(http.puts, [])
        accepted, = self.send(address, MESSAGE)
        self.assertIn(ACCEPTED, accepted)
        self.assertEqual(rx.finish(), 0)
        self.assertEqual(len(rx.audit()), 1)
        self.assertEqual(len(http.puts), 1)

    def test_worker_cannot_accept_without_a_committed_receipt_or_staged_audit(self):
        http = self.fixture()
        worker = self.root / "incomplete.py"
        worker.write_text(
            "import sys\n"
            "raw = sys.stdin.buffer.readline()[:-1]\n"
            "sys.stdin.buffer.readline()\n"
            "ack = b'MSH|fixture\\rMSA|AA|IN-A01-01\\r'\n"
            "out = sys.stdout.buffer\n"
            "if sys.argv[1] == 'no-audit':\n"
            "    out.write(b'PUT\\tmsg:test\\t' + raw + b'\\t' + ack + b'\\n')\n"
            "    out.write(b'PATIENT\\t{\"resourceType\":\"Patient\",\"id\":\"pt-x\"}\\n')\n"
            "out.write(b'ACK\\t' + ack + b'\\n')\n")
        for fault in ("no-receipt", "no-audit"):
            with self.subTest(fault=fault):
                rx = self.start(self.state / fault, http.base, [sys.executable, worker, fault])
                self.assertEqual(self.exchange(rx.ready(), MESSAGE), b"")
                self.assertEqual(rx.finish(), 0)
                self.assertEqual((http.puts, rx.audit()), ([], []))

    def test_missing_committed_patient_prevents_cached_acceptance(self):
        http = self.fixture()
        path = self.state / "missing"
        worker = [RUST, "--worker"]
        first = self.start(path, http.base, worker)
        accepted, = self.send(first.ready(), MESSAGE)
        self.assertIn(ACCEPTED, accepted)
        self.assertEqual(first.finish(), 0)
        rid, = http.rows
        saved = http.rows.pop(rid)
        self.start(path, http.base, worker).refused(8)
        http.rows[rid] = saved
        restored = self.start(path, http.base, worker)
        self.assertEqual(self.send(restored.ready(), MESSAGE), [accepted])
        self.assertEqual(restored.finish(), 0)
        self.assertEqual((http.puts, len(restored.audit())), ([rid], 1))

    def test_pending_work_survives_another_failed_recovery_without_a_resend(self):
        http = self.fixture()
        path = self.state / "outage"
        worker = [RUST, "--worker"]
        first = self.start(path, http.base, worker)
        address = first.ready()
        http.action = "unavailable"
        rejected, = self.send(address, MESSAGE)
        self.assertIn(b"\rMSA|AR|IN-A01-01\r", rejected)
        self.assertEqual(first.finish(), 4)
        http.action = "unavailable"
        second = self.start(path, http.base, worker)
        second.ready()
        self.assertIsNone(http.action)  # startup tried the pending write
        self.assertEqual(second.finish(), 4)
        self.assertEqual(http.puts, [])
        third = self.start(path, http.base, worker)
        third.ready()
        self.assertEqual(third.finish(), 0)
        self.assertEqual((len(http.puts), len(third.audit())), (1, 1))

    def test_unattempted_foreign_patient_is_preserved_and_retry_gets_new_id(self):
        http = self.fixture()
        path = self.state / "clash"
        worker = [RUST, "--worker"]
        first = self.start(path, http.base, worker)
        first.ready()
        self.assertEqual(first.finish(), 0)
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
            ordinal = int(db.execute("SELECT v FROM meta WHERE k='ordinal'").fetchone()[0])
        rid = "pt-" + str(ordinal + 1)
        foreign = {"resourceType": "Patient", "id": rid, "active": False}
        http.rows[rid] = copy.deepcopy(foreign)
        rx = self.start(path, http.base, worker)
        rejected, accepted = self.send(rx.ready(), MESSAGE, MESSAGE)
        self.assertIn(b"\rMSA|AR|IN-A01-01\r", rejected)
        self.assertIn(ACCEPTED, accepted)
        self.assertEqual(rx.finish(), 0)
        self.assertEqual(http.rows[rid], foreign)
        self.assertEqual(len(rx.audit()), 1)
        self.assertEqual(len(http.puts), 1)
        self.assertNotEqual(http.puts[0], rid)

    def test_finish_failure_rolls_back_receipt_audit_and_ownership_together(self):
        path = self.state / "atomic.sqlite3"
        ack = b"MSH|test\rMSA|AA|IN-A01-01\r"
        key, rid = b"msg:send:site:IN-A01-01", "pt-demo"
        writes = {key: MESSAGE + b"\t" + ack, b"patient:TEST-001": rid.encode()}
        patient = b'{"resourceType":"Patient","id":"pt-demo"}'
        rows = [b'{"body":{"event":"patient-registered"}}']
        with Journal(path, "test-atomic") as journal:
            staged = journal.stage(MESSAGE, writes, {rid: patient}, rows, ack)
            journal.mark_attempt(rid)
            journal.db.execute("CREATE TEMP TRIGGER stop_audit BEFORE INSERT ON audit "
                               "BEGIN SELECT RAISE(ABORT, 'interrupted audit'); END")
            with self.assertRaises(JournalError):
                journal.finish(staged)
            self.assertEqual(journal.db.execute("SELECT count(*) FROM kv").fetchone()[0], 0)
            self.assertEqual((journal.ownership(rid), journal.audit_rows(), journal.pending()),
                             ("attempted", [], [staged]))
        with Journal(path, "test-atomic") as reopened:
            reopened.finish(staged)
            reopened.finish(staged)
            self.assertEqual((reopened.lookup(key), reopened.audit_rows(), reopened.owned_ids(), reopened.pending()),
                             (writes[key], rows, {rid}, []))

    def test_unrelated_or_damaged_database_is_refused_without_modifying_it(self):
        http = self.fixture()
        file = self.state / "foreign.sqlite3"
        with closing(sqlite3.connect(file)) as db:
            db.execute("PRAGMA journal_mode=WAL")
            db.execute("CREATE TABLE unrelated(x TEXT)")
            db.execute("INSERT INTO unrelated VALUES ('original')")
            db.commit()
        before = file.read_bytes()
        self.start(file, http.base, [RUST, "--worker"]).refused(7)
        self.assertEqual(file.read_bytes(), before)
        with closing(sqlite3.connect(file)) as db:
            self.assertEqual(db.execute("PRAGMA journal_mode").fetchone(), ("wal",))
            self.assertEqual(db.execute("SELECT * FROM unrelated").fetchall(), [("original",)])
        damaged = self.state / "damaged.sqlite3"
        damaged.write_bytes(b"not a sqlite database")
        self.start(damaged, http.base, [RUST, "--worker"]).refused(7)
        self.assertEqual(damaged.read_bytes(), b"not a sqlite database")
        self.assertEqual(http.puts, [])

    def test_journal_is_bound_to_fhir_endpoint_and_worker(self):
        http, other = self.fixture(), self.fixture()
        artifact = self.root / "bin" / "a01-worker"
        artifact.parent.mkdir()
        shutil.copy2(RUST, artifact)
        worker = [artifact, "--worker"]
        journal = self.state / "bound.journal"
        rx = self.start(journal, http.base, worker)
        ack, = self.send(rx.ready(), MESSAGE)
        self.assertIn(ACCEPTED, ack)
        self.assertEqual(rx.finish(), 0, rx.diag())

        self.start(journal, other.base, worker).refused(JOURNAL_MISMATCH)
        # Same worker path, different artifact bytes (fresh inode, never executed).
        changed = artifact.with_name("changed")
        changed.write_bytes(RUST.read_bytes() + b"\0")
        os.chmod(changed, 0o755)
        os.replace(changed, artifact)
        self.start(journal, http.base, worker).refused(JOURNAL_MISMATCH)
        restored = artifact.with_name("restored")
        shutil.copy2(RUST, restored)
        os.replace(restored, artifact)
        for name, alternative in WORKERS[1:]:
            with self.subTest(worker=name):
                self.start(journal, http.base, alternative).refused(JOURNAL_MISMATCH)
        self.assertEqual((other.puts, other.reads), ([], []))

        rx = self.start(journal, http.base, worker)
        replay, = self.send(rx.ready(), MESSAGE)
        self.assertEqual(replay, ack)
        self.assertEqual(rx.finish(), 0, rx.diag())
        self.assertEqual(len(http.puts), 1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, usage="%(prog)s [--fhir-base URL] [-v] [TEST ...]")
    parser.add_argument("--fhir-base", help="also verify the crash boundaries against this dedicated loopback HAPI R4 server")
    options, remaining = parser.parse_known_args()
    FHIR_BASE = options.fhir_base
    unittest.main(argv=[sys.argv[0], *remaining])
