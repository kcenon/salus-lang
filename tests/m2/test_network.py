"""독립적으로 관찰되는 HTTP 저장소에 대해 공개 TCP 리허설을 실행한다."""
import contextlib
import copy
import http.client
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

ROOT = Path(__file__).resolve().parents[2]
M2 = ROOT / "review/m2-equivalence"
SALUS = ROOT / "compiler/prototype/build/salus"
sys.path.insert(0, str(M2))
from fhir_http import FhirError, Patients

START, END = b"\x0b", b"\x1c\r"


class Fixture:
    """제어 가능한 HTTP 실패를 포함한 R4 Patient 읽기, 갱신과 페이지 검색이다."""
    def __init__(self):
        self.rows = {}
        self.puts = []
        self.versions = {}
        self.lock = threading.Lock()
        self.held_put = None
        self.held_result = None
        self.reads = []
        self.action = None
        self.pause_put_number = None
        self.entered = threading.Event()
        self.release = threading.Event()
        self.cached_ids = None
        self.mutate_read = False
        self.fhir_version = "4.0.1"
        self.next_override = None
        store = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def reply(self, status, value):
                raw = json.dumps(value).encode("utf-8") if value is not None else b""
                self.send_response(status)
                self.send_header("Content-Type", "application/fhir+json")
                self.send_header("Content-Length", str(len(raw)))
                try:
                    self.end_headers()
                    self.wfile.write(raw)
                except ConnectionError:
                    pass  # 수신기가 갑자기 중지되면 대기 중인 HTTP 연결이 닫힐 수 있다

            def do_GET(self):
                url = urlsplit(self.path)
                if url.path == "/fhir/metadata":
                    return self.reply(200, {"resourceType": "CapabilityStatement", "fhirVersion": store.fhir_version})
                if url.path in ("/fhir/Patient", "/fhir"):
                    with store.lock:
                        if self.headers.get("Cache-Control") == "no-cache" or store.cached_ids is None:
                            store.cached_ids = sorted(store.rows)
                        ids = store.cached_ids
                    offset = int(parse_qs(url.query).get("_offset", ["0"])[0])
                    page = {"resourceType": "Bundle", "type": "searchset", "total": len(ids),
                            "entry": [{"resource": {"resourceType": "Patient", "id": rid}}
                                      for rid in ids[offset:offset + 1]]}
                    if offset + 1 < len(ids):
                        page["link"] = [{"relation": "next",
                                         "url": store.next_override or store.base + "?_offset=" + str(offset + 1)}]
                    return self.reply(200, page)
                rid = url.path.removeprefix("/fhir/Patient/")
                if rid.endswith("/_history"):
                    with store.lock:
                        versions = list(reversed(store.versions.get(rid.removesuffix("/_history"), ())))
                    return self.reply(200, {"resourceType": "Bundle", "type": "history", "total": len(versions),
                                            "entry": [{"resource": resource} for resource in versions]})
                with store.lock:
                    pause = store.action == "before_lookup"
                    if pause:
                        store.action = None
                if pause:
                    store.entered.set()
                    if not store.release.wait(10):
                        return self.reply(503, None)
                with store.lock:
                    obj = copy.deepcopy(store.rows.get(rid))
                    if obj is not None:
                        store.reads.append(rid)
                if obj is None:
                    return self.reply(404, {"resourceType": "OperationOutcome"})
                if store.mutate_read:
                    obj["active"] = False
                self.reply(200, obj)

            def do_PUT(self):
                rid = self.path.removeprefix("/fhir/Patient/")
                resource = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if resource.get("resourceType") != "Patient" or resource.get("id") != rid:
                    return self.reply(400, {"resourceType": "OperationOutcome"})
                meta = resource.get("meta", {})
                if ("versionId" in meta or "lastUpdated" in meta
                        or self.headers.get_content_type() != "application/fhir+json"):
                    return self.reply(400, {"resourceType": "OperationOutcome"})
                match = self.headers.get("If-Match")
                none_match = self.headers.get("If-None-Match")
                with store.lock:
                    action, store.action = store.action, None
                    if store.pause_put_number == len(store.puts) + 1:
                        store.pause_put_number = None
                        action = "pause"
                    if action == "pause":
                        store.held_put = (rid, match, none_match, copy.deepcopy(resource))
                        store.held_result = None
                if action == "pause":
                    store.entered.set()
                    if not store.release.wait(5):
                        return self.reply(503, None)
                if action == "unavailable":
                    return self.reply(503, None)
                # 지연된 요청이 커밋할 수 있게 됐을 때 원래 조건을 평가한다.
                with store.lock:
                    prior = store.rows.get(rid)
                    if prior is None:
                        status = 201 if match is None else 412
                        version = 1
                    else:
                        version = int(prior["meta"]["versionId"]) + 1
                        etag = 'W/"' + prior["meta"]["versionId"] + '"'
                        status = 200 if none_match != "*" and match == etag else 412
                    if status != 412:
                        meta.update(versionId=str(version), lastUpdated="2026-11-19T10:00:00+09:00")
                        resource["meta"] = meta
                        store.rows[rid] = resource
                        store.versions.setdefault(rid, []).append(copy.deepcopy(resource))
                        store.puts.append(rid)
                    if action == "pause":
                        store.held_result = status
                if status == 412:
                    return self.reply(status, None)
                if action == "after_store":
                    store.entered.set()
                    if not store.release.wait(10):
                        return self.reply(503, None)
                if action == "lost_response":
                    self.connection.shutdown(socket.SHUT_RDWR)
                    return
                if action == "wrong_echo":
                    return self.reply(201, dict(resource, active=False))
                self.reply(status, None if action == "minimal" else resource)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.base = "http://127.0.0.1:%s/fhir" % self.server.server_port
        self.thread = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.02})
        self.thread.start()

    def close(self):
        self.release.set()
        self.server.shutdown()
        self.thread.join(5)
        self.server.server_close()


class NetworkRehearsal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.rust = Path(tmp.name) / "a01-rust"
        subprocess.run(["rustc", "--edition=2021", M2 / "processor.rs", "-o", cls.rust], check=True, timeout=60)
        subprocess.run(["make", "-s", f"-j{os.cpu_count() or 2}", "-C", ROOT / "compiler/prototype", "all"],
                       check=True, stdout=subprocess.PIPE, timeout=300)
        cls.message = json.loads((M2 / "examples/reference.json").read_bytes())["inputs"][0].encode()

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.http = Fixture()
        self.addCleanup(self.http.close)

    def cli(self, *args, code=0):
        run = subprocess.run([sys.executable, "-IB", M2 / "rehearse.py", "--processor", self.rust, *args],
                             cwd=self.root, capture_output=True, timeout=65)
        self.assertEqual((run.returncode, run.stderr), (code, b""), run.stdout)
        self.assertNotIn(b"TEST-", run.stdout)
        return json.loads(run.stdout)

    @contextlib.contextmanager
    def listener(self, worker=None, *, exit_code=0):
        directory = Path(tempfile.mkdtemp(dir=self.root))
        proc = subprocess.Popen([sys.executable, "-IB", M2 / "tcp_transport.py", directory, self.http.base, "5",
                                 *(worker or [self.rust, "--worker"])], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, start_new_session=True)
        try:
            self.assertTrue(select.select([proc.stdout], [], [], 8)[0])
            ready = proc.stdout.readline()
            self.assertRegex(ready, rb"^READY \d+\n$")
            yield ("127.0.0.1", int(ready.split()[1])), directory
            proc.stdin.close()
            proc.stdin = None
            self.assertEqual(proc.wait(timeout=10), exit_code, proc.stderr.read() if proc.poll() is not None else "")
        finally:
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGKILL)
            proc.communicate()

    def send(self, address, *messages):
        with socket.create_connection(address, timeout=5) as sock, sock.makefile("rb") as reader:
            wire = b"".join(START + m + END for m in messages)
            # 프레임 표지와 최종 종결자를 분할하고 내부 프레임은 합친다.
            sock.sendall(wire[:1])
            sock.sendall(wire[1:-1])
            sock.sendall(wire[-1:])
            sock.shutdown(socket.SHUT_WR)
            raw = reader.read()
        self.assertTrue(raw.endswith(END), raw)
        acks = raw[:-len(END)].split(END)
        self.assertEqual(len(acks), len(messages))
        return acks

    def fhir_request(self, path, resource=None, **headers):
        conn = http.client.HTTPConnection("127.0.0.1", self.http.server.server_port, timeout=3)
        try:
            if resource is None:
                conn.request("GET", "/fhir" + path)
            else:
                conn.request("PUT", "/fhir" + path, json.dumps(resource).encode(),
                             {"Content-Type": "application/fhir+json", **headers})
            response = conn.getresponse()
            raw = response.read()
            return response.status, json.loads(raw) if raw and response.status < 400 else None
        finally:
            conn.close()

    def history(self, rid):
        status, bundle = self.fhir_request("/Patient/" + rid + "/_history")
        self.assertEqual(status, 200)
        self.assertEqual((bundle["resourceType"], bundle["type"]), ("Bundle", "history"))
        entries = [entry["resource"] for entry in bundle["entry"]]
        self.assertEqual(bundle["total"], len(entries))
        return entries

    @staticmethod
    def a01_patient(rid):
        expected = json.loads((M2 / "examples/reference.json").read_bytes())["patients"]["case-a"]
        expected["id"] = rid
        del expected["meta"]["versionId"]
        del expected["meta"]["lastUpdated"]
        return expected

    @staticmethod
    def version(resource, number):
        expected = copy.deepcopy(resource)
        expected.setdefault("meta", {}).update(versionId=str(number),
                                               lastUpdated="2026-11-19T10:00:00+09:00")
        return expected

    def test_registered_cases_four_engines_search_pages_and_readback(self):
        existing = {"resourceType": "Patient", "id": "earlier", "active": False}
        self.http.rows["earlier"] = dict(existing)
        for case, n in (("training-admission", 1), ("retry-and-rejection", 3)):
            path = self.root / case
            self.http.reads.clear()
            before = len(self.http.puts)
            report = self.cli("--case", case, "--engine", "all", "--fhir-base", self.http.base,
                              "--ack-deadline-ms", "5000", "--output", path)
            self.assertEqual(report["status"], "equivalent")
            self.assertNotIn("receiver_phases_ns", report)
            self.assertEqual(len(report["expected"]), 4)
            self.assertEqual(len(report["against_rust"]), 3)
            timing = report["ack_timing"]
            self.assertEqual((timing["transport"], timing["deadline_ms"]), ("tcp", 5000))
            self.assertEqual(set(timing["elapsed_ns"]), {"rust", "ast", "mir", "native"})
            for samples in timing["elapsed_ns"].values():
                self.assertEqual(len(samples), 1 if case == "training-admission" else 8)
                self.assertTrue(all(isinstance(ns, int) and 0 <= ns <= 5_000_000_000 for ns in samples))
            self.assertEqual(len(self.http.puts) - before, n * 4)
            read_ids = set()
            for capture in path.glob("*.json"):
                data = json.loads(capture.read_bytes())
                read_ids.update(p["id"] for p in data["patients"].values())
                self.assertEqual(len(data["audit"]), n)
                for p in data["patients"].values():
                    self.assertEqual(p["meta"]["lastUpdated"], "2026-11-19T01:00:00Z")
            self.assertEqual(set(self.http.reads), read_ids)
        self.assertEqual(self.http.rows["earlier"], existing)

    def test_receiver_trace_keeps_frame_order_across_processes(self):
        report = self.cli("--case", "retry-and-rejection", "--fhir-base", self.http.base,
                          "--trace-receiver", "--restart-after", "4", "--ack-deadline-ms", "5000")
        self.assertEqual(report["status"], "equivalent")
        self.assertNotIn("validated_ack_ns", report)
        frames = report["receiver_phases_ns"]["rust"]
        self.assertEqual(len(frames), 8)
        self.assertEqual([i for i, frame in enumerate(frames, 1) if "stage" in frame], [1, 3, 4])
        for frame in frames:
            for phase, following in (("ordinal", "dispatch"), ("stage", "fhir_check"),
                                     ("mark_attempt", "fhir_put"), ("finish", "send")):
                if phase in frame:
                    times = [frame[k] for k in (phase, phase + "_locked", phase + "_commit", following)]
                    self.assertEqual(times, sorted(times))
                else:
                    self.assertNotIn(phase + "_commit", frame)
        for before, after in zip(frames, frames[1:]):
            self.assertLessEqual(before["send"], after["ordinal"])

    def test_receiver_trace_preserves_completed_and_interrupted_phases(self):
        self.http.pause_put_number = 2
        try:
            report = self.cli("--case", "retry-and-rejection", "--fhir-base", self.http.base,
                              "--trace-receiver", "--restart-after", "1", "--ack-deadline-ms", "1500",
                              "--timeout", "30", code=2)
        finally:
            self.http.release.set()
        self.assertTrue(self.http.entered.is_set())
        self.assertEqual(report["reason"], "ack_timeout")
        self.assertEqual(report["ack_timeout"]["request_ordinal"], 3)
        self.assertNotIn("ack_timing", report)
        self.assertEqual(len(report["validated_ack_ns"]["rust"]), 2)
        first, replay, interrupted = report["receiver_phases_ns"]["rust"]
        start = ["ordinal", "ordinal_locked", "ordinal_commit", "dispatch"]
        admission = start + ["stage", "stage_locked", "stage_commit", "fhir_check",
                             "mark_attempt", "mark_attempt_locked", "mark_attempt_commit", "fhir_put"]
        through_send = admission + ["finish", "finish_locked", "finish_commit", "send"]
        # The first receiver is killed as soon as the client receives the ACK.
        self.assertIn(list(first), [through_send, through_send + ["sent"]])
        self.assertEqual(list(replay), start + ["send", "sent"])
        self.assertEqual(list(interrupted), admission)
        times = [t for request in (first, replay, interrupted) for t in request.values()]
        self.assertTrue(all(type(t) is int for t in times))
        self.assertEqual(times, sorted(times))

    def test_failed_traced_row_keeps_validated_prefixes_outside_success_timing(self):
        self.http.pause_put_number = 2
        try:
            report = self.cli("--engine", "all", "--case", "retry-and-rejection",
                              "--fhir-base", self.http.base, "--restart-after", "1", "--trace-receiver",
                              "--ack-deadline-ms", "1500", "--timeout", "30", code=2)
        finally:
            self.http.release.set()
        self.assertTrue(self.http.entered.is_set())
        self.assertNotIn("ack_timing", report)
        self.assertEqual(report["expected"]["rust"]["ack_timeout"]["request_ordinal"], 3)
        samples = report["validated_ack_ns"]
        self.assertEqual({name: len(values) for name, values in samples.items()},
                         {"rust": 2, "ast": 8, "mir": 8, "native": 8})
        for values in samples.values():
            self.assertTrue(all(type(ns) is int and 0 <= ns <= 1_500_000_000 for ns in values))

    def test_timed_ack_reports_scenario_ordinal_after_tcp_restart(self):
        self.http.pause_put_number = 2
        output = self.root / "incomplete"
        try:
            report = self.cli("--engine", "all", "--case", "retry-and-rejection",
                              "--fhir-base", self.http.base, "--restart-after", "1",
                              "--ack-deadline-ms", "1500", "--timeout", "30", "--output", output, code=2)
        finally:
            self.http.release.set()
        self.assertTrue(self.http.entered.is_set())
        self.assertEqual(set(report), {"status", "expected", "against_rust"})
        self.assertEqual(report["status"], "incomparable")
        rust = report["expected"]["rust"]
        elapsed = rust["ack_timeout"]["elapsed_ns"]
        self.assertIs(type(elapsed), int)
        self.assertGreater(elapsed, 0)
        # 두 번째 요청은 저장한 응답의 재전송이다. 멈춘 두 번째 PUT은 세 번째 요청에서 시작했다.
        self.assertEqual(rust, {"status": "incomparable", "reason": "ack_timeout",
                                "ack_timeout": {"request_ordinal": 3, "phase": "frame_wait",
                                                "elapsed_ns": elapsed, "deadline_ms": 1500}})
        for engine in ("ast", "mir", "native"):
            self.assertEqual(report["expected"][engine]["status"], "equivalent")
            self.assertEqual(report["against_rust"][engine],
                             {"status": "incomparable", "reason": "capture_unavailable"})
        self.assertNotIn("ack_timing", report)
        self.assertFalse(output.exists())

    def test_ack_waits_for_put_and_reconnect_replays_after_lost_tcp_ack(self):
        self.http.action = "pause"
        with self.listener() as (address, directory):
            with socket.create_connection(address, timeout=5) as peer:
                peer.sendall(START + self.message + END)
                self.assertTrue(self.http.entered.wait(3))
                self.assertFalse(select.select([peer], [], [], 0)[0], "ACK arrived before FHIR completion")
            self.http.release.set()
            acks = self.send(address, self.message, self.message)
            self.assertIn(b"\rMSA|AA|", acks[0])
            self.assertEqual(acks[0], acks[1])
        rid, = self.http.puts
        self.assertEqual(self.http.held_result, 201)
        self.assertEqual(self.history(rid), [self.version(self.a01_patient(rid), 1)])
        self.assertEqual(len(json.loads((directory / "audit.json").read_bytes())), 1)

    def test_transient_failure_retries_without_duplicate_patient_or_audit(self):
        for worker in ([self.rust, "--worker"], [SALUS, "run", "--engine", "mir", M2 / "admission.sal"]):
            for action in ("unavailable", "lost_response", "wrong_echo"):
                with self.subTest(worker=worker[0].name, action=action), self.listener(worker) as (address, directory):
                    before = len(self.http.puts)
                    self.http.action = action
                    first, = self.send(address, self.message)
                    self.assertIn(b"\rMSA|AR|IN-A01-01\r", first)
                    self.assertEqual(len(self.http.puts) - before, int(action != "unavailable"))
                    if action == "lost_response":
                        rid = self.http.puts[-1]
                        expected = self.version(self.a01_patient(rid), 1)
                        self.assertEqual(self.fhir_request("/Patient/" + rid), (200, expected))
                        self.assertEqual(self.history(rid), [expected])
                    accepted = self.send(address, self.message, self.message)
                    self.assertIn(b"\rMSA|AA|IN-A01-01\r", accepted[0])
                    self.assertEqual(accepted[0], accepted[1])
                self.assertEqual(len(self.http.puts) - before, 1)
                audit = json.loads((directory / "audit.json").read_bytes())
                self.assertEqual(len(audit), 1)
                patients = json.loads((directory / "patients.json").read_bytes())
                self.assertEqual([p["meta"]["versionId"] for p in patients], ["1"])
                if action == "lost_response":
                    self.assertEqual(self.fhir_request("/Patient/" + rid), (200, expected))
                    self.assertEqual(self.history(rid), [expected])
                    capture = copy.deepcopy(expected)
                    capture["meta"]["lastUpdated"] = "2026-11-19T01:00:00Z"
                    self.assertEqual(patients, [capture])
                    self.assertEqual(audit[0]["body"], {"event": "patient-registered",
                                                       "subject": {"reference": "Patient/" + rid},
                                                       "outcome": "success"})

    def test_late_admission_cannot_overwrite_competing_patient(self):
        for worker in ([self.rust, "--worker"], [SALUS, "run", "--engine", "mir", M2 / "admission.sal"]):
            with self.subTest(worker=worker[0].name), self.listener(worker, exit_code=4) as (address, directory):
                self.http.entered.clear()
                self.http.release.clear()
                self.http.action = "pause"
                with ThreadPoolExecutor(max_workers=1) as pool:
                    request = pool.submit(self.send, address, self.message)
                    try:
                        self.assertTrue(self.http.entered.wait(3))
                        rid, match, none_match, resource = self.http.held_put
                        self.assertEqual((match, none_match, resource), (None, "*", self.a01_patient(rid)))
                        path = "/Patient/" + rid
                        self.assertEqual(self.fhir_request(path), (404, None))
                        self.assertEqual(self.history(rid), [])
                        first = dict(resource, active=False)
                        second = dict(first, gender="unknown")
                        self.assertEqual(self.fhir_request(path, first, **{"If-None-Match": "*"}),
                                         (201, self.version(first, 1)))
                        self.assertEqual(self.fhir_request(path, second, **{"If-Match": 'W/"1"'}),
                                         (200, self.version(second, 2)))
                        self.assertEqual(self.history(rid), [self.version(second, 2), self.version(first, 1)])
                        self.assertFalse(request.done())
                    finally:
                        self.http.release.set()
                    ack, = request.result(timeout=6)
                self.assertIn(b"\rMSA|AR|IN-A01-01\r", ack)
                self.assertEqual(self.http.held_result, 412)
                self.assertEqual(self.fhir_request(path), (200, self.version(second, 2)))
                self.assertEqual(self.history(rid), [self.version(second, 2), self.version(first, 1)])
            self.assertFalse((directory / "patients.json").exists())
            self.assertFalse((directory / "audit.json").exists())

    def test_held_version_update_uses_original_precondition_at_commit(self):
        for compete in (False, True):
            with self.subTest(compete=compete):
                rid = "held-conflict" if compete else "held-control"
                path = "/Patient/" + rid
                original = {"resourceType": "Patient", "id": rid, "active": True}
                proposed = dict(original, active=False)
                competitor = dict(original, gender="unknown")
                fhir = Patients(self.http.base, 8)
                fhir.deliver({rid: json.dumps(original).encode()})
                self.http.entered.clear()
                self.http.release.clear()
                self.http.action = "pause"
                with ThreadPoolExecutor(max_workers=1) as pool:
                    request = pool.submit(fhir.deliver, {rid: json.dumps(proposed).encode()})
                    try:
                        self.assertTrue(self.http.entered.wait(3))
                        self.assertEqual(self.http.held_put, (rid, 'W/"1"', None, proposed))
                        self.assertEqual(self.fhir_request(path), (200, self.version(original, 1)))
                        self.assertEqual(self.history(rid), [self.version(original, 1)])
                        if compete:
                            self.assertEqual(self.fhir_request(path, competitor, **{"If-Match": 'W/"1"'}),
                                             (200, self.version(competitor, 2)))
                        self.assertFalse(request.done())
                    finally:
                        self.http.release.set()
                    if compete:
                        with self.assertRaisesRegex(FhirError, "^write_status$"):
                            request.result(timeout=6)
                    else:
                        request.result(timeout=6)
                final = self.version(competitor if compete else proposed, 2)
                self.assertEqual(self.http.held_result, 412 if compete else 200)
                self.assertEqual(self.fhir_request(path), (200, final))
                self.assertEqual(self.history(rid), [final, self.version(original, 1)])

    def test_distinct_admission_after_uncertain_put_uses_same_patient(self):
        self.http.action = "lost_response"
        with self.listener() as (address, directory):
            acks = self.send(address, self.message, self.message.replace(b"IN-A01-01", b"OTHER"), self.message)
            self.assertEqual([ack.split(b"\rMSA|")[1][:2] for ack in acks], [b"AR", b"AA", b"AA"])
        self.assertEqual(len(self.http.puts), 1)
        rows = json.loads((directory / "audit.json").read_bytes())
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["body"]["subject"], rows[1]["body"]["subject"])

    def test_unconfirmed_write_at_shutdown_does_not_publish(self):
        self.http.action = "lost_response"
        output = self.root / "capture.json"
        report = self.cli("--case", "training-admission", "--fhir-base", self.http.base, "--output", output, code=2)
        self.assertEqual(report["reason"], "not_quiescent")
        self.assertEqual(len(self.http.puts), 1)
        self.assertFalse(output.exists())

    # MLLP 프레임이 끝나기 전 연결을 끊는다. 미완성 요청이 환자나 감사 레코드를 만들어서는 안 된다.
    def test_partial_frame_disconnect_does_not_register(self):
        with self.listener() as (address, directory):
            with socket.create_connection(address, timeout=5) as peer:
                peer.sendall(START + self.message + END[:1])
            self.assertIn(b"\rMSA|AA|", self.send(address, self.message)[0])
        self.assertEqual(len(self.http.puts), 1)
        self.assertEqual(len(json.loads((directory / "audit.json").read_bytes())), 1)

    # 모든 처리기가 같은 ACK를 내더라도 서버에서 다시 읽은 최종 환자 상태가 기대와 다르면 검사를 실패시킨다.
    def test_final_get_changes_oracle_even_when_all_peers_agree(self):
        self.http.mutate_read = True
        report = self.cli("--engine", "all", "--case", "training-admission", "--fhir-base", self.http.base, code=1)
        self.assertTrue(all(r["differences"] == ["patients"] for r in report["expected"].values()))
        self.assertTrue(all(r["status"] == "equivalent" for r in report["against_rust"].values()))

    def test_minimal_write_response_and_refusal_to_overwrite_existing(self):
        fhir = Patients(self.http.base, 3)
        raw = b'{"id":"sample","resourceType":"Patient","active":true}'
        self.http.action = "minimal"
        fhir.deliver({"sample": raw})
        fhir.deliver({"sample": raw})
        with self.assertRaises(FhirError):
            Patients(self.http.base, 3).deliver({"sample": raw})
        fhir.deliver({"sample": raw.replace(b"true", b"false")})
        self.assertFalse(fhir.read("sample")["active"])
        self.assertEqual(self.http.rows["sample"]["meta"]["versionId"], "2")

    def test_unreachable_loopback_and_foreign_url_do_not_publish(self):
        with socket.socket() as closed:
            closed.bind(("127.0.0.1", 0))
            urls = ["http://127.0.0.1:%d/fhir" % closed.getsockname()[1], "http://example.invalid/fhir"]
            for url in urls:
                with self.subTest(url=url):
                    output = self.root / "capture.json"
                    report = self.cli("--case", "training-admission", "--fhir-base", url, "--output", output, code=2)
                    self.assertEqual(report["reason"], "fhir_unavailable")
                    self.assertFalse(output.exists())

    def test_fhir_version_and_incomplete_search_fail_before_processing(self):
        self.http.fhir_version = "5.0.0"
        args = ("--case", "training-admission", "--fhir-base", self.http.base)
        self.assertEqual(self.cli(*args, code=2)["reason"], "fhir_unavailable")
        self.http.fhir_version = "4.0.1"
        self.http.rows.update({rid: {"resourceType": "Patient", "id": rid} for rid in ("aa", "bb")})
        for next_url in ("Patient?_elements=id&_count=100", "http://example.invalid/fhir?_offset=1"):
            self.http.next_override = next_url
            self.assertEqual(self.cli(*args, code=2)["reason"], "fhir_unavailable")
        self.assertEqual(self.http.puts, [])


if __name__ == "__main__":
    unittest.main()
