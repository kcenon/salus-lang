"""Salus prototype CLI regression suite (test_cli)."""
import hashlib
import itertools
import json
import operator
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import contextmanager
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import cli_test_harness  # noqa: E402
from cli_test_harness import (  # noqa: E402
    BINARY,
    FIXTURE_KEY,
    GUARDS,
    LINKED_ORDER,
    RECORDING_CASES,
    ROOT,
    SANITIZE_NATIVE_REPL,
    EditorChannel,
    PrototypeCLIBase,
    dynamic_asan_runtime,
    invoke,
    linked_digest,
    linked_sources,
    program,
    record_field,
    record_payload,
    revision_tail,
    run_cli_unittest,
    sha_hex,
)


class PrototypeCLI(PrototypeCLIBase):

    def test_project_selects_entry_and_checks_from_the_manifest_directory(self):
        root = self.source.parent
        checks = root / "검증 자료"
        checks.mkdir()
        entry = checks / "batch result.sal"
        entry.write_bytes((ROOT / "examples/traceability.sal").read_bytes())
        extra = checks / "other.sal"
        extra.write_text("module other; #[test] fn extra() {}", encoding="utf-8")
        ids = root / "ids.txt"
        ids.write_text("REQ-BATCH-SIZE\n", encoding="utf-8")
        proj = root / "배치.salproj"
        proj.write_text('\ufeff/* outer /* inner */ */ requirements "ids.txt";\r\n'
                        'checks "검증 자료"; // scope\r\nentry "검증 자료/batch result.sal";', encoding="utf-8")
        info = invoke("project", proj)
        self.assertEqual(json.loads(info.stdout), {"salusProject": 1, "entry": str(entry.absolute()),
                         "checks": str(checks.absolute()), "requirements": str(ids.absolute())})
        self.assertEqual(invoke("check", proj).returncode, 0)
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, proj)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "true\n", ""))
        binary = root / "native result"
        self.assertEqual(invoke("build", "-o", binary, proj).returncode, 0)
        self.assertEqual(subprocess.check_output([binary], timeout=10), b"true\n")
        self.assertEqual({c["name"] for c in self.suite("--list", target=proj)["cases"]},
                         {"accepts_endpoints", "rejects_outside_range", "extra"})
        verified = invoke("verify", proj)
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("2 IDs, 0 issues", verified.stdout)
        self.assertIn("3 passed, 0 failed", verified.stdout)
        ids.write_text("REQ-MISSING\n", encoding="utf-8")
        self.assertEqual(invoke("trace", proj).returncode, 1)
        linked = invoke("verify", proj)
        self.assertEqual(linked.returncode, 1)
        self.assertIn("E_TRACE_IMPLEMENTATION", linked.stderr)
        self.assertNotIn(" passed,", linked.stdout)
        ids.write_text("REQ-BATCH-SIZE\n", encoding="utf-8")
        extra.write_text("module other; #[test] fn extra() { assert(false); }", encoding="utf-8")
        self.assertEqual(invoke("verify", proj).returncode, 1)

    def test_project_schema_rejects_typos_and_keeps_direct_source_and_stdin(self):
        proj = self.source.with_suffix(".salproj")
        self.write("module direct; fn main() { let entry = true; let checks = entry; io::println(checks); } "
                   "#[test] fn smoke() {}")
        proj.write_text('entry "case.sal";', encoding="utf-8")
        info = json.loads(invoke("project", proj).stdout)
        self.assertEqual((info["checks"], info["requirements"]), (info["entry"], None))
        self.assertEqual(invoke("verify", proj).returncode, 0)
        for text, line, col in [("", 1, 1), ('entry "case.sal";\nentry "case.sal";', 2, 1),
                                ('source "case.sal";', 1, 1), ('entry "x.toml";', 1, 7),
                                ('entry "";', 1, 7), ('entry "x\\0.sal";', 1, 7),
                                ('entry case;', 1, 7), ('entry "case.sal"', 1, 17)]:
            with self.subTest(text=text):
                proj.write_text(text, encoding="utf-8")
                bad = invoke("check", proj)
                self.assertEqual(bad.returncode, 1, bad)
                self.assertIn(f"{proj}:{line}:{col}: [E_", bad.stderr)
        self.assertEqual(self.suite(target=proj, status=1)["errors"][0]["code"], "E_PROJECT")
        self.assertFalse(self.trace_report(target=proj, status=1)["allInputsChecked"])
        stdin = subprocess.run([str(BINARY), "check", "--stdin", str(proj)], input=self.source.read_bytes(),
                               capture_output=True, timeout=5)
        self.assertEqual((stdin.returncode, stdin.stderr), (0, b""))
        self.assertEqual(invoke("run", self.source).stdout, "true\n")

    def test_local_modules_run_the_repository_example_in_all_engines_and_project_commands(self):
        example = ROOT / "examples/modules"
        expected = ("250 mL over 120 min\n125 mL/h\nwithin the pump limit\n25\naccepted at 125 mL/h\n"
                    "1000 mL/h exceeds 500 mL/h\nnothing to infuse\n17\ntrue\nsegments 125, 1000 mL/h\n"
                    "pressure 40, 90 at tick 4\nhigh pressure 1\ntrue\n")
        audit = "audit:sensor 1 stopped\naudit:sensor 4 stopped\n"  # dose.pump의 센서마다 정확히 한 번이다.
        self.assertEqual((invoke("check", example / "app.sal").returncode), 0)
        # dose.pump의 스코프·CPU 잡·채널·타이머·원자 변수는 모든 스케줄에서 같은 출력과 같은 참조 트레이스를 낸다.
        binary = self.source.parent / "infusion"
        self.assertEqual(invoke("build", "-o", binary, "--trace-tasks", example / "infusion.salproj").returncode, 0)
        for order in ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first"):
            observed = []
            for engine in ("ast", "mir"):
                observed.append(invoke("run", "--engine", engine, "--schedule", order, "--trace-tasks",
                                       example / "app.sal"))
            observed.append(subprocess.run([binary, "--schedule", order], capture_output=True, text=True, timeout=10))
            for run in observed:
                self.assertEqual((run.returncode, run.stdout), (0, expected), (order, run.stderr))
                self.assertEqual(run.stderr, observed[0].stderr, order)
                self.assertEqual([line for line in run.stderr.splitlines() if line.startswith("audit:")],
                                 audit.splitlines())
        for workers in ((), ("--job-workers", "0"), ("--job-workers", "2"), ("--job-worker-order", "Low,High")):
            native = self.native(example / "infusion.salproj", *workers)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, audit), workers)
        self.assertEqual(invoke("run", example / "infusion.salproj").stdout, expected)
        verified = invoke("verify", example / "infusion.salproj")
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("5 IDs, 0 issues", verified.stdout)
        self.assertIn("6 passed, 0 failed, 0 errors", verified.stdout)
        # 디렉터리를 범위로 주면 그 디렉터리가 모듈 뿌리다. 가져온 모듈의 테스트는 그 모듈 파일에서만 센다.
        listed = self.suite("--list", target=example)
        self.assertEqual(sorted((Path(c["file"]).name, c["name"]) for c in listed["cases"]),
                         [("app.sal", "a_late_sensor_is_cancelled_at_the_deadline"),
                          ("app.sal", "labels_come_from_each_module"), ("app.sal", "rounds_to_the_nearest_ml_per_hour"),
                          ("app.sal", "short_infusion_exceeds_the_pump_limit"),
                          ("app.sal", "verdicts_keep_their_payload_across_modules"), ("round.sal", "rounds_half_up")])
        single = self.suite("--engines=both", target=example / "app.sal")
        self.assertEqual([c["status"] for c in single["cases"]], ["passed"] * 5)
        rows = {r["id"]: r for r in self.trace_report(target=example / "infusion.salproj")["rows"]}
        self.assertEqual(sorted(Path(i["file"]).name for i in rows["REQ-INF-RATE"]["implementations"]),
                         ["rate.sal", "round.sal"])
        self.assertEqual([Path(t["file"]).name for t in rows["REQ-INF-LABEL"]["tests"]], ["app.sal"])
        # 판정 타입은 dose.order가 정의하고, 그 타입을 쓰는 구현은 limit.sal과 시작 소스에 있다.
        self.assertEqual(sorted(Path(i["file"]).name for i in rows["REQ-INF-VERDICT"]["implementations"]),
                         ["app.sal", "limit.sal"])
        self.assertEqual([Path(i["file"]).name for i in rows["REQ-INF-MONITOR"]["implementations"]], ["pump.sal"])

    def test_module_diagnostics_name_the_original_file_and_stop_before_output(self):
        root = self.modules({
            "lib/a.sal": "module lib.a;\nimport lib.b;\nexport fn f() -> i32 { 1 }\n",
            "lib/b.sal": "module lib.b;\nimport lib.a;\nexport fn g() -> i32 { 2 }\n",
            "lib/back.sal": "module lib.back;\nimport experiment;\nexport fn f() -> i32 { 1 }\n",
            "lib/named.sal": "module wrong.name;\nexport fn f() -> i32 { 1 }\n",
            "lib/bad.sal": "module lib.bad;\n\nexport fn f() -> i32 { true }\n",
            "lib/broken.sal": "module lib.broken;\nexport fn f() -> i32 { let = 1; }\n",
            "lib/priv.sal": "module lib.priv;\nfn hidden() -> i32 { 1 }\nexport fn shown() -> i32 { hidden() }\n",
            "lib/outer.sal": "module lib.outer;\nimport lib.priv;\nexport fn outer() -> i32 { priv::shown() }\n",
            "a/util.sal": "module a.util;\nexport fn f() -> i32 { 1 }\n",
            "b/util.sal": "module b.util;\nexport fn f() -> i32 { 2 }\n",
            "my/io.sal": "module my.io;\nexport fn f() -> i32 { 1 }\n",
        })
        here = self.source
        cases = [
            ("import lib.missing;", "", here, 2, 8, "E_MODULE_NOT_FOUND", "lib/missing.sal"),
            ("import lib.named;", "", root / "lib/named.sal", 1, 8, "E_MODULE_NAME", "module lib.named;"),
            ("import lib.a;", "", root / "lib/b.sal", 2, 8, "E_MODULE_CYCLE", "`lib.a` -> `lib.b` -> `lib.a`"),
            ("import lib.back;", "", root / "lib/back.sal", 2, 8, "E_MODULE_CYCLE",
             "`experiment` -> `lib.back` -> `experiment`"),
            ("import a.util;\nimport b.util;", "", here, 3, 8, "E_MODULE_QUALIFIER", "import a.util;"),
            ("import std.io;\nimport my.io;", "", here, 3, 8, "E_MODULE_QUALIFIER", "import std.io;"),
            ("import my.io;", "", here, 2, 8, "E_MODULE_QUALIFIER", "built-in namespace"),
            ("import a.util;\nenum util { One }", "", here, 2, 8, "E_MODULE_QUALIFIER", "struct or enum"),
            ("import lib.priv;", "let x = priv::hidden();", here, 5, 13, "E_MODULE_PRIVATE", "export fn hidden"),
            ("import lib.priv;", "let x = priv::absent();", here, 5, 13, "E_NAME", "has no function `absent`"),
            # 간접으로 연결된 모듈은 이 파일에서 보이지 않는다. 메시지도 그 모듈의 존재를 알리지 않는다.
            ("import lib.outer;", "let x = priv::shown();", here, 5, 13, "E_NAME", "direct import"),
            ("import lib.priv;", "let x = hidden();", here, 5, 13, "E_NAME", "check the spelling"),
            ("import lib.bad;", "", root / "lib/bad.sal", 3, 24, "E_TYPE", "expects i32"),
            ("import lib.broken;", "", root / "lib/broken.sal", 2, 28, "E_SYNTAX", None),
        ]
        for header, body, path, line, column, code, text in cases:
            with self.subTest(header=header, body=body):
                self.entry(header, body)
                prefix = f"{path}:{line}:{column}: [{code}] "
                for args in (("check",), ("run",), ("run", "--engine", "mir"), ("emit-llvm",)):
                    result = invoke(*args, self.source)
                    self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                    self.assertTrue(result.stderr.startswith(prefix) and result.stderr.count("\n") == 1, result.stderr)
                    if text: self.assertIn(text, result.stderr)
                if "outer" in header: self.assertNotIn("lib.priv", result.stderr)
        self.entry("import lib.priv;", "let x = shown();")
        self.assertIn("exports it as `priv::shown`", invoke("check", self.source).stderr)
        # 내장 라이브러리 import는 파일에서 찾지 않으며, 서로 겹쳐도 예전처럼 받아들인다.
        self.entry("import std.io;\nimport std.io;\nimport med.io;")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\n")
        # 여러 진단을 모을 때도 각 진단은 자기 파일의 위치를 쓴다.
        self.entry("import lib.priv;\nimport lib.bad;", "let x = priv::hidden();")
        many = invoke("check", "--max-errors", "5", self.source)
        self.assertEqual(many.stderr.splitlines(), [
            f"{here}:6:13: [E_MODULE_PRIVATE] `hidden` is private to module `lib.priv`; declare it `export fn hidden` "
            "to call it from another module",
            f"{root / 'lib/bad.sal'}:3:24: [E_TYPE] return value of `f` expects i32 but receives bool"])

    def test_runtime_failures_inside_imported_modules_report_the_module_in_every_engine(self):
        root = self.modules({"lib/calc.sal": "module lib.calc;\nexport fn checked(x: i32) -> i32\n    pre(x >= 0)\n"
                                             "{\n    x * 1000000\n}\n"})
        library = root / "lib/calc.sal"
        self.write("module experiment;\nimport lib.calc;\nfn main() {\n    io::println(\"before\");\n"
                   "    io::println(calc::checked(5000));\n}\n#[test]\nfn negative() { let v = calc::checked(-1); }\n")
        overflow = f"{library}:5:7: [E_RUNTIME] i32 overflow in `*`\n"
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (1, "before\n", overflow))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (1, "before\n", overflow))
        # 행·열은 테스트 파일의 위치로 남기고, 가져온 모듈의 실제 위치는 origin에 둔다.
        report = self.suite("--engines=both", status=1)
        self.assertEqual(report["cases"][0]["failure"], {
            "line": 8, "column": 4, "code": "E_RUNTIME", "message": "precondition failed in `checked`",
            "origin": {"file": str(library), "line": 3, "column": 5}})
        # 네이티브 단독 실행은 런타임 출력 대신 종료 레코드의 위치만 읽는다. 그 위치도 가져온 모듈의 파일이다.
        text = invoke("test", "--engines=native", self.source)
        self.assertIn(f"{library}:3:5: [E_RUNTIME] native test panicked\n", text.stderr)
        self.assertIn(f"{library}:3:5: [E_RUNTIME] precondition failed in `checked`\n",
                      invoke("test", "--engines=mir", self.source).stderr)
        explored = invoke("run", "--explore-schedules", self.source)
        self.assertEqual(explored.returncode, 1)
        failure = json.loads(explored.stdout)["failure"]
        self.assertEqual((failure["file"], failure["line"], failure["column"]), (str(library), 5, 7))
        self.assertTrue(explored.stderr.endswith(overflow))

    def test_cpu_jobs_run_imported_functions_and_report_their_failures(self):
        root = self.modules({"lib/work.sal": "module lib.work;\nexport fn square(x: i32) -> i32\n    pre(x < 100)\n"
                                             "{\n    x * x\n}\n"})
        program = ("module experiment;\nimport lib.work;\nexport async fn main() {\n    task::scope(async |s| {\n"
                   "        s.spawn_parallel(work::square(3), task::Priority::Low);\n"
                   "        s.spawn_parallel(work::square(ARG), task::Priority::High);\n"
                   "        let a = s.join_next().await;\n        let b = s.join_next().await;\n"
                   "        io::println(a + b);\n    }).await;\n}\n")
        failure = f"{root / 'lib/work.sal'}:3:5: [E_RUNTIME] precondition failed in `square`\n"
        for argument, status, stdout, stderr in (("4", 0, "25\n", ""), ("400", 1, "", failure)):
            with self.subTest(argument=argument):
                self.write(program.replace("ARG", argument))
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (status, stdout, stderr))
                for workers in ((), ("--job-workers", "2")):
                    native = self.native(self.source, *workers)
                    self.assertEqual((native.returncode, native.stdout, native.stderr), (status, stdout, stderr))

    def test_task_operations_in_imported_modules_fail_at_their_own_file_in_every_engine(self):
        root = self.modules(self.TASK_MODULES)
        ops = root / "lib/ops.sal"
        for body, line, column, message, audit in (
                ("ops::capacity(0).await;", 3, 44, "channel capacity must be positive", ""),
                ("ops::sleep(-1).await;", 4, 33, "timer tick must be nonnegative", ""),
                ("ops::deadline(-2).await;", 5, 45, "timer tick must be nonnegative", ""),
                ("ops::empty().await;", 6, 61, "no CPU job to collect in this scope", ""),
                # 자식의 실패는 두 소멸자를 한 번씩 실행한 뒤 자식 파일의 위치로 보고한다.
                ("ops::spawn_fail(0).await;", 7, 71, "i32 division by zero", "audit:child\naudit:parent\n"),
                ("ops::job_fail(0).await;", 9, 26, "precondition failed in `kernel`", "")):
            with self.subTest(body=body):
                self.task_entry(body)
                expected = (1, "before\n", f"{audit}{ops}:{line}:{column}: [E_RUNTIME] {message}\n")
                self.assert_engines(expected, (), ("--job-workers", "2"))
        # 두 대기자의 행·열이 같다. 기본 순서는 먼저 멈춘 left를, load-first는 마지막 자식인 right를 고른다.
        self.task_entry("let a = channel::bounded(1);\n    let b = channel::bounded(1);\n"
                        "    task::scope(async |s| { s.spawn(left::wait(a)); s.spawn(right::wait(b)); }).await;")
        for order, name, task in (("receiver-first", "left", 1), ("load-first", "right", 2)):
            with self.subTest(order=order):
                stderr = (f"{root / 'lib' / name}.sal:3:15: [E_RUNTIME] task deadlock: task {task} blocked on "
                          "receive (3 task(s) blocked)\n")
                self.assert_engines((1, "before\n", stderr), schedule=("--schedule", order))
        # 테스트 보고서는 행·열을 테스트 함수에 두고, 실제 파일·행·열은 세 엔진 모두 origin에 둔다.
        self.write("module experiment;\nimport lib.ops;\nimport lib.left;\nimport lib.right;\n"
                   "#[test]\nasync fn bad_capacity() { ops::capacity(0).await; }\n"
                   "#[test]\nasync fn stuck() {\n    let a = channel::bounded(1);\n    let b = channel::bounded(1);\n"
                   "    task::scope(async |s| { s.spawn(left::wait(a)); s.spawn(right::wait(b)); }).await;\n}\n")
        for engines in ("ast", "mir", "native", "both"):
            report = self.suite("--engines=" + engines, status=1)
            self.assertEqual([(c["line"], c["failure"]["line"], c["failure"]["origin"]) for c in report["cases"]], [
                (6, 6, {"file": str(ops), "line": 3, "column": 44}),
                (8, 8, {"file": str(root / "lib/left.sal"), "line": 3, "column": 15})], engines)
        # 다중 파일 모듈만 `_at` 진입점을 쓴다. 단일 파일 모듈의 태스크 연산은 이전 행·열 ABI 그대로다. 기록 가능한
        # 진입 래퍼는 둘 다 경로 표를 받으며, 단일 파일 모듈의 표에는 시작 소스 하나만 있다.
        self.task_entry("ops::capacity(1).await;")
        linked = invoke("emit-llvm", self.source).stdout
        self.assertIn("@salus.sources = private unnamed_addr constant [4 x ptr]", linked)
        self.assertIn("call i32 @salus_channel_new_at(i32 %", linked)
        self.assertRegex(linked, r"call i32 @salus_tasks_main_native\(i32 %argc, ptr %argv, ptr @salus\.entry, "
                                 r"ptr @salus\.sources, i32 4, ")
        single = invoke("emit-llvm", ROOT / "examples/cpu_jobs.sal").stdout
        self.assertIn("@salus.sources = private unnamed_addr constant [1 x ptr]", single)
        self.assertIn("ptr @salus.sources, i32 1, ", single)
        self.assertNotRegex(single, r"@salus_(?:channel|scope|job|timed|task|sleep|clock|atomic)_\w*_at\(|"
                                    r"@salus_tasks_main(?:_sources|_located|_path|_pinned)?\(")

    def test_witnessed_schedules_of_imported_tasks_replay_natively_without_their_sources(self):
        root = self.modules({"lib/race.sal": (
            "module lib.race;\nasync fn write(cell: AtomicI32) { cell.store(1); }\n"
            "async fn read(cell: AtomicI32, out: Channel<i32>) { out.send(cell.load()).await; }\n"
            "export async fn observe() -> i32 {\n    let cell = AtomicI32::new(0);\n"
            "    let out = channel::bounded(1);\n"
            "    task::scope(async |s| { s.spawn(write(cell)); s.spawn(read(cell, out)); }).await;\n"
            "    let v = out.recv().await;\n    100 / v\n}\n")})
        library = root / "lib/race.sal"
        self.write("module experiment;\nimport lib.race;\nasync fn main() {\n    io::println(race::observe().await);\n}\n")
        failure = f"{library}:9:9: [E_RUNTIME] i32 division by zero\n"
        reports = []
        for engine in ("ast", "mir"):
            explored = invoke("run", "--engine", engine, "--explore-schedules", "--fingerprint", self.source)
            self.assertEqual((explored.returncode, explored.stderr), (1, failure), explored)
            reports.append(json.loads(explored.stdout))
        self.assertEqual(reports[0], reports[1])
        report = reports[0]
        self.assertEqual(report["linked"], {"debugger": False, "sources": [str(self.source), str(library)]})
        self.assertEqual(report["outcomes"], [{"result": None, "runs": 2, "schedulePath": "v1"}])
        self.assertEqual({k: report["failure"][k] for k in ("file", "line", "column")},
                         {"file": str(library), "line": 9, "column": 9})
        pinned = ["--expect-replay", report["fingerprint"]]
        for path, expected in ((report["failure"]["schedulePath"], (1, "", failure)), ("v1", (0, "100\n", ""))):
            binary = self.source.parent / f"pinned {len(path)}"
            built = invoke("build", "-o", binary, "--schedule-path", path, *pinned, self.source)
            self.assertEqual(built.returncode, 0, built)
            for engine in ("ast", "mir"):
                run = invoke("run", "--engine", engine, "--schedule-path", path, *pinned, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
        # 의존 모듈만 바뀌어도 지문이 다르므로 고정 빌드를 거부한다.
        original = library.read_text(encoding="utf-8")
        library.write_text(original.replace("100 / v", "1000 / v"), encoding="utf-8")
        changed = self.source.parent / "changed"
        refused = invoke("build", "-o", changed, "--schedule-path", "v1", *pinned, self.source)
        self.assertEqual((refused.returncode, refused.stderr), (2, "salus: replay source has changed\n"))
        self.assertFalse(changed.exists())
        # 실행 파일은 원래 경로를 문자열로 담으므로, 소스를 지우거나 옮겨도 같은 진단을 낸다.
        library.unlink()
        self.source.rename(self.source.with_name("moved.sal"))
        binary = self.source.parent / f"pinned {len(report['failure']['schedulePath'])}"
        run = subprocess.run([binary], capture_output=True, text=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (1, "", failure))

    def test_task_rules_still_apply_inside_and_across_imported_modules(self):
        root = self.modules({
            "lib/clock.sal": "module lib.clock;\nexport fn tick() -> i32 { time::now() }\n"
                             "export fn later() -> i32 { tick() + 1 }\n",
            "rules/contract.sal": "module rules.contract;\nimport lib.clock;\n"
                                  "export fn guarded(n: i32) -> i32 pre(clock::later() >= 0) { n }\n",
            "rules/probe.sal": "module rules.probe;\nexport fn checked() { assert(time::now() == 0); }\n",
            "rules/drop.sal": "module rules.drop;\nstruct Hold { ~Hold() { task::scope(async |s| { }).await; } }\n",
            "rules/sync.sal": "module rules.sync;\nexport fn run() { task::scope(async |s| { }).await; }\n",
            "rules/moves.sal": "module rules.moves;\nstruct Token { v: i32; }\nasync fn take(t: Token) { }\n"
                               "export async fn run() { let t = Token { v: 1 }; "
                               "task::scope(async |s| { s.spawn(take(t)); }).await; }\n",
        })
        for header, body, path, line, column, code, text in (
                ("import rules.contract;", "", "rules/contract.sal", 3, 38, "E_TYPE",
                 "contract predicate calls `later`, which can run tasks"),
                ("import rules.probe;", "", "rules/probe.sal", 2, 30, "E_TYPE", "cannot read the clock"),
                ("import rules.drop;", "", "rules/drop.sal", 2, 52, "E_TYPE", "a destructor cannot use"),
                ("import rules.sync;", "", "rules/sync.sal", 2, 46, "E_TYPE", "declare `async fn run`"),
                ("import rules.moves;", "", "rules/moves.sal", 4, 86, "E_MOVE", "spawned tasks receive copies only"),
                ("import lib.clock;\nasync fn job() { task::scope(async |s| { s.spawn_parallel(clock::later()); }).await; }",
                 "", None, 3, 59, "E_TYPE", "CPU job submission calls `later`")):
            with self.subTest(header=header):
                self.entry(header, body)
                result = invoke("check", self.source)
                where = root / path if path else self.source
                self.assertEqual(result.returncode, 1, result)
                self.assertTrue(result.stderr.startswith(f"{where}:{line}:{column}: [{code}] "), result.stderr)
                self.assertIn(text, result.stderr)

    def test_modules_keep_identical_names_apart_and_never_use_a_library_main(self):
        self.modules({
            "lib/shape.sal": "module lib.shape;\nstruct Pair { a: i32; b: i32; }\nenum Kind { One, Two }\n"
                             "fn make() -> Pair { Pair { a: 1, b: 2 } }\n"
                             "export fn total() -> i32 { let p = make(); match Kind::Two { Kind::One => p.a, Kind::Two => p.a + p.b } }\n"
                             "export fn println(x: i32) -> i32 { x }\n"
                             "export fn main() { io::println(\"library main\"); }\n"
                             "#[test]\nfn library_case() { assert(total() == 3); }\n",
            "lib/other.sal": "module lib.other;\nexport fn total() -> i32 { 100 }\nfn make() -> i32 { 0 }\n",
        })
        self.write("module experiment;\nimport lib.shape;\nimport lib.other;\nstruct Pair { left: i32; }\n"
                   "enum Kind { Two, One }\nfn total() -> i32 { 1000 }\nfn make() -> i32 { 4 }\n"
                   "fn main() {\n    let p = Pair { left: make() };\n"
                   "    io::println(shape::total() + other::total() + total() + p.left + shape::println(1));\n"
                   "    match Kind::Two { Kind::Two => io::println(\"entry Two\"), Kind::One => io::println(\"entry One\") }\n}\n")
        expected = "1108\nentry Two\n"
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))
        self.assertEqual(self.native(self.source).stdout, expected)
        self.assertEqual(self.suite("--list")["cases"], [])  # 가져온 모듈의 테스트는 시작 소스의 테스트가 아니다.
        self.write("module experiment;\nimport lib.shape;\nfn main() { shape::main(); }\n")
        self.assertEqual(invoke("run", self.source).stdout, "library main\n")
        # 라이브러리의 main과 #[test]는 시작 소스의 main을 대신하지 않는다.
        self.write("module experiment;\nimport lib.shape;\nfn helper() -> i32 { shape::total() }\n")
        missing = invoke("run", self.source)
        self.assertEqual((missing.returncode, missing.stdout), (1, ""))
        self.assertEqual(missing.stderr, f"{self.source}:1:1: [E_NAME] the program has no entry point; add `fn main() {{ ... }}`\n")
        self.assertEqual(invoke("check", self.source).returncode, 1)
        self.assertEqual(invoke("check", "--library", self.source).returncode, 0)

    def test_import_aliases_distinguish_equal_suffixes_and_preserve_nominal_identity(self):
        def rate(module, n):
            return (f"module {module};\nexport struct Dose {{ export value: i32; secret: i32; }}\n"
                    f"export fn get() -> Dose {{ Dose {{ value: {n}, secret: 0 }} }}\n"
                    "fn hidden() {}\nexport enum Mode { Off, On(i32) }\n")

        self.modules({
            "east/rate.sal": rate("east.rate", 2),
            "west/rate.sal": rate("west.rate", 33),
            "helper.sal": ("module helper;\nimport east.rate as upstream;\n"
                           "export fn forward() -> upstream::Dose { upstream::get() }\n"),
        })
        header = "import east.rate as clinic;\nimport west.rate as lab;\nimport east.rate as again;\nimport helper;"
        def entry(body):
            self.entry(header, body)

        entry("let a: again::Dose = helper::forward(); let b: lab::Dose = lab::get();\n"
              "    let mode: clinic::Mode = again::Mode::On(a.value);\n"
              "    let value = match mode { clinic::Mode::Off => 0, again::Mode::On(n) => n };\n"
              "    io::println(value); io::println(clinic::get().value); io::println(b.value);")
        good = self.source.read_bytes()
        formatted = self.fmt(good.replace(b"east.rate as clinic", b"east . rate /* bind */as   clinic"))
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"import east.rate /* bind */ as clinic;\n", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.source.write_bytes(formatted.stdout)
        self.assertEqual(invoke("check", self.source).returncode, 0)
        expected = (0, "OUTPUT-CANARY\n2\n2\n33\n", "")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)

        alias_hint = "this file uses `again`, `clinic`, `lab` for imports with that last name component"
        for body, code, clue in (
            ("rate::get();", "E_NAME", alias_hint),
            ("let x: rate::Dose = clinic::get();", "E_NAME", alias_hint),
            ("let x = rate::Mode::On(3);", "E_NAME", alias_hint),
            ("upstream::get();", "E_NAME", "`upstream`"),
            ("clinic::hidden();", "E_MODULE_PRIVATE", "`east.rate`"),
            ("let x = lab::get().secret;", "E_MODULE_PRIVATE", "`lab::Dose`"),
            ("let x: clinic::Dose = lab::get();", "E_TYPE", "east.rate::Dose but receives west.rate::Dose"),
        ):
            with self.subTest(body=body):
                entry(body)
                run = invoke("run", self.source)
                self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                self.assertIn(f"[{code}]", run.stderr)
                self.assertIn(clue, run.stderr)

        if os.name == "posix":
            self.source.write_bytes(good)
            with self.live_debugger() as (child, prompt):
                self.source.write_bytes(good.replace(b"clinic", b"renamed"))
                self.assertIn("the linked source files, their module names, imports or load order changed", prompt("reload"))
                out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out.decode()), expected[:2], err)

    def test_named_reexports_preserve_identity_and_original_execution_across_engines(self):
        root = self.modules({
            "lib/model.sal": """module lib.model;
export struct Dose { export n: i32; secret: i32; }
export struct Plain { export n: i32; }
export enum Mode { Data(Dose), Idle }
export fn make() -> Dose { Dose { n: 7, secret: 99 } }
export fn crash() { assert(false); }
fn hidden() {}
struct Secret { n: i32; }
export fn exposes_secret() -> Secret { Secret { n: 1 } }
""",
            "api/core.sal": ("module api.core;\n"
                             "export import lib.model.{make as obtain, Dose as Reading, Mode, Plain, crash, exposes_secret};\n"),
            "api/report.sal": ("module api.report;\n"
                               "export import api.core.{obtain as get, Reading as Dose, Mode as Status, Plain, crash, exposes_secret};\n"),
        })
        manifest = root / "example.salproj"
        manifest.write_text(f'entry "{self.source.name}";\n', encoding="utf-8")
        original = """module experiment;
import api.report as front;
fn transport(d: front::Dose) -> front::Status { front::Status::Data(d) }
fn main() {
    io::println(front::Plain { n: 3 }.n);
    match transport(front::get()) {
        front::Status::Data(x) => io::println(x.n),
        front::Status::Idle => io::println(0),
    }
}
"""
        self.write(original)
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for document, token, target in (
            (self.source, "get()", "api/report.sal"),
            (root / "api/report.sal", "obtain", "api/core.sal"),
            (root / "api/core.sal", "make", "lib/model.sal"),
        ):
            with self.subTest(document=document):
                inspected = invoke("inspect", "--project", manifest, document)
                self.assertEqual(inspected.returncode, 0, inspected.stderr)
                data = json.loads(inspected.stdout)
                row, column = next((i, line.index(token)) for i, line in enumerate(document.read_text().splitlines())
                                   if token in line)
                target_def = next(o["definition"] for o in data["occurrences"]
                                  if o["range"]["start"] == {"line": row, "character": column} and "definition" in o)
                self.assertEqual(data["definitionSources"][str(target_def["source"])]["path"], target)
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "3\n7\n", ""))
        self.write(original.replace("fn transport", "import lib.model as origin;\n"
                                    "fn same(value: origin::Dose) -> front::Dose { value }\nfn transport")
                   .replace("transport(front::get())", "transport(same(front::get()))"))
        self.assertEqual(invoke("run", self.source).stdout, "3\n7\n")
        for body, code, hint in (
            ("front::hidden();", "E_NAME", "api.report"),
            ("get();", "E_NAME", "front::get"),
            ("model::make();", "E_NAME", "not a built-in namespace"),
            ("let n = front::get().secret;", "E_MODULE_PRIVATE", "field `secret` of `front::Dose`"),
            ("let n = front::exposes_secret();", "E_MODULE_PRIVATE", "`lib.model::Secret`"),
        ):
            self.entry("import api.report as front;", body)
            run = invoke("run", self.source)
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            self.assertIn(f"[{code}]", run.stderr)
            self.assertIn(hint, run.stderr)

        self.write("module experiment;\nimport api.report as front;\nfn main() { front::crash(); }\n")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            self.assertRegex(run.stderr, r"lib/model\.sal:6:\d+: \[E_RUNTIME\]")

        self.write(original)
        report = root / "api/report.sal"
        unformatted = report.read_bytes().replace(b".{", b" .  {  ").replace(b" as ", b"  as  ")
        formatted = self.fmt(unformatted)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"export import api.core.{ obtain as get, Reading as Dose,", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        report.write_bytes(formatted.stdout)
        self.assertEqual(invoke("run", manifest).stdout, "3\n7\n")
        self.assertEqual(invoke("check", "--library", "--project", manifest, report).returncode, 0)
        if os.name == "posix":
            with self.live_debugger(program=manifest) as (child, prompt):
                origin = root / "lib/model.sal"
                origin.write_bytes(origin.read_bytes().replace(b"n: 7", b"n: 8"))
                self.assertIn("(revision 2)", prompt("reload"))
                report.write_bytes(formatted.stdout.replace(b"as get", b"as changed"))
                self.assertIn("linked source files, their module names, imports or load order changed", prompt("reload"))
                out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"3\n8\n"), err)

    def test_named_reexport_diagnostics_use_exposed_and_requested_names(self):
        self.modules({
            "origin.sal": ("module origin;\nexport fn show() {}\nfn hidden() {}\n"
                           "export struct Ambiguous { value: i32; }\nexport fn Ambiguous() {}\n"),
            "bridge.sal": "module bridge;\nimport origin;\nexport fn local() {}\n",
            "cycle.sal": "module cycle;\nexport import experiment.{x};\n",
        })
        for declaration, code, hint in (
            ("export import origin.{hidden};", "E_MODULE_PRIVATE", "private to module `origin`"),
            ("export import origin.{missing};", "E_NAME", "no member `missing` to re-export"),
            ("export import bridge.{show};", "E_NAME", "no member `show` to re-export"),
            ("export import origin.{Ambiguous};", "E_NAME", "both a function and a type"),
            ("export import origin.{show as x, show as x};", "E_NAME", "re-export `x` conflicts"),
            ("export import origin.{show as main};", "E_NAME", "re-export `main` conflicts"),
            ("export import cycle.{x};", "E_MODULE_CYCLE", "`experiment` -> `cycle` -> `experiment`"),
            ("export import std.io.{println};", "E_MODULE_UNSUPPORTED", "only supported for local modules"),
            ("export import origin;", "E_SYNTAX", "named re-exports"),
            ("export import origin.{};", "E_SYNTAX", "a name to re-export"),
            ("export import origin.*;", "E_SYNTAX", "import name"),
        ):
            with self.subTest(declaration=declaration):
                self.entry(declaration)
                run = invoke("run", self.source)
                self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                self.assertIn(f"[{code}]", run.stderr)
                self.assertIn(hint, run.stderr)
                if "origin.{hidden}" in declaration or "as main" in declaration:
                    token = "hidden" if "origin.{hidden}" in declaration else "main"
                    self.assertTrue(run.stderr.startswith(f"{self.source}:2:{declaration.index(token) + 1}: "),
                                    run.stderr)

    def test_private_selected_imports_link_real_unit_types_functions_and_public_aliases(self):
        root = self.modules({
            "lib/units.sal": """module lib.units;
export struct Dose { export mass: f64[mg]; }
export fn mass() -> f64[mg] { 5.0[mg] }
export fn weight() -> f64[kg] { 70.0[kg] }
fn internal() -> f64[kg] { 0.0[kg] }
""",
            "lib/facade.sal": """module lib.facade;
export import lib.units.{mass as dose_mass};
import lib.units.{weight as internal_weight};
export fn check_weight() -> bool { internal_weight() == 70.0[kg] }
""",
        })
        project = root / "projects" / "witness.salproj"
        project.parent.mkdir()
        project.write_text(f'entry "../{self.source.name}";\n', encoding="utf-8")
        body = """module experiment;
import lib.units.{Dose as Sample, weight as kg,};
import lib.facade.*;
fn measure(n: Sample) -> f64[mg] { n.mass }
fn main() {
    let sample = Sample { mass: dose_mass() };
    assert(check_weight());
    assert(kg() == 70.0[kg]);
    let result: f64[mg] = measure(sample);
    io::println(result);
}
"""
        self.write(body)
        checked = invoke("check", project)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        for run in (invoke("run", "--engine", "ast", project), invoke("run", "--engine", "mir", project),
                    self.native(project)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "5 mg\n", ""))
        inspected = invoke("inspect", "--project", project, self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        data = json.loads(inspected.stdout)
        for token, origin in (("Sample) ->", "lib/units.sal"), ("kg() ==", "lib/units.sal"),
                              ("dose_mass()", "lib/units.sal"), ("check_weight()", "lib/facade.sal")):
            row, column = next((i, line.index(token)) for i, line in enumerate(body.splitlines()) if token in line)
            definition = next(o["definition"] for o in data["occurrences"]
                              if o["range"]["start"] == {"line": row, "character": column} and "definition" in o)
            self.assertEqual(data["definitionSources"][str(definition["source"])]["path"], origin)
        formatted = self.fmt(body.replace(".{", " . { ").replace(".*", " . *").encode())
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"import lib.facade.*;", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        prompt = self.repl("kg()\ndose_mass()\n:quit\n", "--engine", "native", project)
        self.assertEqual((prompt.returncode, prompt.stdout, prompt.stderr), (0, "70 kg\n5 mg\n", ""))
        wrong = body.replace("let result: f64[mg] = measure(sample);",
                             "let result: f64[mL/h] = measure(sample) / kg();")
        self.write(wrong)
        run = invoke("check", project)
        self.assertEqual((run.returncode, run.stdout), (1, ""))
        rejection = wrong.splitlines()[8]
        operator = rejection.index(" / ") + 2
        self.assertIn(f"{self.source}:9:{operator}: [E_UNIT]", run.stderr)
        self.assertIn("the units measure different quantities", run.stderr)

    def test_module_constants_run_linked_typed_values_on_all_engines(self):
        self.modules({
            "lib/limits.sal": """module lib.limits;
export const RATE: f64[mL/h] = 999.9[mL/h];
export const TOTAL: u32 = WIDTH * 4;
const WIDTH: u32 = 12;
export const LABEL: str = "private-value";
export const READY: bool = !false && true;
export const OFFSET: i32 = -8 / 2;
export const WIDE: i64 = -9223372036854775808;
""",
            "lib/api.sal": "module lib.api; export import lib.limits.{TOTAL as Cap};",
        })
        body = """module experiment;
import lib.limits as limits;
import lib.limits.{LABEL, READY};
import lib.api.Cap as selected;
import lib.api.*;
const SUM: f64[mL/h] = limits::RATE + 0.1[mL/h];
const WIDE: i64 = limits::WIDE;
enum Status { Idle }
fn main() {
    io::println(limits::RATE);
    io::println(SUM);
    io::println(selected == Cap);
    io::println(text::byte_len(LABEL));
    io::println(READY);
    io::println(limits::OFFSET);
    io::println(WIDE);
    const Cap: u32 = 2 + 3;
    io::println(Cap);
    let state = Status::Idle;
}
"""
        self.write(body)
        self.assert_engines((0, "999.9 mL/h\n1000 mL/h\ntrue\n13\ntrue\n-4\n-9223372036854775808\n5\n", ""))
        formatted = self.fmt(body.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        inspected = invoke("inspect", self.source)
        self.assertEqual((inspected.returncode, inspected.stderr), (0, ""))
        index = json.loads(inspected.stdout)
        self.assertTrue(any(s["name"] == "SUM" and s["kind"] == 14 for s in index["symbols"]))
        rates = [item for item in index["occurrences"] if item.get("detail") == "const lib.limits::RATE: f64[mL/h]"]
        self.assertEqual(len(rates), 2)
        self.assertTrue(all(index["definitionSources"][str(item["definition"]["source"])]["path"] == "lib/limits.sal"
                            for item in rates), rates)
        self.assertNotIn("private-value", inspected.stdout)

    def test_constexpr_scalar_calls_use_checked_arguments_in_constants_and_at_runtime(self):
        root = self.modules({
            "math/seed.sal": """module math.seed;
const STEP: i32 = 7;
constexpr fn increase(n: i32) -> i32 { n + STEP }
export constexpr fn choose(n: i32, use_second: bool) -> i32 {
    if use_second {
        let result: i32 = increase(n);
        return result * 2;
    }
    n
}
""",
            "math/api.sal": "module math.api; export import math.seed.{choose as pick};",
        })
        source = """module experiment;
import math.seed as seed;
import math.api.pick as select;
const STEP: i32 = 100;
const VALUE: i32 = select(use_second: true, n: seed::choose(8, false)) + 1;
const OK: bool = is_same("constant", label());
const FLOAT: f64[mg] = amount(4.5[mg]);
const COUNT: u32 = width(12) * 2;
const WIDE: i64 = widen(-9223372036854775808);
const TIME: i32[ms] = elapsed(2[s]);
constexpr fn is_same(a: str, b: str) -> bool { a == b }
constexpr fn label() -> str { "constant" }
constexpr fn amount(x: f64[mg]) -> f64[mg] { x + 0.5[mg] }
constexpr fn width(n: u32) -> u32 { n }
constexpr fn widen(n: i64) -> i64 { n }
constexpr fn elapsed(t: i32[s]) -> i32[ms] { t as i32[ms] }
fn main() {
    constexpr fn width(n: u32) -> u32 { if false { return 2; } n }
    const LOCAL: u32 = width(3);
    const TICK: i32[ms] = elapsed(1[s]);
    io::println(VALUE);
    io::println(seed::choose(8, true));
    io::println(OK);
    io::println(FLOAT);
    io::println(COUNT);
    io::println(LOCAL);
    io::println(WIDE);
    io::println(TIME);
    io::println(TICK);
}
"""
        self.write(source)
        self.assert_engines((0, "31\n30\ntrue\n5 mg\n24\n3\n-9223372036854775808\n2000 ms\n1000 ms\n", ""))
        formatted = self.fmt(source.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"constexpr fn amount", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines((0, "31\n30\ntrue\n5 mg\n24\n3\n-9223372036854775808\n2000 ms\n1000 ms\n", ""))
        inspected = invoke("inspect", self.source)
        self.assertEqual((inspected.returncode, inspected.stderr), (0, ""))
        index = json.loads(inspected.stdout)
        symbols = index["symbols"]
        lines = formatted.stdout.decode().splitlines()
        for initializer, name, detail in (
            ("COUNT:", "width(12)", "constexpr fn width(n: u32) -> u32"),
            ("LOCAL:", "width(3)", "constexpr fn width(n: u32) -> u32"),
            ("TICK:", "elapsed", "constexpr fn elapsed(t: i32[s]) -> i32[ms]"),
        ):
            with self.subTest(initializer=initializer):
                line, text = next((i, line) for i, line in enumerate(lines) if initializer in line)
                at = {"line": line, "character": text.index(name)}
                call = next(x for x in index["occurrences"] if x["range"]["start"] == at and "symbol" in x)
                symbol = symbols[call["symbol"]]
                self.assertEqual(symbol["detail"], detail)
                if initializer == "LOCAL:":
                    self.assertGreater(symbol["selectionRange"]["start"]["line"], lines.index("fn main() {"))

        self.write("""module experiment;
import math.seed as seed;
const BAD: i32 = seed::choose(2147483647, true);
fn main() { io::println(BAD); }
""")
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout), (1, ""))
        self.assertIn(f"{root / 'math/seed.sal'}:3:42: [E_TYPE] i32 overflow", checked.stderr)

    def test_dotted_single_import_links_types_functions_enum_variants_and_modules(self):
        self.modules({
            "lib/api.sal": "module lib.api; export struct Ticket; export enum State { Ready(i32) } "
                           "export fn value() -> i32 { 7 } fn child() {}\n",
            "lib/api/child.sal": "module lib.api.child; export fn number() -> i32 { 11 }\n",
            "lib/facade.sal": "module lib.facade; export import lib.api.{value as outbound};\n",
        })
        source = '''module experiment;
import lib.api.Ticket as LocalTicket;
import lib.api.State;
import lib.api.value;
import lib.facade.outbound as second;
import lib.api.child as namespace_child;
import lib.api as api;
fn recover(t: LocalTicket) -> api::Ticket { t }
fn main() {
    let _ = recover(LocalTicket {});
    match State::Ready(value()) { State::Ready(n) => io::println(n) }
    io::println(second());
    io::println(namespace_child::number());
}
'''
        self.write(source)
        self.assert_engines((0, "7\n7\n11\n", ""))
        indexed = invoke("inspect", self.source)
        self.assertEqual(indexed.returncode, 0, indexed.stderr)
        report = json.loads(indexed.stdout)
        for row, token in ((1, "Ticket"), (1, "LocalTicket"), (2, "State"), (3, "value"), (4, "second")):
            line = source.splitlines()[row]
            where = {"line": row, "character": line.index(token)}
            self.assertTrue(any(o["range"]["start"] == where and "definition" in o for o in report["occurrences"]), where)
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_nominal_module_boundaries_reject_private_types_fields_and_mismatches_before_output(self):
        root = self.modules(self.NOMINAL_MODULES)
        here = self.source
        imports = "import clinic.model;\nimport ward.left;\nimport lab.specimen;"
        cases = [
            # 같은 이름과 레이아웃이라도 정의 모듈이 다르면 다른 타입이다. 배열 원소도 같다.
            (imports, "let x: model::Sample = specimen::make(1);", here, 7, 28, "E_TYPE",
             "expects clinic.model::Sample but receives lab.specimen::Sample; these are distinct types declared in "
             "module `clinic.model` (line 2) and module `lab.specimen` (line 2)"),
            (imports, "let x: [model::Sample; 1] = [specimen::make(1)];", here, 7, 34, "E_TYPE",
             "element expects clinic.model::Sample"),
            (imports + "\nstruct Sample { id: i32; dose: i32; }", "let x: Sample = left::admit(1);", here, 8, 21,
             "E_TYPE", "declared in module `experiment` (line 5) and module `clinic.model` (line 2)"),
            # 비공개 필드는 추론한 값이든 적은 값이든 읽을 수 없고, 다른 모듈의 리터럴로도 채울 수 없다.
            (imports, "let s = model::seal(1); io::println(s.code);", here, 7, 43, "E_MODULE_PRIVATE",
             "field `code` of `model::Sealed` is private"),
            (imports, "io::println(model::seal(1).code);", here, 7, 32, "E_MODULE_PRIVATE", "field `code`"),
            (imports, "let s = model::Sealed { id: 1, code: 2 };", here, 7, 13, "E_MODULE_PRIVATE",
             "has the private field `code`"),
            # 비공개 타입은 필드 읽기, 함수 결과와 매개변수(배열 안까지), 변형의 생성·분해에서 드러나지 않는다.
            (imports, "let v = model::vault(); let k = v.key;", here, 7, 39, "E_MODULE_PRIVATE",
             "field `key` of `model::Vault` exposes `clinic.model::Key`"),
            (imports, "let k = model::keys();", here, 7, 13, "E_MODULE_PRIVATE",
             "the result of `model::keys` exposes `[[clinic.model::Key; 1]; 1]`"),
            (imports, "let n = model::open(model::vault().key);", here, 7, 13, "E_MODULE_PRIVATE",
             "parameter `k` of `model::open`"),
            (imports, "let n = match model::slot(1) { model::Slot::Named { key, .. } => 1, _ => 0 };", here, 7, 57,
             "E_MODULE_PRIVATE", "pattern binding `key`"),
            (imports, "let s = model::Slot::Full(model::vault().key);", here, 7, 13, "E_MODULE_PRIVATE",
             "payload 1 of `model::Slot::Full`"),
            (imports, "let k: model::Key = model::keys()[0][0];", here, 7, 12, "E_MODULE_PRIVATE",
             "`Key` is private to module `clinic.model`; declare it `export struct Key`"),
            # 모듈 파일 안의 표기도 그 파일의 위치로 보고한다. 쓰지 않는 함수의 서명이어도 비공개 타입은 적을 수 없다.
            ("import ward.bad;", "", root / "ward/bad.sal", 3, 16, "E_MODULE_PRIVATE", "`Key` is private"),
            # 소진성과 이동 검사는 같은 모듈 안의 열거형·구조체와 같다.
            (imports, "match left::batch().last { model::Event::Idle => io::println(0), "
                      "model::Event::Count(n) => io::println(n) }", here, 7, 5, "E_MATCH",
             "non-exhaustive match: missing model::Event::Reading"),
            (imports, "let model::Event::Count(n) = left::batch().last;", here, 7, 9, "E_MATCH",
             "refutable let pattern: missing model::Event::Idle"),
            (imports, "let s = left::admit(1); let t = s; io::println(s.id);", here, 7, 52, "E_MOVE", None),
            (imports, "let e = model::Event::Count;", here, 7, 13, "E_TYPE", "constructor form does not match"),
            (imports, "let e = model::Event::Missing;", here, 7, 13, "E_NAME", "unknown enum variant"),
            (imports, "let e = model::Sample::Idle;", here, 7, 13, "E_TYPE", "is a struct"),
            (imports, "let x: model::Nope = 1;", here, 7, 12, "E_NAME", "module `clinic.model` has no struct or enum `Nope`"),
            # 한정자 없는 이름은 이 파일의 선언만 가리킨다. 직접 가져온 모듈이 공개하면 한정한 표기를 알린다.
            (imports, "let e: Event = model::Event::Idle;", here, 7, 12, "E_NAME", "exports it as `model::Event`"),
            (imports, "let e = Event::Count(1);", here, 7, 13, "E_NAME", "exports it as `model::Event`"),
            # 다른 모듈을 거쳐 받은 값이라도 그 타입의 이름을 쓰려면 직접 import가 필요하다. 보이지 않는 모듈은 알리지 않는다.
            ("import ward.left;", "let s: model::Sample = left::admit(1);", here, 5, 12, "E_NAME",
             "`model` is not the qualifier of a module imported by this file"),
            # 패턴의 한정자도 같다. 식과 같은 이름 진단이며 기대 타입의 정의 모듈을 드러내지 않는다.
            ("import ward.left;", "match left::batch().last { model::Event::Idle => io::println(0), _ => io::println(1) }",
             here, 5, 32, "E_NAME", "unknown enum variant `model::Event::Idle`; `model` is not the qualifier of a "
             "module imported by this file; a variant of another module's enum needs a direct import whose last "
             "name component is `model`"),
            ("import ward.left;", "if let model::Event::Count(n) = left::batch().last { io::println(n); }",
             here, 5, 12, "E_NAME", "needs a direct import whose last name component is `model`"),
            ("import ward.left;", "let model::Event::Reading { id, .. } = left::batch().last else { return; };",
             here, 5, 9, "E_NAME", "needs a direct import whose last name component is `model`"),
            # 해석된 다른 모듈의 같은 이름 열거형은 타입 불일치이며 두 정의를 알린다.
            (imports, "match left::batch().last { specimen::Event::Idle => io::println(0), _ => io::println(1) }",
             here, 7, 32, "E_TYPE", "expected a variant of `model::Event`, got `specimen::Event::Idle`; these are "
             "distinct types declared in module `clinic.model` (line 3) and module `lab.specimen` (line 4)"),
            (imports, "if let specimen::Event::Count(n) = left::batch().last { io::println(n); }",
             here, 7, 12, "E_TYPE", "expected a variant of `model::Event`, got `specimen::Event::Count`"),
            # 문법은 한정자 하나만 받는다.
            (imports, "let x: model::Sample::Inner = 1;", here, 7, 25, "E_SYNTAX", "module::Type"),
            (imports, "match 1 { model::Event::Idle::More => 1, _ => 0 };", here, 7, 33, "E_SYNTAX",
             "module::Type::Variant"),
        ]
        for header, body, path, line, column, code, text in cases:
            with self.subTest(body=body or header):
                self.entry(header, body)
                prefix = f"{path}:{line}:{column}: [{code}] "
                for args in (("check",), ("run",), ("run", "--engine", "mir"), ("emit-llvm",)):
                    result = invoke(*args, self.source)
                    self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                    self.assertTrue(result.stderr.startswith(prefix) and result.stderr.count("\n") == 1, result.stderr)
                    if text: self.assertIn(text, result.stderr)
                # 이름을 찾지 못한 진단은 이 파일에서 보이지 않는 모듈의 이름을 드러내지 않는다.
                if header == "import ward.left;" and code == "E_NAME": self.assertNotIn("clinic", result.stderr)

    def test_module_qualifiers_spelled_like_builtin_type_words_name_imported_types(self):
        # 모듈 이름의 마지막 성분은 스칼라·단위·문자열·제네릭·미지원 기본 타입 철자여도 되며, 타입 자리의
        # `한정자::이름`은 그 철자의 내장 타입보다 먼저 모듈 경로로 읽는다.
        words = ("i32", "f64", "bool", "str", "String", "Range", "Channel", "PatientId", "u32")
        for word in words:
            self.modules({f"lib/{word}.sal": (
                f"module lib.{word};\nexport struct Data {{ export x: i32; }}\nexport enum E {{ A, B(i32) }}\n"
                "export fn get() -> Data { Data { x: 1 } }\n")})
        for word in words:
            with self.subTest(word=word):
                q = word
                self.write(
                    f"module experiment;\nimport lib.{q};\n"
                    f"fn f(x: [{q}::Data; 1]) -> {q}::Data {{ {q}::get() }}\n"
                    f"fn g(e: {q}::E) -> i32 {{ match e {{ {q}::E::A => 0, {q}::E::B(n) => n }} }}\n"
                    "fn main() {\n"
                    f"    let d: {q}::Data = f([{q}::get()]);\n    let c = {q}::Data {{ x: 2 }};\n"
                    f"    let a: [[{q}::Data; 1]; 1] = [[c]];\n    io::println(d.x + a[0][0].x + g({q}::E::B(4)));\n}}\n")
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "7\n", ""))
                if word == "i32":
                    native = self.native(self.source)
                    self.assertEqual((native.returncode, native.stdout), (0, "7\n"))
                    formatted = self.fmt(self.source.read_bytes())
                    self.assertEqual(formatted.returncode, 0)
                    self.assertIn(b"fn f(x: [i32::Data; 1]) -> i32::Data", formatted.stdout)
        # 한 파일의 내장 표기와 미지원·예약 타입, 내장 이름공간 진단은 그대로다.
        self.write("module experiment;\nfn c(ch: Channel<i32>) -> i32 { 0 }\nfn main() {\n"
                   "    let p: task::Priority = task::Priority::High;\n    let r: Range<i32> = 0..3;\n"
                   "    let m: f64[mg] = 1.0[mg];\n    let b: bool = true;\n}\n")
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for body, column, text in [
            ("let x: u128 = 1;", 12, "unsupported type 'u128'"),
            ("let x: self::Data = 1;", 12, "unsupported type 'self'"),
            ("let x: Phi::Data = 1;", 15, "expected '<' after Phi"),
            ("let x: i32::Data::More = 1;", 21, "a type path is written Type or module::Type"),
            ("let x: i32::Data[mg] = 1;", 21, "unit annotations in this prototype require f64[unit]"),
        ]:
            with self.subTest(body=body):
                self.write("module experiment;\nfn main() {\n    " + body + "\n}\n")
                bad = invoke("check", self.source)
                self.assertEqual(bad.returncode, 1)
                self.assertIn(f"{self.source}:3:{column}: [E_SYNTAX] {text}", bad.stderr)
        # 가져오지 않은 한정자는 이름 진단이며 내장 타입으로 읽지 않는다.
        self.write("module experiment;\nfn main() {\n    let x: u32::Data = 1;\n}\n")
        self.assertIn(":3:12: [E_NAME] unknown type `u32::Data`; `u32` is not the qualifier",
                      invoke("check", self.source).stderr)
        self.write("module experiment;\nfn main() {\n    let x: i32::Data<i32> = 1;\n}\n")
        self.assertIn(":3:12: [E_NAME] unknown type `i32::Data`; `i32` is not the qualifier",
                      invoke("check", self.source).stderr)
        # 한 파일의 `Type::Variant` 패턴 불일치는 타입 진단 그대로이고, 가져오지 않은 한정자는 식과 같은 이름 진단이다.
        for pattern, code, text in [
            ("Other::A", "E_TYPE", "expected a variant of `Mode`, got `Other::A`"),
            ("Nope::A", "E_TYPE", "expected a variant of `Mode`, got `Nope::A`"),
            ("u32::Mode::On", "E_NAME", "unknown enum variant `u32::Mode::On`; `u32` is not the qualifier"),
        ]:
            with self.subTest(pattern=pattern):
                self.write("module experiment;\nenum Mode { On, Off }\nenum Other { A }\nfn main() {\n"
                           f"    match Mode::On {{ {pattern} => io::println(0), _ => io::println(1) }}\n}}\n")
                bad = invoke("check", self.source)
                self.assertEqual((bad.returncode, bad.stdout), (1, ""))
                self.assertTrue(bad.stderr.startswith(f"{self.source}:5:22: [{code}] {text}"), bad.stderr)

    def test_impact_links_standard_coordinate_imports_of_historical_blobs_only(self):
        self.git("init", "-q")
        original = """module geometry_history;
import med.geometry.{Lps as Standard};
import ward.unused;
fn point() -> Point3<Standard> { Point3::<Standard>::new(1[mm], 2[mm], 3[mm]) }
"""
        self.write(original)
        base = self.revision()
        self.write(original.replace("1[mm]", "2[mm]"))
        head = self.revision()
        self.write("broken working file")
        report = self.impact(base + ".." + head, target=self.source)
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in report["changes"]], [("modified", "point")])
        self.assertEqual(report["errors"], [])

        self.modules({"ward/axes.sal": "module ward.axes; export fn coordinate() -> i32 { 3 }\n"})
        self.write("module geometry_history; import med.geometry.{Lps}; import ward.axes; "
                   "fn point() -> i32 { axes::coordinate() }")
        local = self.revision()
        report = self.impact(head + ".." + local, status=1, target=self.source)
        self.assertEqual([(e["revision"], e["code"]) for e in report["errors"]], [(local, "E_MODULE_UNSUPPORTED")])

    def test_inspect_uses_checked_scopes_and_utf16_source_ranges(self):
        source = ("\ufeffmodule nav; /* 한😀 */ struct Dose { mg: f64[mg]; }\r\n"
                  "fn value(d: Dose) -> f64[mg] post(result: result >= 0[mg]) {\r\n"
                  " let mg = d.mg;\r\n let box = { let mg = mg + 1[mg]; Dose { mg } };\r\n"
                  ' let hidden = "PRIVATE-SENTINEL";\r\n box.mg\r\n}\r\n')
        doc = self.inspect(source)
        symbols = doc["symbols"]
        def at(line, col):
            return [symbols[o["symbol"]]["selectionRange"]["start"] for o in doc["occurrences"]
                    if "symbol" in o and o["range"]["start"] == {"line": line, "character": col}]
        def pos(line, column):
            return {"line": line, "character": column}
        prefix = source.split("Dose", 1)[0]
        self.assertEqual(symbols[0]["selectionRange"]["start"], pos(0, len(prefix.encode("utf-16-le")) // 2))
        self.assertEqual(symbols[0]["range"]["start"]["character"], len(prefix.encode("utf-16-le")) // 2 - 7)
        root_field = symbols[1]["selectionRange"]["start"]
        lines = source.splitlines()
        self.assertEqual(at(3, lines[3].index("mg +")), [pos(2, 5)])
        self.assertEqual(at(3, lines[3].index("mg }")), [pos(3, lines[3].index("mg =")), root_field])
        self.assertEqual(at(5, lines[5].index("mg")), [root_field])
        self.assertEqual(at(1, lines[1].index("result >=")), [pos(1, lines[1].index("result:"))])
        self.assertEqual([s["detail"] for s in symbols if s["name"] == "box"], ["let box: Dose"])
        self.source.write_bytes(source.encode("utf8"))
        self.assertEqual(json.loads(invoke("inspect", self.source).stdout), doc)
        self.assertEqual(self.inspect(source.replace("\r\n", "\r")), doc)

    def test_documentation_omissions_preserve_checks_in_real_callers(self):
        source = '''module sample;
fn report() -> i32 { io::println(3); 3 }
fn receive(n: i32 = report()) -> i32 { ... }
fn consume(value: Bytes) { ... }
'''
        cases = (
            ("fn caller() -> i32 { receive(false) }", "E_TYPE", "i32"),
            ("fn caller() { assert(receive() == 3); }", "E_TYPE", "can write output"),
            ("fn caller() { let owned = bytes::new(1); consume(owned); consume(owned); }",
             "E_MOVE", "owned"),
        )
        for caller, code, message in cases:
            with self.subTest(caller=caller):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input=source + caller, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertRegex(result.stderr, rf":5:\d+: \[{code}\]")
                self.assertIn(message, result.stderr)

    def test_documentation_struct_omissions_are_empty_nominal_types(self):
        cases = (
            ("struct Sample { /* brief */ ... }\nfn accept(x: Sample) {}\nfn f() { accept(Sample {}); }", None),
            ("fn f() { struct Sample { ... } let sample: Sample = Sample {}; }", None),
            ("struct Sample { ... }\nfn f(x: Sample) -> i32 { x.field }", "E_DOC_FRAGMENT"),
            ("fn f() { struct Sample { ... } let sample = Sample {}; let field = sample.field; }", "E_DOC_FRAGMENT"),
            ("struct Sample { ... }\nfn f() { let value = Sample { field: 3 }; }", "E_DOC_FRAGMENT"),
            ("struct Sample { ... }\nfn f() { let value = Sample {}; { struct Sample; let field = Sample {}.field; } }", "E_NAME"),
            ("struct Sample { ... }\nfn f() { let value = Sample {}; { struct Sample { ... } let x: Sample = value; } }", "E_TYPE"),
            ("fn f() { struct Sample { ... } let point = Point3::<Sample>::new(1[mm], 2[mm], 3[mm]); }", "E_TYPE"),
            ("struct Sample { /* ... */ }\nfn f(x: Sample) -> i32 { x.field }", "E_NAME"),
            ("struct Sample { actual: i32; ... }", "E_SYNTAX"),
            ("struct Sample { { ... } }", "E_SYNTAX"),
            ("struct Sample { \"...\" }", "E_SYNTAX"),
            ("struct Sample { .. . }", "E_SYNTAX"),
        )
        for program, code in cases:
            with self.subTest(program=program):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input="module sample;\n" + program, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1 if code else 0, ""), result)
                if code:
                    self.assertIn(f"[{code}]", result.stderr)
                else:
                    self.assertEqual(result.stderr, "")

    def test_explicit_generic_method_diagnostics_and_repl_wrapper(self):
        prefix = '''module experiment;
struct Echo {
    fn echo<T>(&self, v: T) -> T { v }
    fn plain(&self) -> i32 { 2 }
    fn output<T>(&self, value: T) -> bool { io::println(0); true }
    fn fixed<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed::<i32>(n - 1) } }
}
'''
        for fragment, code, message in (
            ("let n = echo.echo(9);", "E_TYPE", "requires an explicit type argument"),
            ("let n = echo.plain::<i32>();", "E_TYPE", "does not take a type argument"),
            ("let n = echo.echo::<i32, bool>(9);", "E_TYPE", "expects 1 type argument(s), got 2"),
            ("let n = echo.echo::<i32>(true);", "E_TYPE", "expects i32"),
            ("struct Echo; let other = Echo {}; let n = other.echo::<i32>(9);", "E_NAME", "has no generic method"),
            ("let n = echo.fixed::<String>(1);", "E_TYPE", "must reuse the same type argument"),
            ("let first = echo.fixed::<i32>(1); let n = echo.fixed::<String>(1);", "E_TYPE",
             "must reuse the same type argument"),
            ("assert(echo.output::<i32>(3));", "E_TYPE", "write output"),
            ('let owner = String::from("owned"); let used = echo.echo::<String>(owner); io::println(owner);',
             "E_MOVE", "moved"),
        ):
            with self.subTest(fragment=fragment):
                self.write(prefix + "fn main() { let echo = Echo {}; " + fragment + " }\n")
                rejection = invoke("check", self.source)
                self.assertEqual(rejection.returncode, 1, rejection.stderr)
                self.assertIn(f"[{code}]", rejection.stderr)
                self.assertIn(message, rejection.stderr)
        self.write(prefix + "fn with_default(n: i32 = Echo {}.echo::<i32>(9)) -> i32 { n }\n"
                   "fn exercise() -> i32 { with_default() }\n")
        for options in ((), ("--engine", "native")):
            with self.subTest(options=options):
                result = invoke("repl", *options, self.source,
                                stdin="exercise()\nEcho {}.echo::<i32>(1)\n:type exercise()\n:quit\n")
                self.assertEqual((result.returncode, result.stdout), (0, "9\ni32\n"), result.stderr)
                self.assertEqual(result.stderr, "cell:1:9: [E_TYPE] static check failed\n")
                default = invoke("repl", *options, self.source, stdin="with_default()\n:quit\n")
                self.assertEqual((default.returncode, default.stdout, default.stderr), (0, "9\n", ""))

    def test_named_arguments_keep_source_order_and_call_imported_or_local_functions(self):
        self.source.with_name("codec.sal").write_text('''module codec;
export fn score(first: i32, weight: f64[mg], last: i32) -> i32 pre(weight == 2[mg]) {
    10 * first + last
}
''', encoding="utf-8")
        self.write('''module proof;
import codec as api;
import codec.{score as ranked};
fn trace(value: i32) -> i32 { io::println(value); value }
fn main() {
    io::println(api::score(trace(1), last: trace(3), weight: 2[mg],));
    io::println(ranked(last: trace(4), weight: 2[mg], first: trace(5)));
    let offset: i32 = 6;
    let combine = move |left: i32, right: i32| { offset + 10 * left + right };
    io::println(combine(right: trace(8), left: trace(7)));
}
''')
        self.assert_engines((0, "1\n3\n13\n4\n5\n54\n8\n7\n84\n", ""))
        formatted = self.fmt(b"module proof;fn main(){f(1,last : 3,weight:2[mg],);}")
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"f(1, last: 3, weight: 2[mg],);", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_owned_receiver_rejects_reuse_borrowed_inputs_and_async_boundaries(self):
        declarations = '''module sample;
struct Token {
    value: i32;
    fn take(self, n: i32 = 0) -> i32 { self.value + n }
    async fn finish(self) {}
    fn consume_self(&self) { self.take(); }
}
'''
        error = self.reject(declarations + "fn main() {}\n", "E_TYPE", 6)
        self.assertIn(":6:30: [E_TYPE] receiver of", error)
        declarations = declarations.replace("    fn consume_self(&self) { self.take(); }\n", "")
        for body, code, token, message in (
                ("fn main() { let token = Token { value: 1 }; token.take(); token.take(); }",
                 "E_MOVE", "token.take", "use of moved value"),
                ("fn main() { let token = Token { value: 1 }; token.take(token.value); }",
                 "E_MOVE", "token.value", "use of moved value"),
                ("fn main() { let token = Token { value: 1 }; Token::take(token); }",
                 "E_TYPE", "Token::take", "needs a receiver"),
                ("async fn main() { let token = Token { value: 1 }; token.finish(); }",
                 "E_TYPE", "finish()", "await the call directly"),
                ("async fn main() { let token = Token { value: 1 }; task::scope(async |s| { s.spawn(token.finish()); }).await; }",
                 "E_TYPE", "finish()", "needs a direct call"),
                ("fn main() { let token = Token { value: 1 }; assert(token.take() == 1); }",
                 "E_MOVE", "token.take", "borrowed"),
                ("struct Box { token: Token; ~Box() {} } fn main() { let box = Box { token: Token { value: 1 } }; box.token.take(); }",
                 "E_MOVE", "token.take", "destructor")):
            with self.subTest(body=body):
                error = self.reject(declarations + body + "\n", code, 7)
                self.assertIn(f":7:{body.rindex(token) + 1}: [{code}]", error)
                self.assertIn(message, error)

    def test_async_shared_receiver_rejects_overlaps_and_escaping_futures(self):
        declarations = '''module sample;
struct Meter {
    value: i32;
    async fn read(&self, n: i32 = 0) -> i32 { self.value + n }
    fn sync_read(&self, n: i32) -> i32 { self.value + n }
    fn change(&mut self) -> i32 { self.value += 1; self.value }
}
fn consume(meter: Meter) -> i32 { meter.value }
async fn next() -> i32 { 1 }
'''
        for body, code, token, message in (
                ("async fn main() { let meter = Meter { value: 1 }; meter.read(consume(meter)).await; }",
                 "E_MOVE", "meter)).", "shared structure reference is live"),
                ("async fn main() { var meter = Meter { value: 1 }; meter.read(meter.change()).await; }",
                 "E_BORROW", "meter.change", "shared structure reference is live"),
                ("async fn main() { let meter = Meter { value: 1 }; meter.read({ next().await; consume(meter) }).await; }",
                 "E_MOVE", "meter) }", "shared structure reference is live"),
                ("async fn main() { var meter = Meter { value: 1 }; meter.read({ meter = Meter { value: 2 }; 0 }).await; }",
                 "E_MOVE", "meter = Meter { value: 2", "shared structure reference is live"),
                ("async fn main() { let meter = Meter { value: 1 }; meter.sync_read(next().await); }",
                 "E_BORROW", "await", "shared structure call argument cannot live across a suspension"),
                ("async fn main() { let meter = Meter { value: 1 }; let future = meter.read(); future.await; }",
                 "E_TYPE", "read()", "does not produce a storable future"),
                ("async fn escaped(meter: Meter) -> i32 { return meter.read(); } fn main() {}",
                 "E_TYPE", "read()", "does not produce a storable future"),
                ("async fn main() { let meter = Meter { value: 1 }; task::scope(async |s| { s.spawn(meter.read()); }).await; }",
                 "E_TYPE", "read()", "needs a direct call"),
                ("async fn total(meter: &Meter) -> i32 { meter.read().await } "
                 "async fn main() { let meter = Meter { value: 1 }; let future = total(&meter); future.await; }",
                 "E_TYPE", "total(&meter);", "does not produce a storable future"),
                ("async fn main() { let meter = Meter { value: 1 }; assert(meter.read().await > 0); }",
                 "E_TYPE", "await", "a contract or assert predicate cannot use"),
                ("struct Fault { v: i32; async fn invalid(&mut self) { self.v += 1; } } async fn main() { var f = Fault { v: 0 }; let _x = f.invalid(); }",
                 "E_BORROW", "invalid()", "await the call directly")):
            with self.subTest(body=body):
                error = self.reject(declarations + body + "\n", code, 10)
                self.assertIn(f":10:{body.rindex(token) + 1}: [{code}]", error)
                self.assertIn(message, error)

        for body, code, message in (
                ("let n = self.change();", "E_BORROW", "requires a named var"),
                ("consume(self);", "E_BORROW", "shared structure"),
                ("let n = self.read();", "E_TYPE", "await the call directly")):
            with self.subTest(body=body):
                source = declarations.replace("    fn sync_read", f"    async fn invalid(&self) {{ {body} }}\n    fn sync_read")
                error = self.reject(source + "fn main() {}\n", code, 5)
                self.assertIn(message, error)

    def test_ownership_checks_only_the_complete_prefix_before_a_body_diagnostic(self):
        source = '''module proof;
struct Volume { fn dims(&self) -> i32 { 7 } }
fn take(volume: Volume) {}
fn main() {
    let volume = Volume {};
    take(volume);
    volume.dims();
    assert(1);
}
fn later() -> bool { 2 }
'''
        self.write(source)
        for options, expected in (([], [(7, "E_MOVE")]),
                                  (["--max-errors", "2"], [(7, "E_MOVE"), (8, "E_TYPE")]),
                                  (["--max-errors", "3"], [(7, "E_MOVE"), (8, "E_TYPE"), (10, "E_TYPE")])):
            with self.subTest(options=options):
                checked = invoke("check", *options, self.source)
                self.assertEqual((checked.returncode, checked.stdout), (1, ""), checked)
                observed = re.findall(r":(\d+):\d+: \[(E_[A-Z_]+)\]", checked.stderr)
                self.assertEqual([(int(line), code) for line, code in observed], expected)
        partial = source.replace("volume.dims();\n    assert(1);", "volume.unknown();")
        self.write(partial)
        checked = invoke("check", "--max-errors", "2", self.source)
        self.assertIn(":7:12: [E_NAME]", checked.stderr)
        self.assertIn("[E_TYPE]", checked.stderr)
        self.assertNotIn("[E_MOVE]", checked.stderr)

    def test_custom_result_repl_same_position_local_types_stay_distinct(self):
        for result_type, expression, pattern in (
                ("Result<i32, Mark>", "Result::Err(Mark {})", "Result::Err(_)"),
                ("Result<Mark>", "Result::Ok(Mark {})", "Result::Ok(_)"),
                ("Result<Point3<Mark>>", "Result::Ok(Point3::<Mark>::new(1[mm], 2[mm], 3[mm]))", "Result::Ok(_)")):
            with self.subTest(result_type=result_type):
                value = f"{{ struct Mark; let result: {result_type} = {expression}; result }}"
                result = self.repl(f"let left = {value}\nlet peer = {value}\n"
                                   f"match left {{ {pattern} => 1, _ => 0 }}\n"
                                   f"match peer {{ {pattern} => 2, _ => 0 }}\n")
                self.assertEqual((result.returncode, result.stderr), (0, ""), result)
                left, peer, first, second = result.stdout.splitlines()
                self.assertTrue(left.startswith("left : Result<"), left)
                self.assertEqual(peer, left.replace("left : ", "peer : ", 1))
                self.assertEqual((first, second), ("1", "2"))
                mixed = self.repl(f"let left = {value}\nlet peer = {value}\nif true {{ left }} else {{ peer }}\n")
                self.assertEqual((mixed.returncode, mixed.stderr), (0, "cell:1:23: [E_TYPE] static check failed\n"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_inferred_result_repl_keeps_payload_identity_and_checks_reload(self):
        source = '''module proof;
fn measure() -> Result<_> { Result::Ok(2[mg]) }
fn sample() -> Result<_> { struct Local; Result::Ok(Point3::<Local>::new(1[mm], 2[mm], 3[mm])) }
'''
        self.write(source)
        binding = "let held = match sample() { Result::Ok(p) => p, Result::Err(_) => assert(false) };\n"
        distance = "match sample() { Result::Ok(p) => p.distance(held), Result::Err(_) => 0[mm] }\n"
        marker = "held : Point3<proof::Local@3:35>"
        ast = self.repl(":type measure()\n" + binding + distance, self.source)
        self.assertEqual((ast.returncode, ast.stdout.splitlines(), ast.stderr),
                         (0, ["Result<f64[mg]>", marker, "0 mm"], ""))
        with self.live_native_repl(self.source) as (child, console, _, _):
            console(":type measure()\n", "Result<f64[mg]>")
            console(binding, marker)
            console(distance, "0 mm")
            self.write(source.replace("2[mg]", "2[g]"))
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"inferred result type changed", refused)
            console(":type measure()\n", "Result<f64[mg]>")
            self.write(source.replace("new(1[mm]", "new(4[mm]"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(distance, "3 mm")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_inferred_result_debug_reload_preserves_the_checked_signature(self):
        source = '''module proof;
fn measure() -> Result<_> { Result::Ok(2[mg]) }
fn main() {
    match measure() { Result::Ok(value) => io::println(value), Result::Err(_) => {} };
}
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            self.write(source.replace("2[mg]", "2[g]"))
            self.assertIn("type layout changed", prompt("reload"))
            self.write(source.replace("2[mg]", "5[mg]"))
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"5 mg\n"), err)

    def test_repl_loads_functions_and_preserves_checked_bindings(self):
        result = self.repl("let mass = total(250[mg], 750[mg]);\n:type mass\nmass\n:own mass\n"
                           "mass + 2[s]\nmass\n:{\n{ let n = 2;\n n * 3 }\n:}\n:quit\n",
                           ROOT / "examples/prototype.sal")
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(),
                         ["mass : f64[g]", "f64[g]", "1 g", "mass : f64[g] (copy)", "1 g", "6"])
        self.assertIn("E_UNIT", result.stderr)
        self.assertNotIn("salus>", result.stderr)

    def test_repl_moves_queries_panics_and_destructors(self):
        self.write("""module resources;
struct G { id: i32; ~G() { io::println(self.id); } }
struct Pair { a: G; b: G; }
fn take(g: G) {}
fn main() { assert(false); }
""")
        result = self.repl("let p = Pair { a: G { id: 11 }, b: G { id: 22 } }\n"
                           ":type take(p.a)\n:own p\ntake(p.a)\n:own p\ntake(p.a)\n"
                           "let b = p.b\nlet moved = b\n:own b\nassert(false)\n:own moved\n"
                           "let fresh = G { id: 33 }\n:quit\n", self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["p : Pair", "void", "p : Pair (owned)", "11",
                         "p : Pair (partially moved)", "b : G", "moved : G", "b : G (moved)", "22", "fresh : G", "33"])
        for code in ("E_MOVE", "E_RUNTIME", "E_NAME"):
            self.assertIn(code, result.stderr)

    def test_timeout_drops_moved_arguments_and_skipped_captures_once(self):
        template = GUARDS + '''
async fn hold(g: Guard) { time::sleep_until(10).await; }
async fn main() {
    let g = make("resource");
    let ok = task::timeout_at(TICK, async |s| { hold(g).await; }).await;
    io::println(ok);
}'''
        self.effects(template.replace("TICK", "3"), ["audit:resource", "stdout:false"])
        self.effects(template.replace("TICK", "0"), ["stdout:false", "audit:resource"])
        self.reject(template.replace("TICK", "3").replace("io::println(ok)", "io::println(g.label)"), "E_MOVE")

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_rejects_incompatible_edits_atomically_and_can_retry(self):
        base = ("module edits;\nexport struct Data { x: i32; y: bool; }\n"
                "fn read(x: f64[mg]) -> i32 pre(x > 0[mg]) { 5 }\n"
                "fn main() {\n    io::println(read(1[mg]));\n}\n")
        self.write(base)
        with self.live_debugger() as (child, prompt):
            prompt("step")
            for edit in (base.replace("edits;", "edits2;"), base.replace("export struct", "struct"),
                         base.replace("x: i32; y: bool;", "y: bool; x: i32;"),
                         base.replace("f64[mg]", "f64[g]"), base.replace("> 0", ">= 0"),
                         base.replace("fn read", "async fn read"), base.replace("fn read", '#[req("R")] fn read'),
                         base + "fn added() {}\n"):
                self.write(edit)
                self.assertIn("restart required", prompt("reload"))
            self.write(base.replace("{ 5 }", "{ unknown() }"))
            self.assertIn("failed checking", prompt("reload"))
            self.write(base.replace("{ 5 }", "{ 12 }"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"12\n"), err)

    def test_move_errors_and_conditional_paths(self):
        for statement in (
            'let second = g; io::println(g.label);',
            'if true { let inner = g; } io::println(g.label);',
            'let v = if false { g } else { make("x") }; g;',
            'let twice = [g, g];', 'let repeated = [g; 2];',
            'let cloned = g.clone();', 'g; io::println(g.label);',
            'io::println(({ g }).label); io::println(g.label);',
            'let a = [g]; let part = a[0];',
        ):
            with self.subTest(statement=statement):
                self.reject(GUARDS + 'fn main(){ let g = make("PRIVATE-SENTINEL"); ' + statement + '}', "E_MOVE")
        self.effects(GUARDS + 'fn take(b: bool, g: Guard) { if b { let moved = g; return; } '
                     'io::println(g.label); }\nfn main(){ take(true, make("t")); take(false, make("f")); }',
                     ["audit:t", "stdout:f", "audit:f"])
        self.reject(GUARDS + 'struct Held { g: Guard; ~Held() { let moved = self.g; } } fn main() {}', "E_MOVE")
        self.reject(GUARDS + 'fn take(g: Guard) -> Guard post(g.label == "p") { return g; } fn main() {}',
                    "E_MOVE")
        self.reject('module m; struct Token; fn consume(t: Token) -> bool { true } '
                    'fn main(){ let t = Token {}; assert(consume(t)); }', "E_MOVE")

    def test_match_whole_binding_shadows_only_its_arm_and_preserves_variant_lookup(self):
        source = '''module proof;
enum Response { Status(i32), Closed }
fn outcome() -> Result<i32> { Ok(4) }
fn choose(n: i32) -> i32 {
    let item: i32 = 20;
    let chosen = match n { item if item > 0 => item, item | item => item + 100 };
    chosen + item
}
fn main() {
    let absent: i32? = None;
    let result: i32 = match absent { None => 1, Some(n) => n };
    let same: i32 = match Response::Status(5) { None => match None {
        Response::Status(n) => n,
        Response::Closed => 0,
    } };
    let success: i32 = match outcome() { Ok(n) => n, Err(_) => 0 };
    let local: i32 = match 8 { Ok => Ok };
    io::println(result + same + success + local);
    io::println(choose(2));
    io::println(choose(-1));
}
'''
        self.write(source)
        self.assert_engines((0, "18\n22\n119\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("item | item => item + 100", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        report = self.inspect(source)
        guarded = next(i for i, item in enumerate(report["symbols"])
                       if item["name"] == "item" and item["selectionRange"]["start"] == {"line": 5, "character": 27})
        self.assertEqual(sum(1 for hit in report["occurrences"] if hit.get("symbol") == guarded), 3)
        self.assertEqual([hit["detail"] for hit in report["occurrences"] if hit.get("detail") == "Option::None"],
                         ["Option::None"])

        for expression, code, message in (
            ("match true { name if true => name }", "E_MATCH", "non-exhaustive"),
            ("match true { name => name, false => true }", "E_MATCH", "unreachable"),
            ("match true { name | _ => name }", "E_MATCH", "same names and types"),
            ("match true { name | other => name }", "E_MATCH", "same names and types"),
            ("{ match true { name => name }; name }", "E_NAME", "unknown name"),
            ('match Phi::new("PRIVATE-SENTINEL") { whole => whole }', "E_PHI", "protected subject"),
        ):
            with self.subTest(expression=expression):
                self.assertIn(message, self.reject(program(expression + ";"), code))
        self.assertIn("only borrowed here", self.reject(GUARDS + '''
enum Packet { Data(Guard), Missing }
fn consume(packet: Packet) -> bool { false }
fn route(packet: Packet) -> bool {
    match packet { whole if consume(whole) => true, rest => consume(rest) }
}
fn main() {}
''', "E_MOVE"))

    def test_mutable_flow_reinitialization_and_pending_index_borrows(self):
        pre = GUARDS + "fn take(g: Guard) {}\n"
        for body in [
            'var g=make("a"); while flag { take(g); if flag { continue; } g=make("b"); }',
            'var g=make("a"); while flag { g=make("b"); take(g); } io::println(g.label);',
            'var g=make("a"); take(g); if flag { g=make("b"); } take(g);',
            'var a=[make("a")]; io::println(a[{ a=[make("b")]; 0 }].label);',
            'var a=[make("a")]; io::println(a[{ let moved=a; 0 }].label);',
        ]:
            with self.subTest(body=body):
                self.reject(pre + "fn f(flag:bool) {" + body + "} fn main(){}", "E_MOVE")
        self.reject(pre + '''async fn main() {
    var g=make("a"); task::timeout_at(2, async |s| {
        take(g); time::sleep_until(7).await; g=make("b");
    }).await; take(g);
}''', "E_MOVE")
        self.effects(pre + '''fn f(flag:bool) {
    var g=make("a"); take(g);
    if flag { g=make("left"); } else { g=make("right"); }
    io::println(g.label);
} fn main(){f(true); f(false);}''', ["audit:a", "stdout:left", "audit:left",
                                      "audit:a", "stdout:right", "audit:right"])

    def test_nested_enum_patterns_preserve_ownership_and_choose_the_matching_alternative(self):
        source = GUARDS + """
enum Leaf { Empty, Pick(i32, Guard), Spare { payload: Guard, n: i32 } }
enum Middle { Slot(Leaf), Blank }
enum Outer { Wrap { left: Middle, right: Middle, extra: i32 }, None }
fn consume(g: Guard) { io::println(g.label); }
fn use_it(o: Outer) {
    match o {
        Outer::Wrap { right: Middle::Slot(Leaf::Pick(x, g)), left: Middle::Slot(Leaf::Empty), .. }
            if x == 0 => consume(g),
        Outer::Wrap { right: Middle::Slot(Leaf::Pick(x, g)), left: Middle::Slot(Leaf::Empty), .. }
        | Outer::Wrap { left: Middle::Slot(Leaf::Spare { payload: g, n: x }), right: Middle::Blank, .. } => {
            io::println(x);
            consume(g);
        },
        _ => {},
    }
}
fn main() {
    use_it(Outer::Wrap { left: Middle::Slot(Leaf::Empty), right: Middle::Slot(Leaf::Pick(1, make("right"))), extra: 0 });
    use_it(Outer::Wrap { left: Middle::Slot(Leaf::Spare { payload: make("left"), n: 2 }), right: Middle::Blank, extra: 0 });
    use_it(Outer::Wrap { left: Middle::Blank, right: Middle::Slot(Leaf::Pick(3, make("discarded"))), extra: 0 });
}
"""
        formatted = self.fmt(source.encode())
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        expected = (0, "1\nright\n2\nleft\n", "audit:right\naudit:left\naudit:discarded\n")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
        steals = source.replace("fn use_it", "fn steal(g: Guard) -> bool { true }\nfn use_it")
        self.reject(steals.replace("if x == 0", "if steal(g)"), "E_MOVE")

    def test_check_stdin_validates_the_buffer_without_running_it_or_reading_the_label(self):
        label = str(self.source)
        self.write("not a program")

        def check(text):
            return subprocess.run([str(BINARY), "check", "--stdin", label], input=text,
                                  capture_output=True, text=True, timeout=12)

        checked = check(program('io::println("must not run");'))
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        source = (ROOT / "tests/prototype/cases/unit.sal").read_text(encoding="utf-8")
        rejected = check(source)
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn(f"{label}:5:22: [E_UNIT]", rejected.stderr)
        self.assertEqual(self.source.read_text(encoding="utf-8"), "not a program")
        self.write(source)
        self.assertEqual(rejected.stderr, invoke("check", self.source).stderr)
        self.assertEqual(check("").returncode, 1)
        self.assertEqual(invoke("run", "--stdin", label).returncode, 2)
        (self.source.parent / "--stdin").write_text(program(""), encoding="utf-8")
        literal = subprocess.run([str(BINARY), "check", "--stdin"], cwd=self.source.parent,
                                 input="invalid", capture_output=True, text=True, timeout=12)
        self.assertEqual((literal.returncode, literal.stdout, literal.stderr), (0, "", ""))

    def test_check_recovers_local_function_bodies_in_source_order_within_the_limit(self):
        self.write('''module edits;
struct Token { value: i32; }
fn main() {
    fn first() -> bool { 1 }
    let token = Token { value: 7 };
    let moved = token;
    io::println(token.value);
    fn second() -> i32 { false }
    let flag: bool = 2;
}
''')
        expected = [(4, "E_TYPE"), (7, "E_MOVE"), (8, "E_TYPE"), (9, "E_TYPE")]
        for limit in range(1, len(expected) + 1):
            with self.subTest(limit=limit):
                checked = invoke("check", "--max-errors", str(limit), self.source)
                self.assertEqual((checked.returncode, checked.stdout), (1, ""))
                errors = re.findall(r":(\d+):\d+: \[(E_[A-Z_]+)\]", checked.stderr)
                self.assertEqual([(int(line), code) for line, code in errors], expected[:limit])
        first = invoke("check", self.source).stderr
        self.assertIn(":4:", first)
        self.assertEqual(len(first.splitlines()), 1)
        executable = self.source.with_suffix(".bin")
        for command in (("run",), ("run", "--engine", "mir"), ("build", "-o", executable)):
            with self.subTest(command=command):
                rejected = invoke(*command, self.source)
                self.assertEqual((rejected.returncode, rejected.stdout, rejected.stderr), (1, "", first))
        self.assertFalse(executable.exists())

    def test_collects_independent_static_diagnostics_after_syntax_is_valid(self):
        self.write("module edits;\nstruct Packet { n: i32; }\n"
                   "fn first(n: i32) -> i32 pre(missing) { n }\n"
                   'fn second() { io::println("PRIVATE-SAMPLE"); let flag: bool = 1; }\n'
                   "fn third() { let packet = Packet { n: 1 }; let moved = packet; io::println(packet.n); }\n")
        args = ("check", "--library", "--max-errors", "50", self.source)
        result = invoke(*args)
        self.assertEqual((result.returncode, result.stdout), (1, ""), result)
        errors = result.stderr.splitlines()
        self.assertEqual([re.search(r"\[(E_\w+)\]", line).group(1) for line in errors],
                         ["E_NAME", "E_TYPE", "E_MOVE"])
        self.assertNotIn("PRIVATE-SAMPLE", result.stderr)
        self.assertEqual(invoke("check", "--max-errors", "2", "--library", self.source).stderr.splitlines(), errors[:2])
        self.write("module clean; fn helper() -> i32 { 1 }")
        self.assertEqual(invoke(*args).returncode, 0)
        self.assertIn("main", invoke("check", "--max-errors", "50", self.source).stderr)
        self.write('module testonly; #[test] fn test_math() { assert(2 + 2 == 4); }')
        self.assertEqual(invoke("check", "--max-errors", "50", self.source).returncode, 0)
        self.write('module effects; fn writes() -> bool { io::println("PRIVATE-SAMPLE"); true }\n'
                   'fn main() pre(writes()) {}')
        self.assertEqual(invoke("check", "--max-errors", "50", self.source).stderr, invoke("check", self.source).stderr)
        self.assertIn("which can write output", invoke("check", self.source).stderr)

    def test_published_invalid_examples(self):
        for case, code, line in [("unit", "E_UNIT", 5), ("frame", "E_SPACE", 5), ("phi", "E_PHI", 4)]:
            with self.subTest(case=case):
                fixture = Path(__file__).parent / "cases" / (case + ".sal")
                result = self.reject(fixture.read_text(encoding="utf-8"), code, line)
                self.assertNotIn("SYNTHETIC-ID", result)

    def test_radix_literals_keep_value_context_pattern_unit_and_source_spelling(self):
        source = """module proof;
const GROUP: u16 = 0x00_29_;
const WIDE: i64 = -0x8000_0000_0000_0000;
fn pair(group: u16, offset: u8) -> (u16, u8) { (group, offset) }
fn min_i32() -> i32 { -0b10000000_00000000_00000000_00000000 }
fn main() {
    const OFFSET: u8 = 0b1_0000;
    let holder = ((pair(GROUP, OFFSET), [0x25, 0b10]), false);
    io::println(holder.0.0.0);
    io::println(holder.0.0.1);
    io::println(holder.0.1[0b1]);
    io::println(min_i32());
    io::println(WIDE);
    let max: u32 = 0xFFFF_FFFF;
    io::println(max);
    let largest: i64 = 0x7FFF_FFFF_FFFF_FFFF;
    io::println(largest);
    io::println(match min_i32() { -0x8000_0000..=-0x7fff_ffff => 0b1, _ => 0x0 });
    io::println(0x29[mg]);
    io::println(0b101___ + 0x3);
    io::println(1__2_.5_0e+1);
    io::println(0x2..=0b100);
    io::println(f"{0xF_F__}");
}
"""
        expected = (0, "41\n16\n2\n-2147483648\n-9223372036854775808\n4294967295\n9223372036854775807\n"
                    "1\n41 mg\n8\n125\n2..=4\n255\n", "")
        self.write(source)
        self.assert_engines(expected)
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        for spelling in ("0x00_29_", "0b101___", "holder.0.0.0", "holder.0.1[0b1]", "1__2_.5_0e+1"):
            self.assertIn(spelling, formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        self.assert_engines(expected)

    def test_f64_nan_min_max_compare_observe_and_evaluate_operands_once(self):
        source = """module proof;
const INVALID: f64 = f64::NAN;
fn value(label: str, input: f64) -> f64 { io::println(label); input }
fn main() {
    let n = value("left", INVALID).min(value("right", 7.0));
    assert(n.is_nan());
    assert(n != n);
    assert(!(n == n));
    assert(!(n > 0.0));
    assert(!(n <= 0.0));
    assert(!(0.0 >= n));
    assert(!(0.0 < n));
    assert(n.max(f64::NAN).is_nan());
    assert(!2.0.is_nan());
    assert((-0.0).min(0.0) == 0.0);
    assert(0.0.max(-0.0) == 0.0);
    io::println((-4.0).min(2.0));
    io::println((-4.0).max(2.0));
    io::println(2.0[mg] as f64[mg]);
}
"""
        self.write(source)
        self.assert_engines((0, "left\nright\n-4\n2\n2 mg\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        self.assertIn("const INVALID: f64 = f64::NAN;", formatted.stdout)
        self.assertIn("assert(!2.0.is_nan());", formatted.stdout)
        ir = invoke("emit-llvm", self.source)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""), ir)
        self.assertIn("call double @llvm.minimum.f64", ir.stdout)
        self.assertIn("call double @llvm.maximum.f64", ir.stdout)
        self.assertIn("fcmp uno double", ir.stdout)
        self.assertNotRegex(ir.stdout, r"\b(?:fcmp|call) (?:fast|nnan|nsz)\b")

    def test_f64_is_finite_observes_explicit_values_and_units(self):
        self.write("""module proof;
const MEASURED_NAN: f64[mL/h] = f64::NAN as f64[mL/h];
constexpr fn infinity() -> f64[mL/h] { f64::INFINITY as f64[mL/h] }
const MEASURED_INF: f64[mL/h] = infinity();
fn measure() -> f64[mL/h] { io::println("once"); -f64::INFINITY as f64[mL/h] }
struct Observer { fn is_finite(&self) -> bool { false } }

fn main() {
    assert(0.0.is_finite());
    assert((-0.0).is_finite());
    assert(4.9406564584124654e-324.is_finite());
    assert((-4.9406564584124654e-324[mL/h]).is_finite());
    assert(1.7976931348623157e308[mL/h].is_finite());
    assert((-1.7976931348623157e308).is_finite());
    assert((-0.0[mL/h]).is_finite());
    assert(!f64::NAN.is_finite());
    assert(!f64::INFINITY.is_finite());
    assert(!(-f64::INFINITY).is_finite());
    assert(!MEASURED_NAN.is_finite());
    assert(!MEASURED_INF.is_finite());
    assert(!(f64::INFINITY as f64[1]).is_finite());
    assert(!(-f64::INFINITY as f64[Cel]).is_finite());
    let observed = measure().is_finite();
    assert(!observed);
    assert(!Observer {}.is_finite());
}
""")
        self.assert_engines((0, "once\n", ""))
        ir = invoke("emit-llvm", self.source)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""), ir)
        self.assertIn("call double @llvm.fabs.f64", ir.stdout)
        self.assertIn("fcmp olt double", ir.stdout)
        self.assertNotRegex(ir.stdout, r"\b(?:fcmp|call) (?:fast|nnan|ninf|nsz)\b")

    def test_f64_nan_keeps_finite_identity_casts_available_without_the_runtime(self):
        root = self.modules({"numbers.sal": """module numbers;
export fn keep(value: f64) -> f64 { value as f64 }
export fn attach(value: f64) -> f64[mm] { value as f64[mm] }
"""})
        entry = root / "entry.sal"
        finite = """module proof;
import numbers;
fn main() -> i32 {
    let plain = -0.0;
    let same = plain as f64;
    let measured = same as f64[mm];
    if measured == 0.0[mm] { 0 } else { 1 }
}
"""
        nan = """module proof;
fn main() -> i32 { if f64::NAN.min(2.0).is_nan() { 0 } else { 1 } }
"""
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        for name, text in (("inf-observer", "module proof; fn main() -> i32 { if (f64::INFINITY as f64[1]).is_finite() { 1 } else { 0 } }"),
                           ("finite-single", finite.replace("import numbers;\n", "")),
                           ("finite-linked", finite), ("nan-selection", nan)):
            with self.subTest(name=name):
                entry.write_text(text, encoding="utf-8")
                ir = invoke("emit-llvm", "--no-salus-runtime", entry)
                self.assertEqual((ir.returncode, ir.stderr), (0, ""), ir)
                self.assertNotIn("@salus_fail", ir.stdout)
                self.assertNotIn("@salus_raise", ir.stdout)
                ll = root / (name + ".ll")
                ll.write_text(ir.stdout, encoding="utf-8")
                output = root / name
                built = subprocess.run([clang, "-Wno-override-module", ll, "-o", output],
                                       capture_output=True, text=True, timeout=30)
                self.assertEqual(built.returncode, 0, built.stderr)
                run = subprocess.run([output], capture_output=True, text=True, timeout=10)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", ""))

        for text in (
            "module proof; fn main() { let _ = f64::NAN as f64; }",
            "module proof; fn main() { let _ = f64::INFINITY as f64; }",
            "module proof; fn main() { let _ = 1e309 as f64; }",
            "module proof; fn main() { let _ = 1.0[g] as f64[mg]; }",
            "module proof; import numbers; fn main() { let _ = numbers::keep(2.0); }",
        ):
            with self.subTest(text=text):
                entry.write_text(text, encoding="utf-8")
                ir = invoke("emit-llvm", "--no-salus-runtime", entry)
                self.assertEqual((ir.returncode, ir.stdout), (2, ""))
                self.assertIn("this program calls the Salus runtime", ir.stderr)

    def test_compound_scale_against_rational_oracle(self):
        cases = [("mL", "mm.mm.mm", Fraction(1000)),
                 ("g/h", "mg/s", Fraction(1000, 3600)),
                 ("mm/min", "cm/h", Fraction(60, 10)),
                 ("mL/L", "%", Fraction(100, 1000))]
        self.write(program("\n".join(f"io::println(13[{a}] as f64[{b}]);" for a,b,_ in cases)))
        result = invoke("run", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(result.stdout.splitlines()), len(cases))
        for (_, unit, ratio), row in zip(cases, result.stdout.splitlines()):
            value, label = row.split()
            self.assertEqual(label, unit)
            self.assertAlmostEqual(float(value), float(13*ratio), places=12)
        message = self.reject(program("io::println(1[mg.mg.mg.mg.mg.mg.mg] as f64[g.g.g.g.g.g.g]);"), "E_UNIT")
        self.assertRegex(message.lower(), r"exact|precision|correctly rounded")

    def test_unit_alias_uses_the_canonical_type_scale_and_display(self):
        source = """module proof;
const MASS: f64[mcg] = 1000[ug];
fn density(n: f64[mcg/mL]) -> f64[ug/mL] { n }
fn main() {
    let ratio: f64[1] = 3000[mcg/ug];
    assert(ratio == 3000[1]);
    assert(2[ug] + 3[mcg] == 5[ug]);
    assert(1[mcg1] == 1[ug]);
    io::println(MASS);
    io::println(MASS as f64[mg]);
    io::println(density(2[mcg/mL]));
    io::println((1[mg/mL] as f64[mcg/mL]) * 2[mL]);
}
"""
        self.write(source)
        self.assert_engines((0, "1000 ug\n1 mg\n2 ug/mL\n2000 ug\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        self.assertIn("f64[mcg/mL]", formatted.stdout)
        self.assertIn("3000[mcg/ug]", formatted.stdout)

    def test_duration_alias_and_context_use_exact_integer_literals_in_all_engines(self):
        source = """module proof;
const EXACT: Duration = 9007199254740993[ns];
const MILLIS: i64[ns] = in_nanos(500[ms]);
constexpr fn in_nanos(t: i64[ms]) -> Duration { t as Duration }
fn from_ns(t: i64[ns]) -> Duration { t }
fn from_duration(t: Duration) -> i64[ns] { t }
fn timeout(t: Duration = 30[s]) -> i64[ns] { t }
fn main() {
    let a: Option<Duration> = Some(500[ms]);
    let b: Option<i64[ns]> = a;
    let c: [Duration; 2] = [30[s], 500[ms]];
    let elapsed: i64[ms] = 500[ms];
    io::println(from_duration(from_ns(EXACT)));
    io::println(timeout());
    io::println(timeout(t: 500[ms]));
    io::println(from_ns(1[min]));
    io::println(elapsed as Duration);
    io::println(MILLIS == c[1]);
    if let Some(n) = b { io::println(n); }
}
"""
        self.write(source)
        expected = (0, "9007199254740993 ns\n30000000000 ns\n500000000 ns\n60000000000 ns\n"
                       "500000000 ns\ntrue\n500000000 ns\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(source.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)

        for code, text, hint in (
            ("E_TYPE", "0.5[s]", "expects i64[ns]"),
            ("E_TYPE", "0.5", "expects i64[ns]"),
            ("E_UNIT", "500", "but receives i64"),
            ("E_UNIT", "1[mg]", "the units measure different quantities"),
            ("E_UNIT", "1[ns.ms/s]", "could lose a remainder"),
            ("E_TYPE", "9223372037[s]", "overflow in duration literal"),
            ("E_TYPE", "-9223372037[s]", "overflow in duration literal"),
        ):
            with self.subTest(text=text):
                self.assertIn(hint, self.reject(f"module proof; const D: Duration = {text}; fn main() {{}}", code))
        self.assertIn("must be explicit", self.reject(
            "module proof; fn f(t: i64[s]) -> Duration { t } fn main() {}", "E_UNIT"))

    def test_duration_explicit_nearest_rounds_exact_binary64_and_diagnoses_errors(self):
        samples = (
            "0.5", "-0.5", "-0.0", "0.0009765625", "-0.0009765625", "0.0000000004999999999",
            "0.0000000005", "-0.0000000005", "5e-324", "-5e-324",
            "9223372036.854774", "-9223372036.854774",
        )
        expected = []
        for literal in samples:
            ns = Fraction.from_float(float(literal)) * 10 ** 9
            magnitude = int(abs(ns) + Fraction(1, 2))
            expected.append(f"{-magnitude if ns < 0 else magnitude} ns\n")
        body = "\n".join(f"io::println(convert({literal}));" for literal in samples)
        self.write("module proof;\n"
                   "fn convert(x: f64) -> Duration { Duration::from_secs_f64(x, round: Nearest) }\n"
                   "fn once() -> f64 { io::println(\"once\"); 0.5 }\n"
                   f"fn main() {{ {body}\n"
                   "io::println(Duration::from_secs_f64(round: Nearest, seconds: once())); }")
        self.assert_engines((0, "".join(expected) + "once\n500000000 ns\n", ""))
        for args, code, hint in (
            ("0.5", "E_TYPE", "requires explicit"),
            ("0.5, Nearest", "E_TYPE", "requires explicit"),
            ("0.5, round: Down", "E_TYPE", "must be explicitly written"),
            ("0.5, round: true", "E_TYPE", "must be explicitly written"),
            ("0.5, mode: Nearest", "E_NAME", "no parameter named"),
            ("0.5[s], round: Nearest", "E_UNIT", "expects f64"),
            ("0.5[1], round: Nearest", "E_UNIT", "without a unit"),
            ("true, round: Nearest", "E_TYPE", "expects f64"),
        ):
            with self.subTest(args=args):
                self.assertIn(hint, self.reject(program(f"let _ = Duration::from_secs_f64({args});"), code))
        for value, hint in (
            ("f64::NAN", "Duration conversion requires finite seconds"),
            ("9223372036.854776", "Duration conversion is outside the signed 64-bit nanosecond range"),
            ("-9223372036.854776", "Duration conversion is outside the signed 64-bit nanosecond range"),
        ):
            with self.subTest(value=value):
                self.write("module proof;\nfn convert(x: f64) -> Duration { Duration::from_secs_f64(x, round: Nearest) }\n"
                           f"fn main() {{ io::println(\"before\"); io::println(convert({value})); }}")
                self.assert_engines((1, "before\n", f"{self.source}:2:34: [E_RUNTIME] {hint}\n"))
        self.assertIn("can only call", self.reject(
            "module proof; const D: Duration = Duration::from_secs_f64(0.5, round: Nearest); fn main() {}",
            "E_TYPE"))

    def test_standard_coordinate_imports_resolve_canonical_frames_across_engines_and_repl(self):
        modules = self.modules({
            "med/geometry.sal": "a disk file cannot override standard coordinates\n",
            "frames/axes.sal": "module frames.axes; export import med.geometry.{Lps as Patient, Ras as Image};\n",
        })
        source = """module geometry_example;
import med.geometry as axes;
import med.geometry.{Lps as Patient, Ras};
fn legacy(p: Point3<Lps>) -> Point3<Lps> { p }
fn example() -> f64[mm] {
    let p: Point3<Patient> = legacy(Point3::<axes::Lps>::new(1[mm], 2[mm], 3[mm]));
    let q: Point3<axes::Ras> = Point3::<Ras>::new(-1[mm], -2[mm], 3[mm]);
    let flip: Affine<axes::Ras, Patient> = Affine::<Ras, axes::Lps>::flip_xy();
    p.distance(flip * q)
}
fn main() { io::println(example()); }
"""
        self.write(source)
        for run in (invoke("run", self.source), invoke("run", "--engine", "mir", self.source), self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "0 mm\n", ""), run)

        bare = subprocess.run([BINARY, "check", "--stdin", "geometry.sal"], input=source, text=True,
                              capture_output=True, cwd=modules, timeout=10)
        self.assertEqual((bare.returncode, bare.stdout, bare.stderr), (0, "", ""), bare)
        index = json.loads(invoke("inspect", self.source).stdout)
        self.assertNotIn("definitionSources", index)
        self.assertIn("struct med.geometry::Lps", [item.get("detail") for item in index["occurrences"]])

        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for flags in modes:
            repl = self.repl("example()\n", *flags, self.source)
            self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "0 mm\n", ""), repl)
        if sys.platform in ("darwin", "linux"):
            repl = self.repl(":break axes::Ras\n:clear axes::Ras\n:break axes::fake\nexample()\n",
                             "--engine", "native", self.source)
            self.assertEqual((repl.returncode, repl.stdout), (0, "0 mm\n"), repl)
            self.assertEqual([line.split(": ", 1)[1] for line in repl.stderr.splitlines()],
                             ["[E_NAME] unknown or duplicate name"] * 3)

        facade = source.replace("import med.geometry.{Lps as Patient, Ras};", "import frames.axes.*;")
        facade = facade.replace("Point3::<Ras>", "Point3::<Image>").replace("Affine::<Ras,", "Affine::<Image,")
        self.write(facade)
        actual = self.native(self.source)
        self.assertEqual((actual.returncode, actual.stdout, actual.stderr), (0, "0 mm\n", ""), actual)
        index = json.loads(invoke("inspect", self.source).stdout)
        self.assertEqual({item["path"] for item in index["definitionSources"].values()}, {"frames/axes.sal"})

        fake = """module example;
import med.geometry as axes;
struct Ras;
fn main() {
    let q = Point3::<Ras>::new(-1[mm], -2[mm], 3[mm]);
    let _ = Affine::<axes::Ras, axes::Lps>::flip_xy() * q;
}
"""
        self.assertIn("cannot transform Point3<example::Ras>", self.reject(fake, "E_SPACE", 6))
        self.assertIn("has no member `Custom`", self.reject(
            "module example; import med.geometry.{Custom}; fn main() {}", "E_NAME", 1))
        self.assertIn("reserved for the Salus standard library", self.reject(
            "module med.geometry; export struct Lps; fn main() {}", "E_MODULE_NAME", 1))
        override = invoke("check", "--library", "--doc-prelude", f"med.geometry={modules / 'med/geometry.sal'}", self.source)
        self.assertEqual(override.returncode, 2, override)
        self.assertIn("cannot replace the med.geometry standard module", override.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_standard_coordinate_imports_rebuild_debug_revisions_and_stay_single_source(self):
        before = """module geometry_example;
import med.geometry.{Lps as Patient, Ras as Image};
fn main() {
    let a = Point3::<Patient>::new(1[mm], 2[mm], 3[mm]);
    let b = Point3::<Image>::new(-1[mm], -2[mm], 3[mm]);
    io::println(a.distance(Affine::<Image, Patient>::flip_xy() * b));
}
"""
        self.write(before)
        state = self.key_state()
        record, store = self.source.with_suffix(".salrec"), self.source.with_name("kept")
        with self.live_debugger("--record", record, "--keep-sources", store, state=state) as (child, prompt):
            self.write(before.replace("new(1[mm]", "new(4[mm]"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"3 mm\n"), err)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual(info["version"], 1)
        replay = self.recorded("replay", record, "--sources-from", store, state=state)
        self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, b"3 mm\n", b""), replay)

    def test_standard_coordinate_imports_survive_unreadable_local_imports_in_partial_sessions(self):
        source = """module geometry_example;
import tools.helper;
import med.geometry.{Ras as Frame};
fn work() -> i32 { 7 }
fn shape() { let point = Point3::<Frame>::new(1[mm], 2[mm], 3[mm]); }
"""
        self.write(source)
        repl = self.repl("work()\n:type Point3::<Frame>::new(1[mm], 2[mm], 3[mm])\n", self.source)
        self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "7\nPoint3<Ras>\n", ""), repl)

        def check_inspection():
            inspected = invoke("inspect", self.source)
            self.assertEqual((inspected.returncode, inspected.stderr), (0, ""), inspected)
            symbols = json.loads(inspected.stdout)["symbols"]
            self.assertIn("let point: Point3<Ras>", [symbol["detail"] for symbol in symbols])

        missing = invoke("check", "--library", self.source)
        self.assertEqual(missing.returncode, 1, missing)
        self.assertIn("[E_MODULE_NOT_FOUND]", missing.stderr)
        check_inspection()
        self.modules({"tools/helper.sal": "module tools.helper; export fn broken() -> Missing { 1 }\n"})
        check_inspection()

    def test_block_coordinate_markers_shadow_lexically_across_engines(self):
        source = """module geometry;
struct Space;
fn main() {
    let global = Point3::<Space>::new(0[mm], 0[mm], 0[mm]);
    {
        struct Space;
        let token: Space = Space {};
        let local = Point3::<Space>::new(3[mm], 4[mm], 0[mm]);
        { io::println(local.distance(Point3::<Space>::new(0[mm], 0[mm], 0[mm]))); }
        io::println(local);
    }
    io::println(global.distance(Point3::<Space>::new(0[mm], 0[mm], 0[mm])));
}
"""
        self.write(source)
        expected = "5 mm\nPoint3<geometry::Space@6:16>(3 mm, 4 mm, 0 mm)\n0 mm\n"
        for result in (invoke("run", "--engine", "ast", self.source),
                       invoke("run", "--engine", "mir", self.source), self.native(self.source)):
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, expected, ""), result)

        spans = json.loads(invoke("inspect", self.source).stdout)["occurrences"]
        rows = source.splitlines()

        def symbol_at(row, token, *, last=False):
            col = (rows[row].rindex if last else rows[row].index)(token)
            [item] = [span for span in spans if span["range"]["start"] == {"line": row, "character": col}]
            return item["symbol"]

        outer = symbol_at(1, "Space")
        inner = symbol_at(5, "Space")
        self.assertNotEqual(inner, outer)
        self.assertEqual([symbol_at(i, "Space") for i in (3, 11)], [outer, outer])
        self.assertEqual([symbol_at(i, "Space") for i in (6, 7, 8)] + [symbol_at(6, "Space", last=True)], [inner] * 4)
        formatted = self.fmt(source.encode())
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.write(formatted.stdout.decode())
        self.assertEqual(invoke("check", self.source).returncode, 0)

    def test_block_coordinate_markers_retain_repl_values_and_reject_function_escape(self):
        bad = ("module geometry; struct Space;\nfn leak() -> Point3<Space> { "
               "struct Space; Point3::<Space>::new(0[mm], 0[mm], 0[mm]) }\nfn main() {}")
        self.assertIn("geometry::Space@", self.reject(bad, "E_SPACE", 2))

        self.write("module geometry; fn idle() {}")
        point = "{ struct Space; Point3::<Space>::new(0[mm], 0[mm], 0[mm]) };\n"
        result = self.repl("let a = " + point + "let b = " + point + "a.distance(a)\na.distance(b)\n"
                           "let mark = { struct Tag; Tag {} };\n:own mark\nlet again = mark;\n:own again\n",
                           self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertIn("\n0 mm\n", result.stdout)
        self.assertIn("again : geometry::Tag@", result.stdout)
        self.assertEqual(result.stdout.count(" (owned)\n"), 2, result)
        self.assertEqual(result.stderr.count("[E_SPACE]"), 1, result)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_block_coordinate_markers_keep_nominal_repl_bindings_across_reload(self):
        before = """module geometry;
struct Fixed;
fn point() -> Point3<Fixed> { Point3::<Fixed>::new(0[mm], 0[mm], 0[mm]) }
"""
        self.write(before)
        def binding(name):
            return f"let {name} = {{ struct Space; Point3::<Space>::new(0[mm], 0[mm], 0[mm]) }};\n"

        prefix = "Point3<geometry::Space@1:"
        col = binding("a").index("Space") + 1
        label = f"{prefix}{col}>"
        with self.live_native_repl(self.source) as (child, console, _, _):
            console(binding("a"), f"a : {label}")
            self.write(before.replace("0[mm]", "1[mm]", 1))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("a.distance(a)\n", "0 mm")
            console(binding("b"), f"b : {label}")
            error = self.native_repl_diagnostic(child, "a.distance(b)\n", b"[E_SPACE] static check failed")
            self.assertIn(b"[E_SPACE]", error)
            rejected = self.native_repl_diagnostic(child, "let tag = { struct Tag; Tag {} };\n",
                                                   b"[E_TYPE] static check failed")
            self.assertIn(b"[E_TYPE]", rejected)

            self.write(before.replace("{ Point3::<Fixed>", "{ struct Fixed; Point3::<Fixed>"))
            rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"[E_SPACE]", rejected)
            console("point()\n", "Point3<geometry::Fixed>(1 mm, 0 mm, 0 mm)")
            console("a.distance(a)\n", "0 mm")
            out, err = child.communicate(timeout=10)
            self.assertEqual((child.returncode, out), (0, b""), err)

    def test_nominal_coordinate_markers_keep_identity_through_imports_and_engines(self):
        self.modules({
            "frames/scanner.sal": """module frames.scanner;
export struct Space;
export fn point() -> Point3<Space> { Point3::<Space>::new(3[mm], 4[mm], 0[mm]) }
""",
            "frames/viewer.sal": """module frames.viewer;
export struct Space;
export fn point() -> Point3<Space> { Point3::<Space>::new(3[mm], 4[mm], 0[mm]) }
""",
            "frames/bridge.sal": """module frames.bridge;
export import frames.scanner.{Space as ScannerSpace};
""",
        })
        body = """module geometry;
import frames.scanner;
import frames.viewer;
import frames.bridge.{ScannerSpace as Acquisition};
fn main() {
    let p: Point3<Acquisition> = scanner::point();
    let origin = Point3::<scanner::Space>::new(0[mm], 0[mm], 0[mm]);
    let points = [p, origin];
    io::println(points[0]);
    io::println(f"{points[1]}: {p.distance(origin)}");
}
struct Local;
fn local() -> Point3<Local> { Point3::<Local>::new(0[mm], 0[mm], 0[mm]) }
"""
        self.write(body)
        check = invoke("check", self.source)
        self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""))
        indexed = invoke("inspect", self.source)
        self.assertEqual((indexed.returncode, indexed.stderr), (0, ""), indexed)
        index = json.loads(indexed.stdout)
        rows = body.splitlines()

        def occurrence(row, start, length):
            span = {"start": {"line": row, "character": start}, "end": {"line": row, "character": start + length}}
            [item] = [item for item in index["occurrences"] if item["range"] == span]
            return item

        for row, name in ((5, "Acquisition"), (6, "Space")):
            item = occurrence(row, rows[row].index(name), len(name))
            definition = item["definition"]
            self.assertEqual(index["definitionSources"][str(definition["source"])]["path"], "frames/scanner.sal")
            self.assertEqual(definition["range"], {"start": {"line": 1, "character": 14},
                                                   "end": {"line": 1, "character": 19}})
        local_decl = occurrence(11, rows[11].index("Local"), len("Local"))
        for offset in (rows[12].index("Local"), rows[12].rindex("Local")):
            self.assertEqual(occurrence(12, offset, len("Local"))["symbol"], local_decl["symbol"])

        label = "Point3<frames.scanner::Space>"
        expected = f"{label}(3 mm, 4 mm, 0 mm)\n{label}(0 mm, 0 mm, 0 mm): 5 mm\n"
        for run in (invoke("run", "--engine", "ast", self.source),
                    invoke("run", "--engine", "mir", self.source), self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""), run)
        debug = subprocess.run([BINARY, "debug", self.source], input="b 9\nc\nlocals\nq\n",
                               capture_output=True, text=True, timeout=8)
        self.assertEqual((debug.returncode, debug.stdout), (0, ""), debug)
        self.assertIn(f"p: {label} = {label}(3 mm, 4 mm, 0 mm)", debug.stderr)

        calls = "let p = {name}()\np\np.distance({name}())\n:quit\n"
        prompt_output = f"p : {label}\n{label}(3 mm, 4 mm, 0 mm)\n0 mm\n"
        ast = self.repl(calls.format(name="point"), self.source.parent / "frames/scanner.sal")
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr), (0, prompt_output, ""), ast)
        if sys.platform in ("darwin", "linux"):
            native = self.repl(calls.format(name="scanner::point"), "--engine", "native", self.source)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (0, prompt_output, ""), native)

        for original, changed, line in (
            ("scanner::point();", "viewer::point();", 6),
            ("p.distance(origin)", "p.distance(viewer::point())", 10),
            ("points[0]);", "points[0] as Point3<viewer::Space>);", 9),
        ):
            with self.subTest(changed=changed):
                message = self.reject(body.replace(original, changed), "E_SPACE", line)
                self.assertIn(label, message)
                self.assertIn("Point3<frames.viewer::Space>", message)
                self.assertNotIn("flip_xy", message)

    def test_debug_conditions_count_matching_calls_and_preserve_unrounded_values(self):
        self.write("""module monitor;
fn read_mass(n: i32, mass: f64[mg]) {
    io::println(n); io::println(n);
}
fn main() {
    read_mass(0, 750[mg]);
    read_mass(1, 1000[mg]);
    read_mass(2, 1000.0000000000002[mg]);
    read_mass(3, 1001[mg]);
}
""")
        for rule, expected in (("hit 2 if (mass as f64[g]) >= 1[g]", ["2"]),
                               ("if match n { 1..=2 if mass >= 1000[mg] => true, _ => false }", ["1", "2"]),
                               ("if mass > 1000[mg]", ["2", "3"]),
                               ("hit %2", ["1", "3"]), ("hit >= 3", ["2", "3"])):
            with self.subTest(rule=rule):
                debug = subprocess.run([str(BINARY), "debug", str(self.source)],
                                       input="b 3 " + rule + "\nc\n" + "locals\nc\n" * 4,
                                       capture_output=True, text=True, timeout=10)
                self.assertEqual(debug.returncode, 0, debug)
                self.assertEqual(re.findall(r"n: i32 = (\d+)", debug.stderr), expected)
                self.assertEqual(debug.stdout, "0\n0\n1\n1\n2\n2\n3\n3\n")

    def test_debug_rejects_effects_private_values_and_incompatible_units_before_running(self):
        self.write("""module private_values;
fn main() {
    let tag = Phi::new("RULE-PHI-CANARY");
    let note = "RULE-STRING-CANARY";
    let mass = 1[mg];
    io::println(mass);
}
""")
        commands = ["b 6 if mass == 1[mg]", "b 6 if tag == tag", "b 6 if note == note",
                    'b 6 if note == "RULE-LITERAL-CANARY"', "b 6 if io::read_line()",
                    'b 6 if match note { "RULE-PATTERN-CANARY" => true, _ => false }',
                    'b 6 if if let "RULE-PATTERN-CANARY" = tag { true } else { false }',
                    "b 6 if match true { false => io::read_line(), _ => true }",
                    "b 6 if mass < 1[s]", "b 6 hit 0", "b", "c", "locals", "d 6", "c"]
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="\n".join(commands) + "\n",
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(debug.returncode, 0, debug)
        self.assertEqual(debug.stdout, "1 mg\n")
        self.assertEqual(debug.stderr.count("[breakpoint]"), 1)
        self.assertIn("incompatible units", debug.stderr)
        self.assertIn("positive 32-bit integer", debug.stderr)
        self.assertIn("only bool, i32 and f64", debug.stderr)
        self.assertIn("deleted the breakpoint", debug.stderr)
        self.assertNotIn("CANARY", debug.stdout + debug.stderr)


if __name__ == "__main__":
    run_cli_unittest(globals())
