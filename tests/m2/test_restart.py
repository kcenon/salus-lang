"""저널링하는 공개 TCP 수신기를 각 내구성 경계에서 충돌시키고 다시 시작한다.

모든 충돌은 수신기의 전체 프로세스 그룹에 대한 갑작스러운 SIGKILL이며,
테스트가 직접 관찰하는 지점(차단된 픽스처 요청이나 테스트 전용 래퍼가 쓴
표지)에서 일어나고, 추측한 순간에는 절대 일어나지 않는다.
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
import stat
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

AUDIT_FAILURE_SQL = ("CREATE TEMP TRIGGER stop_audit BEFORE INSERT ON audit "
                     "BEGIN SELECT RAISE(ABORT, 'interrupted audit'); END")

# 테스트 자식은 커밋 경계에서 멈추거나 실제 감사 INSERT를 실패시킨다.
WRAPPER_SOURCE = r'''
import os
from pathlib import Path
import runpy
import sqlite3
import sys
import threading

receiver, marker, boundary = sys.argv[1:4]
sys.path.insert(0, str(Path(receiver).resolve().parent))
import a01_journal

_original = a01_journal.Journal.finish


def finish(self, intent):
    if boundary in ("finish_busy", "finish_commit_busy"):
        real_db = self.db
        path = real_db.execute("PRAGMA database_list").fetchone()[2]
        blocker = None
        timeout = real_db.execute("PRAGMA busy_timeout").fetchone()[0]
        phase = "begin"

        def track(sql):
            nonlocal phase
            if sql == "COMMIT":
                phase = "commit"

        class _CommitBusyDB:
            def __init__(self, inner):
                self._inner = inner

            def execute(self, sql, *args, **kwargs):
                if sql == "COMMIT":
                    nonlocal phase
                    phase = "commit"
                    err = sqlite3.OperationalError("database is locked")
                    if hasattr(sqlite3, "SQLITE_BUSY"):
                        err.sqlite_errorcode = sqlite3.SQLITE_BUSY
                    raise err
                return self._inner.execute(sql, *args, **kwargs)

            def __getattr__(self, name):
                return getattr(self._inner, name)

        try:
            if boundary == "finish_busy":
                blocker = sqlite3.connect(
                    Path(path).as_uri() + "?mode=rw",
                    uri=True,
                    isolation_level=None,
                    timeout=0,
                )
                blocker.execute("BEGIN IMMEDIATE")
            else:
                self.db = _CommitBusyDB(real_db)
            real_db.execute("PRAGMA busy_timeout=0")
            real_db.set_trace_callback(track)
            try:
                return _original(self, intent)
            except a01_journal.JournalError as exc:
                if isinstance(exc.__cause__, sqlite3.OperationalError):
                    Path(marker).write_text(f"{phase}: {exc.__cause__}", encoding="utf-8")
                raise
        finally:
            self.db = real_db
            real_db.set_trace_callback(None)
            if blocker is not None:
                blocker.close()
            real_db.execute(f"PRAGMA busy_timeout={timeout}")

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
    if boundary == "audit_insert_failure":
        self.db.execute(AUDIT_FAILURE_SQL)
    try:
        _original(self, intent)
    except a01_journal.JournalError as exc:
        if boundary == "audit_insert_failure" and isinstance(exc.__cause__, sqlite3.IntegrityError):
            Path(marker).write_text(str(exc.__cause__), encoding="utf-8")
        raise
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
    WRAPPER.write_text(f"AUDIT_FAILURE_SQL = {AUDIT_FAILURE_SQL!r}\n" + WRAPPER_SOURCE, encoding="utf-8")
    MESSAGE = json.loads((M2 / "examples/reference.json").read_bytes())["inputs"][0].encode()


def kill_group(proc):
    """세션/프로세스 그룹 전체에 SIGKILL을 보내고 제한된 시간 동안 기다린다."""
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
        """수신 대기 주소를 반환하고, READY 없이 stdout이 닫히면 None을 반환한다."""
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
        self.state = self.root / "state"   # 저널은 모든 캡처와 분리되어 있다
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
            # 새 수신기가 SIGKILL 이후 첫 SQLite 연결이 되게 한다.
            self.assertGreater(Path(str(journal) + "-wal").stat().st_size, 0)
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

    # 서버가 쓴 직후 수신기를 종료해 실제 반영 여부가 불확실한 경계를 만든다. 재시작 뒤 같은 요청이 중복 저장되지 않아야 한다.
    def test_kill_after_http_store_before_response(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "after_store")

    def test_kill_after_local_commit_before_tcp_ack(self):
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                self.crash(name, worker, "after_commit")

    # 로컬 처리 도중 종료해도 수신 확인과 감사 중 한쪽만 커밋된 상태가 외부에 보이지 않아야 한다.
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
                "--fhir-base", http.base, "--timeout", "35", "--ack-deadline-ms", "5000", "--state-dir", self.state]
        for index, out in ((1, old), (8, new)):
            run = subprocess.run([*args, "--restart-after", str(index), "--output", out],
                                 capture_output=True, timeout=120)
            self.assertEqual((run.returncode, run.stderr), (0, b""), run.stdout)
            report = json.loads(run.stdout)
            self.assertEqual(report["status"], "equivalent")
            self.assertEqual(len(report["expected"]), 4)
            self.assertEqual(len(report["against_rust"]), 3)
            timing = report["ack_timing"]
            self.assertEqual((timing["transport"], timing["deadline_ms"]), ("tcp", 5000))
            self.assertEqual({name: len(samples) for name, samples in timing["elapsed_ns"].items()},
                             {name: 8 for name in ("rust", "ast", "mir", "native")})
            self.assertEqual(len(http.puts), 12)
        for engine in ("rust", "ast", "mir", "native"):
            a, b = [json.loads((out / (engine + ".json")).read_bytes()) for out in (old, new)]
            self.assertEqual(a["acks"][:4], b["acks"][:4])  # 중복을 포함한 정확한 수락 영수증이다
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
        self.assertIsNone(http.action)  # 시작 시 보류 중인 쓰기를 시도했다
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
            journal.db.execute(AUDIT_FAILURE_SQL)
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

    # 저널을 새 실행에서 열 때 처리기와 서버의 식별을 검증해 이전 환경의 미완료 요청을 다른 곳으로 보내지 않게 한다.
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
        # 같은 워커 경로, 다른 아티팩트 바이트(새 inode, 실행된 적 없음)이다.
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


    def test_assigning_authority_and_processing_mode_preserve_identity_and_audit(self):
        from rehearse import parse_ack

        training = (MESSAGE.replace(b"TEST-001", b"BOUNDARY-A").replace(b"IN-A01-01", b"M3-TRAIN")
                    .replace(b"|LAB-A|SYNTH|SALUS|SYNTH|", b"|LAB-A|SRC-M3|SALUS|DST-M3|"))
        cases = (
            (training.replace(b"M3-TRAIN", b"M3-FOREIGN-BEFORE").replace(b"^^^SYNTH^MR", b"^^^FOREIGN^MR"),
             "M3-FOREIGN-BEFORE", "T", "AR", 0),
            (training, "M3-TRAIN", "T", "AA", 1),
            (training.replace(b"M3-TRAIN", b"M3-FOREIGN-AFTER").replace(b"^^^SYNTH^MR", b"^^^FOREIGN^MR"),
             "M3-FOREIGN-AFTER", "T", "AR", 1),
            (training.replace(b"M3-TRAIN", b"M3-PRODUCTION").replace(b"BOUNDARY-A", b"BOUNDARY-P")
             .replace(b"|T|2.5.1", b"|P|2.5.1"), "M3-PRODUCTION", "P", "AR", 1),
            (training.replace(b"M3-TRAIN", b"M3-READMIT").replace(b"|T|2.5.1", b"|D|2.5.1"),
             "M3-READMIT", "D", "AA", 1),
            (training.replace(b"M3-TRAIN", b"M3-SECOND").replace(b"BOUNDARY-A", b"BOUNDARY-B"),
             "M3-SECOND", "T", "AA", 2),
        )
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                http = self.fixture()
                rx = self.start(self.state / name, http.base, worker)
                address = rx.ready()
                ack_ids = set()
                for request, control, mode, code, writes in cases:
                    frame = self.exchange(address, request)
                    self.assertTrue(frame.endswith(END), control)
                    observed = parse_ack(frame, request.decode("ascii"))
                    self.assertEqual(len(http.puts), writes, control)
                    ack_id = observed.pop("MSH-10")
                    self.assertTrue(ack_id)
                    ack_ids.add(ack_id)
                    self.assertTrue(compare.is_utc(observed.pop("MSH-7")))
                    self.assertEqual(observed, {"MSH-9": "ACK^A01^ACK", "MSH-11": mode,
                                                "MSA-1": code, "MSA-2": control})
                self.assertEqual(len(ack_ids), len(cases))
                self.assertEqual(rx.finish(), 0, rx.diag())
                stored = json.loads((rx.capture / "patients.json").read_bytes())
                self.assertEqual(len(stored), 2)
                by_identifier = {patient["identifier"][0]["value"]: patient for patient in stored}
                self.assertEqual(set(by_identifier), {"BOUNDARY-A", "BOUNDARY-B"})
                self.assertEqual(len(http.puts), 2)
                self.assertEqual(set(http.rows), {patient["id"] for patient in stored})
                for identifier, patient in by_identifier.items():
                    rid = patient["id"]
                    expected = {"resourceType": "Patient", "id": rid, "active": True,
                                "identifier": [{"system": "urn:salus:example:patient", "value": identifier}],
                                "meta": {"versionId": "1", "lastUpdated": "2026-11-19T01:00:00Z",
                                         "tag": [{"system": "urn:salus:example:kind", "code": "synthetic"}]}}
                    self.assertEqual(patient, expected)
                    expected["meta"]["lastUpdated"] = "2026-11-19T10:00:00+09:00"
                    self.assertEqual(http.rows[rid], expected)
                    self.assertEqual(http.versions[rid], [expected])
                audit = rx.audit()
                self.assertEqual(len(audit), 3)
                for event in audit:
                    self.assertEqual(set(event), {"record_id", "recorded_at", "body"})
                    self.assertTrue(compare.is_nonempty_str(event["record_id"]))
                    self.assertTrue(compare.is_utc(event["recorded_at"]))
                self.assertEqual(len({event["record_id"] for event in audit}), len(audit))
                self.assertEqual([event["body"] for event in audit], [
                    {"event": "patient-registered", "subject": {"reference": "Patient/" + by_identifier[key]["id"]},
                     "outcome": "success"}
                    for key in ("BOUNDARY-A", "BOUNDARY-A", "BOUNDARY-B")
                ])


    def test_audit_insert_failure_preserves_remote_version_and_recovers_once(self):
        self.check_finish_recovery("audit_insert_failure", "interrupted audit", 7)

    def test_finish_write_contention_returns_correlated_rejection_and_recovers_once(self):
        self.check_finish_recovery("finish_busy", "begin: database is locked", 4)

    def test_finish_commit_contention_fails_closed_and_recovers_once(self):
        self.check_finish_recovery("finish_commit_busy", "commit: database is locked", 7)

    def test_finish_busy_requires_specific_sqlite_evidence(self):
        from a01_journal import _is_sqlite_busy

        for exc in (sqlite3.OperationalError("database table is locked"),
                    sqlite3.OperationalError("disk I/O error"),
                    sqlite3.IntegrityError("database is locked")):
            with self.subTest(exc=exc):
                self.assertFalse(_is_sqlite_busy(exc))
        without_code = sqlite3.OperationalError("database is locked")
        self.assertEqual(_is_sqlite_busy(without_code), sys.version_info < (3, 11))
        if sys.version_info >= (3, 11):
            without_code.sqlite_errorcode = sqlite3.SQLITE_LOCKED
            self.assertFalse(_is_sqlite_busy(without_code))

    def check_finish_recovery(self, fault, expected_error, exit_code):
        from http.client import HTTPConnection
        from rehearse import parse_ack

        def check_remote(http, rid, expected):
            with closing(HTTPConnection("127.0.0.1", http.server.server_port, timeout=5)) as conn:
                conn.request("GET", "/fhir/Patient/" + rid)
                response = conn.getresponse()
                self.assertEqual((response.status, json.loads(response.read())), (200, expected))
                conn.request("GET", "/fhir/Patient/" + rid + "/_history")
                response = conn.getresponse()
                self.assertEqual(response.status, 200)
                history = json.loads(response.read())
                self.assertEqual((history["resourceType"], history["type"], history["total"]), ("Bundle", "history", 1))
                self.assertEqual(history["entry"], [{"resource": expected}])

        for name, worker in WORKERS:
            with self.subTest(worker=name):
                http = self.fixture()
                journal = self.state / (name + "-audit.sqlite3")
                marker = self.root / (name + "-audit-error")
                first = self.start(journal, http.base, worker, marker, fault)
                reply = self.exchange(first.ready(), MESSAGE)
                if fault == "finish_busy":
                    self.assertTrue(reply.startswith(START) and reply.endswith(END), reply)
                    parsed = parse_ack(reply, MESSAGE.decode("ascii"))
                    self.assertEqual((parsed["MSA-1"], parsed["MSA-2"], parsed["MSH-11"]),
                                     ("AR", "IN-A01-01", "T"))
                else:
                    self.assertEqual(reply, b"")
                self.assertEqual(first.finish(), exit_code, first.diag())
                self.assertEqual(marker.read_text(encoding="utf-8"), expected_error)
                self.assertEqual(list(first.capture.iterdir()), [])

                rid, = http.puts
                expected = json.loads((M2 / "examples/reference.json").read_bytes())["patients"]["case-a"]
                expected["id"] = rid
                expected["meta"].update(versionId="1", lastUpdated="2026-11-19T10:00:00+09:00")
                self.assertEqual(http.rows, {rid: expected})
                check_remote(http, rid, expected)
                with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                    (request, planned_ack, staged_id), = db.execute("SELECT request, ack, rid FROM intents")
                    self.assertEqual((request, staged_id), (MESSAGE, rid))
                    self.assertEqual(db.execute("SELECT rid, state FROM resources").fetchall(), [(rid, "attempted")])
                    self.assertEqual(db.execute("SELECT * FROM kv").fetchall(), [])
                    self.assertEqual(db.execute("SELECT * FROM audit").fetchall(), [])
                    (staged_event,), = db.execute("SELECT row FROM intent_audit")
                if fault == "finish_busy":
                    self.assertEqual(reply, START + planned_ack.replace(b"\rMSA|AA|", b"\rMSA|AR|") + END)
                    # 시작 경합 중에는 응답할 송신자가 없으며, 아직 완료하지 않은 작업 의도는 그대로 남는다.
                    startup_marker = self.root / (name + "-busy-startup")
                    startup = self.start(journal, http.base, worker, startup_marker, fault)
                    startup.ready()
                    self.assertEqual(startup.finish(), 4, startup.diag())
                    self.assertEqual(startup_marker.read_text(encoding="utf-8"), expected_error)
                    self.assertEqual(list(startup.capture.iterdir()), [])
                    with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                        self.assertEqual(db.execute("SELECT ack FROM intents").fetchall(), [(planned_ack,)])
                        self.assertEqual(db.execute("SELECT row FROM audit").fetchall(), [])

                recovered = self.start(journal, http.base, worker)
                address = recovered.ready()
                with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                    self.assertEqual(db.execute("SELECT * FROM intents").fetchall(), [])
                    self.assertEqual(db.execute("SELECT row FROM audit").fetchall(), [(staged_event,)])
                reply = self.exchange(address, MESSAGE, MESSAGE)
                frame = START + planned_ack + END
                self.assertEqual(reply, frame * 2)
                parsed = parse_ack(reply[:len(frame)], MESSAGE.decode("ascii"))
                self.assertEqual((parsed["MSA-1"], parsed["MSA-2"], parsed["MSH-11"]),
                                 ("AA", "IN-A01-01", "T"))
                self.assertEqual(recovered.finish(), 0, recovered.diag())
                self.assertEqual(http.puts, [rid])
                self.assertEqual(http.rows, {rid: expected})
                check_remote(http, rid, expected)
                expected["meta"]["lastUpdated"] = "2026-11-19T01:00:00Z"
                self.assertEqual(json.loads((recovered.capture / "patients.json").read_bytes()), [expected])
                event, = recovered.audit()
                self.assertEqual(event["body"], {"event": "patient-registered",
                                                 "subject": {"reference": "Patient/" + rid}, "outcome": "success"})
                with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                    self.assertEqual(db.execute("SELECT rid, state FROM resources").fetchall(), [(rid, "owned")])
                    self.assertEqual(db.execute("SELECT * FROM intents").fetchall(), [])
                    self.assertEqual(db.execute("SELECT value FROM kv WHERE request_hash IS NOT NULL").fetchall(),
                                     [(MESSAGE + b"\t" + planned_ack,)])
                    self.assertEqual([json.loads(row) for (row,) in db.execute("SELECT row FROM audit")], [event])


    def test_charset_profile_rejects_undeclared_or_unsupported_names_without_effects(self):
        from rehearse import parse_ack

        original = (MESSAGE.replace(b"IN-A01-01", b"M3-CHARSET")
                    .replace(b"TEST-001", b"CHARSET-A").replace(b"|LAB-A|SYNTH|SALUS|SYNTH|",
                                                               b"|LAB-A|SRC-M3|SALUS|DST-M3|"))
        utf8_name = bytes.fromhex("ed9ea35ee6bca2e5ad97")  # 힣^漢字
        euc_kr_name = bytes.fromhex("c7d15ef9d3edae")       # 한^漢字
        utf8_id = bytes.fromhex("ed9ea3")
        declared_utf8 = original.replace(b"|2.5.1\r", b"|2.5.1||||||UNICODE UTF-8\r")
        declared_ks = original.replace(b"|2.5.1\r", b"|2.5.1||||||KS X 1001\r")
        declared_ascii = original.replace(b"|2.5.1\r", b"|2.5.1||||||ASCII\r")
        rejected = (
            (b"OMITTED-NAME", original.replace(b"SYNTH^ONE", utf8_name), "AR"),
            (b"OMITTED-ID", original.replace(b"CHARSET-A", utf8_id), "AR"),
            (b"DECLARED-UTF8", declared_utf8.replace(b"SYNTH^ONE", utf8_name), "AR"),
            (b"DECLARED-KS", declared_ks, "AR"),
            (b"DECLARED-ASCII", declared_ascii, "AR"),
            (b"ENCODED-KS", declared_ks.replace(b"SYNTH^ONE", euc_kr_name), None),
            (b"TRUNCATED-UTF8", declared_utf8.replace(b"SYNTH^ONE", utf8_name[:2]), None),
            (b"", original, None),
            (utf8_id, original, None),
        )
        for name, worker in WORKERS:
            with self.subTest(worker=name):
                http = self.fixture()
                journal = self.state / (name + "-charset")
                rx = self.start(journal, http.base, worker)
                address = rx.ready()
                for control, raw, status in rejected:
                    with self.subTest(control=control):
                        request = raw.replace(b"M3-CHARSET", control)
                        response = self.exchange(address, request)
                        if status:
                            self.assertTrue(response.endswith(END), response)
                            ack = parse_ack(response, request.decode("utf-8"))
                            self.assertEqual((ack["MSA-1"], ack["MSA-2"], ack["MSH-9"], ack["MSH-11"]),
                                             (status, control.decode("ascii"), "ACK^A01^ACK", "T"))
                            self.assertNotIn("ERR-3", ack)
                        else:
                            self.assertEqual(response, b"")
                        self.assertEqual(http.puts, [])
                response = self.exchange(address, original)
                self.assertTrue(response.endswith(END), response)
                accepted = parse_ack(response, original.decode("ascii"))
                self.assertEqual((accepted["MSA-1"], accepted["MSA-2"], accepted["MSH-9"], accepted["MSH-11"]),
                                 ("AA", "M3-CHARSET", "ACK^A01^ACK", "T"))
                self.assertNotIn("ERR-3", accepted)
                self.assertEqual(self.exchange(address, original.replace(b"SYNTH^ONE", utf8_name)), b"")
                self.assertEqual(self.exchange(address, original), response)
                self.assertEqual(rx.finish(), 0, rx.diag())

                rid, = http.puts
                expected = json.loads((M2 / "examples/reference.json").read_bytes())["patients"]["case-a"]
                expected["id"] = rid
                expected["identifier"][0]["value"] = "CHARSET-A"
                expected["meta"].update(versionId="1", lastUpdated="2026-11-19T10:00:00+09:00")
                self.assertEqual(http.rows, {rid: expected})
                self.assertEqual(http.versions[rid], [expected])
                expected["meta"]["lastUpdated"] = "2026-11-19T01:00:00Z"
                self.assertEqual(json.loads((rx.capture / "patients.json").read_bytes()), [expected])
                event, = rx.audit()
                self.assertEqual(event["body"], {"event": "patient-registered",
                                                 "subject": {"reference": "Patient/" + rid}, "outcome": "success"})
                with closing(sqlite3.connect(journal.as_uri() + "?mode=ro", uri=True)) as db:
                    self.assertEqual(db.execute("SELECT value FROM kv WHERE request_hash IS NOT NULL").fetchall(),
                                     [(original + b"\t" + response[len(START):-len(END)],)])
                    self.assertEqual(db.execute("SELECT count(*) FROM intents").fetchone(), (0,))

    def test_wal_mode_permissions_checkpoint_and_foreign_delete_db_preservation(self):
        path = self.state / "wal-mode.sqlite3"
        ack = b"MSH|test\rMSA|AA|IN-A01-01\r"
        writes = {b"msg:send:site:IN-A01-01": MESSAGE + b"\t" + ack}
        patient = b'{"resourceType":"Patient","id":"pt-wal"}'
        rows = [b'{"body":{"event":"patient-registered"}}']
        with Journal(path, "test-wal") as journal:
            self.assertEqual(journal.db.execute("PRAGMA journal_mode").fetchone()[0].lower(), "wal")
            self.assertEqual(journal.db.execute("PRAGMA synchronous").fetchone()[0], 2)
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
            staged = journal.stage(MESSAGE, writes, {"pt-wal": patient}, rows, ack)
            journal.mark_attempt("pt-wal")
            journal.finish(staged)
            for suffix in ("-wal", "-shm"):
                sidecar = path.with_name(path.name + suffix)
                if sidecar.exists():
                    self.assertEqual(stat.S_IMODE(sidecar.stat().st_mode), 0o600)
        # close() checkpoints WAL so read-only URI sees committed rows even cleanly uncheckpointed before close.
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
            self.assertEqual(db.execute("PRAGMA journal_mode").fetchone()[0].lower(), "wal")
            self.assertEqual(db.execute("SELECT count(*) FROM kv").fetchone(), (1,))
            self.assertEqual(db.execute("SELECT count(*) FROM audit").fetchone(), (1,))

        foreign_delete = self.state / "foreign-delete.sqlite3"
        with closing(sqlite3.connect(foreign_delete)) as db:
            db.execute("PRAGMA journal_mode=DELETE")
            db.execute("CREATE TABLE other(x TEXT)")
            db.execute("INSERT INTO other VALUES ('keep')")
            db.commit()
        before = foreign_delete.read_bytes()
        with self.assertRaises(JournalError):
            Journal(foreign_delete, "test-wal")
        self.assertEqual(foreign_delete.read_bytes(), before)
        with closing(sqlite3.connect(foreign_delete)) as db:
            self.assertEqual(db.execute("PRAGMA journal_mode").fetchone()[0].lower(), "delete")
            self.assertEqual(db.execute("SELECT * FROM other").fetchall(), [("keep",)])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, usage="%(prog)s [--fhir-base URL] [-v] [TEST ...]")
    parser.add_argument("--fhir-base", help="also verify the crash boundaries against this dedicated loopback HAPI R4 server")
    options, remaining = parser.parse_known_args()
    FHIR_BASE = options.fhir_base
    unittest.main(argv=[sys.argv[0], *remaining])
