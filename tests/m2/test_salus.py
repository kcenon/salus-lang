"""공개 리허설, 전송과 컴파일러 CLI를 통한 실시간 A01 비교이다."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
M2 = ROOT / "review/m2-equivalence"
SALUS = ROOT / "compiler/prototype/build/salus"
SOURCE = M2 / "admission.sal"
ENGINES = ("rust", "ast", "mir", "native")


class SalusAdmission(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.bin = Path(tmp.name)
        cls.rust = cls.bin / "rust admission"
        cls.native = cls.bin / "native admission"
        subprocess.run(["make", "-s", "-C", str(ROOT / "compiler/prototype"), "all"],
                       check=True, stdout=subprocess.PIPE, timeout=300)
        subprocess.run(["rustc", "--edition=2021", str(M2 / "processor.rs"), "-o", cls.rust], check=True)
        subprocess.run([SALUS, "build", "-o", cls.native, SOURCE], check=True, timeout=60)
        cls.request = json.loads((M2 / "examples/reference.json").read_text())["inputs"][0]

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)

    def report(self, *flags, reference=None, tool=M2, code=0):
        run = subprocess.run([sys.executable, "-IB", tool / "rehearse.py", "--engine", "all",
                              "--processor", reference or self.rust, "--salus", SALUS, *flags],
                             cwd=self.work, capture_output=True, timeout=60)
        self.assertEqual((run.returncode, run.stderr), (code, b""), run.stdout)
        self.assertNotIn(b"TEST-", run.stdout)
        self.assertNotIn(bytes(self.work), run.stdout)
        return json.loads(run.stdout)

    def raw(self, engine, wire, worker=None):
        commands = {"ast": [SALUS, "run", "--engine", "ast", SOURCE],
                    "mir": [SALUS, "run", "--engine", "mir", SOURCE], "native": [self.native]}
        with tempfile.TemporaryDirectory(dir=self.work) as store:
            if engine == "rust":
                command = [self.rust, store]
            else:
                command = [sys.executable, "-IB", M2 / "salus_transport.py", store, *(worker or commands[engine])]
            run = subprocess.run(command, input=wire, capture_output=True, timeout=30)
            files = {p.name: json.loads(p.read_bytes()) for p in Path(store).iterdir()}
        return run, files

    @staticmethod
    def wire(*messages):
        return b"".join(b"\x0b" + m.encode() + b"\x1c\r" for m in messages)

    def test_prebuilt_ack_workers_run_without_build_tools(self):
        env = dict(os.environ, PATH=str(self.work), SALUS_CLANGXX=str(self.work / "missing"))
        for engines, count in (("all", 8), ("native,rust", 4)):
            with self.subTest(engines=engines):
                raw = self.work / "measure.jsonl"
                run = subprocess.run(
                    [sys.executable, "-IB", M2 / "measure_ack.py", "--engines", engines, "--repeats", "1",
                     "--processor", self.rust, "--native-processor", self.native, "--salus", SALUS,
                     "--ack-deadline-ms", "5000", "--fail-on-error", "--raw-jsonl", raw],
                    cwd=self.work, env=env, capture_output=True, timeout=60)
                self.assertEqual(run.returncode, 0, (run.stdout, run.stderr))
                summary = json.loads(run.stdout)
                self.assertEqual(summary["totals"]["completed"], count)
                self.assertEqual(summary["totals"]["total_acks"], count // 2 * 9)
                if engines == "all":
                    for line in raw.read_text(encoding="utf-8").splitlines():
                        self.assertEqual(set(json.loads(line)["report"]["against_rust"]), set(ENGINES[1:]))

    def test_explicit_native_worker_never_falls_back_to_a_build(self):
        worker = self.work / "not an executable"
        for state in ("missing", "non-executable"):
            if state == "non-executable":
                worker.write_bytes(b"")
                worker.chmod(0o600)
            with self.subTest(state=state):
                report = self.report("--native-processor", worker, "--case", "training-admission", code=2)
                self.assertEqual(report["expected"]["native"]["reason"], "processor_unavailable")
                self.assertEqual(report["against_rust"]["native"]["status"], "incomparable")

    # 독립 기대값과 각 처리기의 실제 출력을 먼저 대조해 두 언어가 같은 오류를 낼 때도 검출한다.
    def test_registered_cases_verify_four_live_outputs_and_three_rust_comparisons(self):
        for case, count in (("training-admission", 1), ("retry-and-rejection", 8)):
            with self.subTest(case=case):
                saved = self.work / case
                report = self.report("--case", case, "--output", saved)
                self.assertEqual(report["status"], "equivalent")
                self.assertEqual(set(report["expected"]), set(ENGINES))
                self.assertEqual(set(report["against_rust"]), set(ENGINES[1:]))
                for result in (*report["expected"].values(), *report["against_rust"].values()):
                    self.assertEqual(result, {"status": "equivalent", "differences": []})
                captures = {engine: json.loads((saved / (engine + ".json")).read_bytes()) for engine in ENGINES}
                self.assertNotEqual(captures["rust"]["patients"]["case-a"]["id"], captures["ast"]["patients"]["case-a"]["id"])
                self.assertNotEqual(captures["rust"]["acks"][0]["MSH-10"], captures["ast"]["acks"][0]["MSH-10"])
                for c in captures.values():
                    self.assertEqual((len(c["inputs"]), len(c["acks"])), (count, count))
                existing = self.report("--case", case, "--output", saved, code=2)
                self.assertEqual(existing["reason"], "output_exists")

    def test_unregistered_messages_match_missing_pid_bad_structure_and_namespace(self):
        msg = self.request
        header, segments = msg.split("\r", 1)
        variants = [
            (msg.replace("PID|", "ZZZ|"), "AE"),
            (msg.replace("TEST-001^^^SYNTH^MR", "^^^SYNTH^MR"), "AE"),
            (header.rsplit("|", 1)[0] + "\r" + segments, "AR"),
            (msg + "PID|1||OTHER^^^SYNTH^MR\r", "AR"),
            (msg + "BADTAG|unexpected\r", "AR"),
            (msg + header + "\r", "AR"),
            (msg.replace("^^^SYNTH^MR", "^^^FOREIGN^MR"), "AR"),
            (msg.replace("TEST-001", "A~B"), "AR"),
            (msg.replace("TEST-001", "A&B"), "AR"),
            (msg.replace("TEST-001", "A\\B"), "AR"),
            (msg.replace("|2.5.1\r", "|2.5.1|||AL|AL\r"), "AR"),
            (msg.replace("TEST-001", "UNLISTED_9").replace("^^^SYNTH^MR", "^^^SYNTH^MR^^"), "AA"),
        ]
        # 새 제어 ID는 수락된 키 충돌을 피한다. 마지막 식별자는 어떤 골든 캡처에도 없다.
        wire = self.wire(*(raw.replace("IN-A01-01", "ALT-" + str(i)) for i, (raw, _) in enumerate(variants)))
        for engine in ENGINES:
            with self.subTest(engine=engine):
                run, files = self.raw(engine, wire)
                self.assertEqual(run.returncode, 0, run.stderr)
                acks = [ack for ack in run.stdout.split(b"\x1c\r") if ack]
                self.assertEqual(len(acks), len(variants))
                for i, (ack, (_, code)) in enumerate(zip(acks, variants)):
                    self.assertIn(f"\rMSA|{code}|ALT-{i}\r".encode(), ack)
                    self.assertEqual(b"ERR|||101^Required field missing^HL70357\r" in ack, code == "AE")
                patient, = files["patients.json"]
                self.assertEqual(patient["identifier"][0]["value"], "UNLISTED_9")
                audit, = files["audit.json"]
                self.assertEqual(audit["body"]["subject"]["reference"], "Patient/" + patient["id"])

    def test_new_admissions_share_patient_and_conflicting_replay_aborts(self):
        msg = self.request.replace("TEST-001", "FRESH-129")
        another = msg.replace("IN-A01-01", "ANOTHER")
        for engine in ENGINES:
            with self.subTest(engine=engine):
                run, saved = self.raw(engine, self.wire(msg, another, msg))
                self.assertEqual(run.returncode, 0, run.stderr)
                acks = run.stdout.split(b"\x1c\r")
                self.assertEqual(acks[0], acks[2])
                resource, = saved["patients.json"]
                audit = saved["audit.json"]
                self.assertEqual([r["body"]["subject"]["reference"] for r in audit], ["Patient/" + resource["id"]] * 2)
                self.assertEqual(len({r["record_id"] for r in audit}), 2)
                failed, partial = self.raw(engine, self.wire(msg, msg.replace("FRESH-129", "OTHER")))
                self.assertNotEqual(failed.returncode, 0)
                self.assertEqual(failed.stdout.count(b"MSA|AA|"), 1)
                self.assertEqual(partial, {})

    # PID가 메시지 뒤쪽에 있어도 빠짐없이 찾는지 확인한다. 입력 길이에 비례해 호출 스택을 소모하는 구현을 구별한다.
    def test_pid_beyond_the_language_call_limit_is_still_seen(self):
        # 선형 재귀 순회는 PID에 도달하기 전에 256프레임 한도를 소진한다.
        raw = self.request.replace("PID|", "ZZZ|synthetic\r" * 300 + "PID|")
        for engine in ENGINES:
            with self.subTest(engine=engine):
                run, stores = self.raw(engine, self.wire(raw))
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertIn(b"MSA|AA|IN-A01-01\r", run.stdout)
                self.assertEqual(len(stores["patients.json"]), 1)
                self.assertEqual(len(stores["audit.json"]), 1)

    def test_shared_wrong_handler_still_fails_every_oracle(self):
        project = self.work / "changed sources"
        project.mkdir()
        for name in ("rehearse.py", "compare.py", "salus_transport.py"):
            shutil.copyfile(M2 / name, project / name)
        shutil.copytree(M2 / "examples", project / "examples")
        body = SOURCE.read_text()
        self.assertEqual(body.count("MSA|{code}|{control}"), 1)
        (project / "admission.sal").write_text(body.replace("MSA|{code}|{control}", "MSA|{code}|OTHER"))
        changed = self.report("--case", "training-admission", "--output", self.work / "wrong",
                              tool=project, code=1)
        self.assertEqual(changed["expected"]["rust"]["status"], "equivalent")
        difference = {"status": "different", "differences": ["acks"]}
        for engine in ENGINES[1:]:
            self.assertEqual(changed["expected"][engine], difference)
            self.assertEqual(changed["against_rust"][engine], difference)
            self.assertTrue((self.work / "wrong" / (engine + ".json")).is_file())
        # 같은 잘못된 핸들러를 참조 슬롯에도 넣는다. 일치하는 피어끼리는 이를 검증할 수 없다.
        substitute = self.work / "reference"
        substitute.write_text(f"#!{sys.executable}\nimport os, sys\n"
                              f"os.execv(sys.executable, [sys.executable, '-IB', {str(project / 'salus_transport.py')!r}, "
                              f"sys.argv[1], {str(SALUS)!r}, 'run', {str(project / 'admission.sal')!r}])\n")
        substitute.chmod(0o700)
        report = self.report("--case", "training-admission", reference=substitute, tool=project, code=1)
        self.assertEqual(report["status"], "different")
        self.assertTrue(all(r == {"status": "different", "differences": ["acks"]} for r in report["expected"].values()))
        self.assertTrue(all(r["status"] == "equivalent" for r in report["against_rust"].values()))

    def test_engine_unavailable_keeps_completed_checks_and_no_partial_bundle(self):
        output = self.work / "captures"
        report = self.report("--case", "training-admission", "--output", output,
                             reference=self.work / "missing", code=2)
        self.assertEqual(report["expected"]["rust"]["reason"], "processor_unavailable")
        self.assertTrue(all(report["expected"][e]["status"] == "equivalent" for e in ENGINES[1:]))
        self.assertTrue(all(r["status"] == "incomparable" for r in report["against_rust"].values()))
        self.assertFalse(output.exists())

    def test_unfinished_handler_and_bad_wire_do_not_publish_effects(self):
        source = self.work / "aborted.sal"
        source.write_text(r'''module aborted;
fn main() {
    let msg = io::read_line();
    io::println("PUT\tkey\tvalue");
    io::println("PATIENT\t{\"id\":\"transient\"}");
    io::println("AUDIT\t{}");
    io::println("ACK\tMSA|AA|temporary\r");
    assert(false);
}''')
        for wire, worker in [(self.wire(self.request), [SALUS, "run", source]),
                             (self.wire(self.request.replace("LAB-A", "LAB\nA")), None),
                             (self.wire(self.request)[:-1], None),
                             (self.wire(self.request).replace(b"LAB-A", b"LAB\xff"), None)]:
            with self.subTest(worker=bool(worker), length=len(wire)):
                run, files = self.raw("mir", wire, worker)
                self.assertNotEqual(run.returncode, 0)
                self.assertEqual((run.stdout, files), (b"", {}))

    def test_classifier_project_verifies_the_actual_worker_controls(self):
        project = M2 / "admission.salproj"
        controls = {
            "01-ISSUER": ("HZ-M3-A01-01", "classifies_only_the_supported_issuer_and_identifier_type"),
            "03-ASCII": ("HZ-M3-A01-03", "classifies_ascii_with_no_charset_declaration"),
            "06-MODE": ("HZ-M3-A01-06", "classifies_training_and_debugging_but_rejects_production"),
        }
        expected = {f"{prefix}-M3-A01-{key}": values for key, values in controls.items()
                    for prefix in ("REQ", "RC")}
        trace = subprocess.run([SALUS, "trace", "--json", project], check=True, capture_output=True, timeout=30)
        self.assertEqual(trace.stderr, b"")
        report = json.loads(trace.stdout)
        self.assertIs(report["allInputsChecked"], True)
        self.assertEqual(report["errors"], [])
        self.assertCountEqual([row["id"] for row in report["rows"]], expected)
        for row in report["rows"]:
            with self.subTest(control=row["id"]):
                hazard, test_name = expected[row["id"]]
                if row["id"].startswith("REQ-"):
                    self.assertEqual(row["kind"], "requirement")
                    self.assertEqual(Path(row["inventory"]["file"]), project.with_suffix(".requirements.txt"))
                else:
                    self.assertEqual((row["kind"], row["hazard"]), ("risk_control", hazard))
                    self.assertNotIn("inventory", row)
                implementation, = row["implementations"]
                self.assertEqual((Path(implementation["file"]), implementation["name"]), (SOURCE, "classify"))
                test, = row["tests"]
                self.assertEqual((Path(test["file"]), test["name"]), (SOURCE, test_name))
        result = subprocess.run([SALUS, "verify", project], check=True, capture_output=True, timeout=60)
        self.assertEqual(result.stderr, b"")
        self.assertIn(b"3 passed, 0 failed, 0 errors", result.stdout)


if __name__ == "__main__":
    unittest.main()
