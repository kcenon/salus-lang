"""공개 리허설 명령과 독립적인 와이어 인터페이스를 검사한다."""
import asyncio
from decimal import Decimal
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
M2 = ROOT / "review/m2-equivalence"
SAMPLES = M2 / "examples"
sys.path.insert(0, str(M2))
import rehearse


def load(path):
    return json.loads(path.read_text(encoding="utf-8"), parse_float=Decimal)


def frame(message):
    return b"\x0b" + message.encode("utf-8") + b"\x1c\r"


class A01Rehearsal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("rustc")
        if not compiler:
            raise RuntimeError("M2 live rehearsal tests require rustc on PATH")
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        cls.processor = Path(cls.build.name) / "A01 processor"
        subprocess.run([compiler, "--edition=2021", "-D", "warnings", str(M2 / "processor.rs"),
                        "-o", str(cls.processor)], check=True, timeout=60)
        cls.admission = load(SAMPLES / "reference.json")["inputs"][0]

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def verify(self, *args, code=0):
        run = subprocess.run([sys.executable, "-IB", str(M2 / "rehearse.py"), *map(str, args)],
                             cwd=self.work, capture_output=True, text=True, timeout=30)
        self.assertEqual(run.returncode, code, (run.stdout, run.stderr))
        self.assertEqual(run.stderr, "")
        for literal in ("TEST-", "SYNTH", "IN-A01", "PRIVATE-SENTINEL", str(self.work)):
            self.assertNotIn(literal, run.stdout)
        return json.loads(run.stdout)

    def raw(self, wire):
        with tempfile.TemporaryDirectory(dir=self.work) as tmp:
            run = subprocess.run([str(self.processor), tmp], input=wire, capture_output=True, timeout=10)
            files = {p.name: load(p) for p in Path(tmp).iterdir()}
        self.assertIn(b"synthetic demo", run.stderr)
        self.assertNotIn(b"TEST-", run.stderr)
        return run, files

    def script(self, body):
        script = self.work / "alternative processor"
        script.write_text(f"#!{sys.executable}\n" + textwrap.dedent(body), encoding="utf-8")
        script.chmod(0o700)
        return script

    def altered_admission(self, *, before_reply="", after_eof=""):
        # 첫 요청에는 실제 프로세서를 실행한 다음 테스트 대상 관찰만 변경한다.
        preamble = f"""\
import json, subprocess, sys
from pathlib import Path
sinks = Path(sys.argv[1])
wire = bytearray()
while not wire.endswith(b'\\x1c\\r'):
    chunk = sys.stdin.buffer.read(1)
    if not chunk:
        sys.exit(3)
    wire.extend(chunk)
real = subprocess.run([{str(self.processor)!r}, str(sinks)], input=wire, capture_output=True, check=True)
reply = real.stdout
"""
        return self.script(preamble + textwrap.dedent(before_reply) + """
sys.stdout.buffer.write(reply)
sys.stdout.buffer.flush()
sys.stdin.buffer.read()
""" + textwrap.dedent(after_eof))

    def test_bundled_processor_matches_frozen_admission(self):
        dest = self.work / "observed.json"
        self.assertEqual(self.verify("--case", "training-admission", "--output", dest),
                         {"status": "equivalent", "differences": []})
        observed = load(dest)
        expected = load(SAMPLES / "reference.json")
        self.assertEqual(observed["inputs"], [self.admission])
        self.assertNotEqual(observed["acks"][0]["MSH-10"], expected["acks"][0]["MSH-10"])
        rid = observed["patients"]["case-a"]["id"]
        self.assertNotEqual(rid, expected["patients"]["case-a"]["id"])
        self.assertEqual(observed["audit"][0]["body"]["subject"]["reference"], "Patient/" + rid)

    def test_retry_scoped_by_sender_application_and_facility_and_all_rejections(self):
        dest = self.work / "mixed.json"
        self.assertEqual(self.verify("--processor", self.processor, "--output", dest)["status"], "equivalent")
        data = load(dest)
        acks = data["acks"]
        self.assertEqual([a["MSA-1"] for a in acks], ["AA", "AA", "AA", "AA", "AE", "AR", "AR", "AR"])
        self.assertEqual(acks[0], acks[1])
        self.assertEqual(len({a["MSH-10"] for a in acks}), 7)
        self.assertEqual([a["MSA-2"] for a in acks], ["SHARED"] * 4 + ["MISSING", "PROD", "UPDATE", "VERSION"])
        self.assertEqual(acks[3]["MSH-11"], "D")
        self.assertEqual(acks[4]["ERR-3"], "101^Required field missing^HL70357")
        self.assertEqual(set(data["patients"]), {"case-a", "case-b", "case-c"})
        self.assertEqual([r["body"]["subject"]["reference"] for r in data["audit"]],
                         ["Patient/" + data["patients"][key]["id"] for key in ("case-a", "case-b", "case-c")])

    def test_rejections_alone_publish_empty_final_sinks(self):
        msg = self.admission
        changes = [msg.replace("|T|2.5.1", "|P|2.5.1"),
                   msg.replace("TEST-001^^^SYNTH^MR", "^^^SYNTH^MR"),
                   msg.replace("PID|", "ZZZ|"), msg.replace("^^^SYNTH^MR", "^^^OTHER^MR"),
                   msg.replace("TEST-001", "FIRST~SECOND"), msg + "PID|1||TEST-009^^^SYNTH^MR\r",
                   msg.replace("|2.5.1\r", "|2.5.1|||AL|AL\r")]
        run, files = self.raw(b"".join(frame(m) for m in changes))
        self.assertEqual(run.returncode, 0)
        self.assertEqual([ack.split(b"\rMSA|")[1][:2] for ack in run.stdout.split(b"\x1c\r")[:-1]],
                         [b"AR", b"AE", b"AE", b"AR", b"AR", b"AR", b"AR"])
        self.assertEqual(files, {"patients.json": [], "audit.json": []})

    def test_distinct_registration_for_same_identifier_reuses_actual_patient(self):
        second = self.admission.replace("IN-A01-01", "ANOTHER-CONTROL")
        run, files = self.raw(frame(self.admission) + frame(second))
        self.assertEqual(run.returncode, 0)
        self.assertIn(b"MSA|AA|ANOTHER-CONTROL\r", run.stdout)
        patient, = files["patients.json"]
        audit = files["audit.json"]
        self.assertEqual(len({r["record_id"] for r in audit}), 2)
        self.assertEqual([r["body"]["subject"]["reference"] for r in audit], ["Patient/" + patient["id"]] * 2)

    def test_conflicting_accepted_key_never_publishes_a_complete_run(self):
        wire = frame(self.admission) + frame(self.admission.replace("TEST-001", "TEST-002"))
        run, files = self.raw(wire)
        self.assertNotEqual(run.returncode, 0)
        self.assertEqual(run.stdout.count(b"MSA|AA|"), 1)
        self.assertEqual(files, {})

    def test_incomplete_framing_and_uncorrelatable_requests(self):
        wire = frame(self.admission)
        for invalid in (b"", wire[1:], wire[:-1], wire[:-2], wire + b"x",
                        b"\x0b\x1c\r", wire[:10] + b"\x0b" + wire[10:],
                        wire.replace(b"IN-A01-01", b""), wire.replace(b"\rEVN", b"\xffEVN"),
                        b"\x0b" + b"A" * (1024 * 1024 + 1) + b"\x1c\r"):
            with self.subTest(length=len(invalid)):
                run, files = self.raw(invalid)
                self.assertNotEqual(run.returncode, 0)
                self.assertEqual(files, {})

    def test_two_wrong_live_captures_match_each_other_but_both_fail_the_oracle(self):
        processor = self.altered_admission(before_reply="reply = reply.replace(b'MSA|AA|IN-A01-01', b'MSA|AA|PRIVATE-SENTINEL')\n")
        files = [self.work / "left.json", self.work / "right.json"]
        for dest in files:
            report = self.verify("--processor", processor, "--case", "training-admission", "--output", dest, code=1)
            self.assertEqual(report, {"status": "different", "differences": ["acks"]})
        pair = subprocess.run([sys.executable, "-IB", str(M2 / "compare.py"), *map(str, files)],
                              capture_output=True, text=True, check=True)
        self.assertEqual(json.loads(pair.stdout)["status"], "equivalent")

    def test_wrong_final_state_preserves_both_sections_and_exact_numeric_value(self):
        processor = self.altered_admission(after_eof="""
            patients = sinks / 'patients.json'
            resources = json.loads(patients.read_text())
            resources[0].update(active=False, extra="PRECISE-NUMBER")
            patients.write_text(json.dumps(resources).replace('"PRECISE-NUMBER"', '1.123456789012345678901'))
            audit = sinks / 'audit.json'
            rows = json.loads(audit.read_text())
            rows[0]['body']['outcome'] = 'other'
            audit.write_text(json.dumps(rows))
        """)
        dest = self.work / "wrong.json"
        report = self.verify("--processor", processor, "--case", "training-admission", "--output", dest, code=1)
        self.assertEqual(report, {"status": "different", "differences": ["patients", "audit"]})
        self.assertEqual(load(dest)["patients"]["case-a"]["extra"], Decimal("1.123456789012345678901"))

    # 관측 묶음 일부가 준비되지 않은 실행은 완료된 자료로 공개되지 않아야 한다.
    def test_unfinished_or_invalid_sinks_never_publish(self):
        for code, reason in [
                ("sys.exit(7)", "processor_failed"),
                ("(sinks / 'audit.json').unlink()", "invalid_input"),
                ("""(sinks / 'audit.json').write_text('[{"body":{}, "body":{}}]')""", "invalid_input"),
                ("p=sinks/'patients.json'; p.write_text(p.read_text().replace('TEST-001','UNKNOWN'))", "patient_mapping"),
                ("p=sinks/'patients.json'; v=json.loads(p.read_text()); p.write_text(json.dumps(v+v))", "invalid_duplicate"),
                ("p=sinks/'audit.json'; v=json.loads(p.read_text()); v[0]['body']['subject']['reference']='Patient/absent'; p.write_text(json.dumps(v))", "invalid_reference")]:
            with self.subTest(reason=reason):
                processor = self.altered_admission(after_eof=code)
                dest = self.work / "invalid.json"
                report = self.verify("--processor", processor, "--case", "training-admission", "--output", dest, code=2)
                self.assertEqual(report["reason"], reason)
                self.assertFalse(dest.exists())

    def test_ack_framing_routing_cardinality_and_utc_validation(self):
        for code, reason in [
                ("reply = reply[1:]", "invalid_ack"), ("reply = reply + reply", "extra_ack"),
                ("reply = reply.replace(b'SALUS', b'OTHER')", "ack_route"),
                ("reply = reply.replace(b'20261119', b'20261319')", "invalid_ack"),
                ("reply = reply[:-2] + b'ZZZ|extra\\r\\x1c\\r'", "invalid_ack")]:
            with self.subTest(reason=reason):
                processor = self.altered_admission(before_reply=code)
                report = self.verify("--processor", processor, "--case", "training-admission", code=2)
                self.assertEqual(report["reason"], reason)
        processor = self.altered_admission(before_reply="reply = reply.replace(b'20261119010000+0000', b'20261119100000+0900')\n")
        dest = self.work / "timezone.json"
        self.assertEqual(self.verify("--processor", processor, "--case", "training-admission", "--output", dest)["status"], "equivalent")
        self.assertEqual(load(dest)["acks"][0]["MSH-7"], "2026-11-19T01:00:00Z")

    # 입력 스트림을 열어 둔 채 ACK를 기다려 정상적인 메시지 단위 처리를 검증한다. EOF 뒤에는 처리기도 종료해야 한다.
    def test_processor_must_ack_before_eof_and_exit_after_it(self):
        for body in (
                "import sys\nsys.stdin.buffer.read()",
                "import subprocess, sys\nsubprocess.Popen([sys.executable, '-c', 'import time; time.sleep(20)'])",
        ):
            processor = self.script(body)
            dest = self.work / "incomplete.json"
            report = self.verify("--processor", processor, "--output", dest, "--timeout", "0.7", code=2)
            self.assertEqual(report["reason"], "processor_timeout")
            self.assertFalse(dest.exists())
        processor = self.altered_admission(after_eof="import time\ntime.sleep(20)")
        report = self.verify("--processor", processor, "--case", "training-admission", "--output", dest,
                             "--timeout", "1", code=2)
        self.assertEqual(report["reason"], "processor_timeout")
        self.assertFalse(dest.exists())

    def test_timed_ack_accepts_only_complete_valid_correlated_expected_responses(self):
        case = ("--case", "training-admission")
        delayed = self.altered_admission(before_reply="import time; time.sleep(0.04)\n")
        destination = self.work / "timed.json"
        report = self.verify(*case, "--processor", delayed, "--ack-deadline-ms", "5000", "--output", destination)
        timing = report["ack_timing"]
        self.assertEqual((report["status"], timing["transport"], timing["deadline_ms"]), ("equivalent", "pipe", 5000))
        elapsed, = timing["elapsed_ns"]["rust"]
        self.assertGreaterEqual(elapsed, 30_000_000)
        self.assertLessEqual(elapsed, 5_000_000_000)
        self.assertNotIn("ack_timing", load(destination))

        for change, reason in (
            ("import time; time.sleep(1)\n", "ack_timeout"),
            ("sys.exit(0)\n", "missing_ack"),
            ("sys.stdout.buffer.write(reply[:-1]); sys.stdout.buffer.flush(); sys.exit(0)\n", "invalid_ack"),
            ("reply = reply[:-1]\n", "ack_timeout"),
            ("reply = b''\n", "ack_timeout"),
            ("reply = reply[1:]\n", "invalid_ack"),
            ("reply = reply.replace(b'SALUS', b'OTHER')\n", "ack_route"),
            ("reply = reply.replace(b'MSA|AA|IN-A01-01', b'MSA|AA|PRIVATE-SENTINEL')\n", "ack_correlation"),
            ("reply = reply.replace(b'MSA|AA|', b'MSA|AE|')\n", "invalid_ack"),
        ):
            with self.subTest(reason=reason, change=change):
                processor = self.altered_admission(before_reply=change)
                output = self.work / "failed.json"
                # EOF and a complete nonmatching frame are given ample time to arrive.
                deadline = "50" if reason == "ack_timeout" else "5000"
                report = self.verify(*case, "--processor", processor, "--ack-deadline-ms", deadline,
                                     "--output", output, code=2)
                expected = {"status": "incomparable", "reason": reason}
                if reason == "ack_timeout":
                    elapsed = report["ack_timeout"]["elapsed_ns"]
                    self.assertIs(type(elapsed), int)
                    self.assertGreater(elapsed, 0)
                    expected["ack_timeout"] = {"request_ordinal": 1, "phase": "frame_wait",
                                               "elapsed_ns": elapsed, "deadline_ms": int(deadline)}
                self.assertEqual(report, expected)
                self.assertFalse(output.exists())

        stalled = self.script("import sys\nsys.stdin.buffer.read()\n")
        report = self.verify(*case, "--processor", stalled, "--ack-deadline-ms", "5000", "--timeout", "0.5", code=2)
        self.assertEqual(report, {"status": "incomparable", "reason": "processor_timeout"})

        changed = self.altered_admission(after_eof="""
p = sinks / 'patients.json'
rows = json.loads(p.read_text())
rows[0]['active'] = False
p.write_text(json.dumps(rows))
""")
        report = self.verify(*case, "--processor", changed, "--ack-deadline-ms", "5000", code=1)
        self.assertEqual(report, {"status": "different", "differences": ["patients"]})

    def test_timed_ack_distinguishes_late_frame_and_validation_at_exact_boundary(self):
        wire, _ = self.raw(frame(self.admission))
        expected, = load(SAMPLES / "reference.json")["acks"]

        async def read(frame_ns, validation_ns, payload=wire.stdout):
            reader = asyncio.StreamReader()
            reader.feed_data(payload)
            with patch.object(rehearse.time, "monotonic_ns", side_effect=(100, 100 + frame_ns, 100 + validation_ns)):
                return await rehearse.read_timed_ack(reader, self.admission, expected, 20, request_ordinal=7)

        bound = 20_000_000
        ack, elapsed = asyncio.run(read(bound, bound))
        self.assertEqual((ack["MSA-2"], elapsed), ("IN-A01-01", bound))
        for frame_ns, validation_ns, phase in ((bound, bound + 1, "post_validation"),
                                               (bound + 1, bound + 2, "frame_wait")):
            with self.subTest(phase=phase):
                with self.assertRaises(rehearse.AckDeadlineExceeded) as raised:
                    asyncio.run(read(frame_ns, validation_ns))
                self.assertEqual(raised.exception.reason, "ack_timeout")
                expected_elapsed = frame_ns if phase == "frame_wait" else validation_ns
                self.assertEqual(raised.exception.details, {"request_ordinal": 7, "phase": phase,
                                                           "elapsed_ns": expected_elapsed, "deadline_ms": 20})

        mismatch = wire.stdout.replace(b"MSA|AA|IN-A01-01", b"MSA|AA|PRIVATE-SENTINEL")
        with self.assertRaises(rehearse.compare.Incomparable) as raised:
            asyncio.run(read(bound + 1, bound + 2, mismatch))
        self.assertEqual(raised.exception.reason, "ack_correlation")
        self.assertNotIsInstance(raised.exception, rehearse.AckDeadlineExceeded)

    def test_new_capture_preserves_existing_file_and_reports_missing_executable(self):
        dest = self.work / "original.json"
        dest.write_bytes(b"original")
        report = self.verify("--processor", self.processor, "--output", dest, code=2)
        self.assertEqual(report["reason"], "output_exists")
        self.assertEqual(dest.read_bytes(), b"original")
        self.assertEqual(self.verify("--processor", self.work / "missing", code=2)["reason"], "processor_unavailable")


    def test_terminal_startup_notice_precedes_processing(self):
        from io import StringIO

        notice = "Salus M2 A01 synthetic demo. For training and debugging only. Do not use in production.\n"
        for terminal in (False, True):
            stderr, stdout = StringIO(), StringIO()

            def run(args):
                self.assertEqual(args.case, "training-admission")
                self.assertEqual(stderr.getvalue(), notice if terminal else "")
                self.assertEqual(stdout.getvalue(), "")
                return 0, {"status": "equivalent", "differences": []}

            with self.subTest(terminal=terminal), patch.object(sys, "argv", ["rehearse.py", "--case", "training-admission"]), \
                    patch.object(sys, "stderr", stderr), patch.object(stderr, "isatty", return_value=terminal), \
                    patch.object(sys, "stdout", stdout), patch.object(rehearse, "rehearse", side_effect=run):
                self.assertEqual(rehearse.main(), 0)
                self.assertEqual(json.loads(stdout.getvalue()), {"status": "equivalent", "differences": []})
                self.assertEqual(stderr.getvalue(), notice if terminal else "")

    def test_terminal_stderr_notice_keeps_public_json_and_piped_run_quiet(self):
        import os
        import pty
        import select

        cmd = [sys.executable, "-IB", M2 / "rehearse.py", "--case", "training-admission",
               "--processor", self.processor]
        pipe = subprocess.run(cmd, cwd=self.work, capture_output=True, timeout=30)
        self.assertEqual((pipe.returncode, pipe.stderr), (0, b""))
        self.assertEqual(json.loads(pipe.stdout), {"status": "equivalent", "differences": []})

        master, slave = pty.openpty()
        try:
            run = subprocess.run(cmd, cwd=self.work, stdout=subprocess.PIPE, stderr=slave, timeout=30)
            self.assertEqual((run.returncode, run.stdout), (0, pipe.stdout))
            self.assertTrue(select.select([master], [], [], 0)[0], "no operator startup notice")
            self.assertEqual(os.read(master, 1024).replace(b"\r\n", b"\n"),
                             b"Salus M2 A01 synthetic demo. For training and debugging only. Do not use in production.\n")
            self.assertFalse(select.select([master], [], [], 0)[0])
        finally:
            os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
