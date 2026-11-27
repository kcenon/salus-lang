"""격리된 픽스처 체크아웃 밖에서 사용자 검증 진입점을 실행한다."""
from contextlib import redirect_stdout
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
REAL_BINARY = ROOT / "compiler/prototype/build/salus"
REVIEW_PATH = Path("review/prototype-pilot/technical-review-3ed62fa.json")
SOURCES = (
    "examples/fibonacci.sal",
    "examples/integers.sal",
    "examples/branches.sal",
    "examples/logic.sal",
    "examples/match.sal",
    "examples/enum.sal",
    "examples/pattern_bindings.sal",
    "examples/string_patterns.sal",
    "examples/loops.sal",
    "examples/batch_latency.sal",
    "examples/arrays.sal",
    "examples/channel.sal",
    "examples/timeout.sal",
    "examples/cpu_jobs.sal",
    "examples/windowed_jobs.sal",
    "examples/atomic.sal",
    "examples/modules/app.sal",
    "examples/modules/dose/rate.sal",
    "examples/modules/dose/limit.sal",
    "examples/modules/dose/round.sal",
    "examples/modules/dose/order.sal",
    "examples/modules/dose/pump.sal",
    "review/g2-coverage/sources/precondition.sal",
    "review/g2-coverage/sources/postcondition.sal",
    "review/g2-coverage/sources/out-of-bounds.sal",
    "review/g2-coverage/sources/drop-normal.sal",
    "review/g2-coverage/sources/unwind-assert.sal",
    "tests/prototype/cases/i32-range.sal",
    "tests/prototype/cases/unit.sal",
    "tests/prototype/cases/frame.sal",
    "tests/prototype/cases/phi.sal",
    "review/g2-coverage/sources/div-zero.sal",
    "review/g2-coverage/sources/overflow-add.sal",
)


class VerificationCLI(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run(["make", "-C", str(ROOT / "compiler/prototype"), "BUILD_DIR=build"],
                       capture_output=True, check=True)

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.caller = Path(scratch.name)
        self.project = self.caller / "Salus checkout"
        self.script = self.project / "tools/verify.py"
        for name in ("tools/verify.py", "spec/grammar.ebnf", "spec/claims.md", "spec/p0-hazards.md",
                     "tools/doccheck/hazards.py", "tools/doccheck/claims.py", "tools/doccheck/scan.py",
                     "tools/doccheck/design_examples.py", "tools/doccheck/design_lexer.py",
                     "tools/doccheck/design_syntax.py", "tools/doccheck/ebnf.py", *SOURCES):
            dest = self.project / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, dest)
        for directory in ("tests/ui", "tests/run"):
            shutil.copytree(ROOT / directory, self.project / directory)
        self.compiler = self.project / "compiler/prototype"
        self.binary = self.compiler / "build/salus"
        self.binary.parent.mkdir(parents=True)
        self.binary.symlink_to(REAL_BINARY)
        (self.compiler / "Makefile").write_text("all:\n\t@:\n", encoding="utf-8")

    def report(self, *args, code=0, env=None, status=None):
        run = subprocess.run([sys.executable, "-IB", str(self.script), "--json", *args],
                             cwd=self.caller, capture_output=True, text=True, env=env, timeout=30)
        report = json.loads(run.stdout)
        self.assertEqual(run.stderr, "")
        self.assertEqual(run.returncode, code, (run.stdout, run.stderr))
        self.assertEqual(report["status"], status or {0: "passed", 1: "failed", 2: "error"}[code])
        self.assertEqual(report["human_review"], "pending")
        return report

    def replace(self, name, old, new):
        path = self.project / name
        source = path.read_text(encoding="utf-8")
        self.assertEqual(source.count(old), 1)
        path.write_text(source.replace(old, new), encoding="utf-8")

    def test_quick_evidence_includes_diagnostics_repairs_and_order(self):
        result = self.report()
        self.assertEqual(result["mode"], "quick")
        self.assertIsNone(result["git_head"])
        self.assertIsNone(result["recorded_technical_review"])
        cases = {case["id"]: case for case in result["cases"]}
        expected = {"fibonacci", "integer-context", "branch-edges", "short-circuit", "match-queue", "match-gap", "enum-payload", "enum-gap",
                    "pattern-bindings", "let-else-exit", "string-patterns", "string-pattern-gap", "precondition", "postcondition",
                    "mutable-batch", "mutable-immutable", "mutable-unit",
                    "while-stream", "while-eof", "while-repeated-move",
                    "array-read", "out-of-bounds", "drop-normal", "unwind-assert", "panic-cleanup", "optional-chain", "channel-ready",
                    "channel-suspend", "timeout-cancel", "scoped-cpu-jobs", "windowed-cpu-jobs", "atomic-before", "atomic-after",
                    "local-modules", "literal-range", "div-zero", "overflow-add",
                    "unit", "unit-alias", "forbidden-unit", "range-boundaries", "range-constant", "f32-range-boundaries", "f32-range-constant", "integer-unit-loss", "frame", "phi", "unit-fixed", "frame-fixed", "phi-fixed",
                    "explicit-discard", "unused-result", "unused-owned-future", "unused-async-call", "nan-min-max"}
        self.assertEqual((set(cases), len(result["cases"])), (expected, len(expected)))
        rows = {row["id"]: row for row in result["hazards"]}
        self.assertEqual(set(rows), {f"HZ-P0-{i:02d}" for i in range(1, 24)})
        self.assertEqual(rows["HZ-P0-08"]["cases"], ["nan-min-max"])
        self.assertEqual(rows["HZ-P0-08"]["planned_fixtures"], [])
        self.assertEqual(set(rows["HZ-P0-09"]["cases"]),
                         {"explicit-discard", "unused-result", "unused-owned-future", "unused-async-call"})
        self.assertEqual(rows["HZ-P0-09"]["planned_fixtures"], [])
        self.assertEqual(set(rows["HZ-P0-10"]["cases"]), {"unit-alias", "forbidden-unit"})
        self.assertEqual(rows["HZ-P0-10"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-11"]["cases"],
                         ["range-boundaries", "range-constant", "f32-range-boundaries", "f32-range-constant"])
        self.assertEqual(rows["HZ-P0-11"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-12"]["cases"], ["integer-unit-loss"])
        self.assertEqual(rows["HZ-P0-12"]["planned_fixtures"], [])
        self.assertTrue(all(row["status"] == ("passed" if row["cases"] else "design_only") for row in rows.values()))
        fixtures = {path for row in rows.values() for path in row["fixtures"]}
        self.assertEqual({item["path"] for item in result["hazard_syntax"]["items"]}, fixtures)
        self.assertEqual(result["hazard_syntax"]["passed"], len(fixtures))
        for case in cases.values():
            self.assertEqual(case["status"], "passed", case)
        timeout = {obs["phase"]: obs for obs in cases["timeout-cancel"]["observations"]}
        self.assertEqual(timeout["combined"]["stdout"], "audit:drop-child\ntimeout\n")
        self.assertEqual(timeout["task-trace"]["schedule"], "deadline-first")
        self.assertIn("clock tick=5\n", timeout["task-trace"]["stderr"])
        for name, expected_result in (("atomic-before", "i32:1"), ("atomic-after", "i32:0")):
            observations = {obs["phase"]: obs for obs in cases[name]["observations"]}
            self.assertEqual((observations["run"]["stdout"], observations["run"]["stderr"]), ("", ""))
            self.assertTrue(observations["task-trace"]["stderr"].endswith("result " + expected_result + "\n"))
        for case_id, schedule, event in (("channel-ready", "sender-first", "await-ready"),
                                         ("channel-suspend", "receiver-first", "await-suspend")):
            trace = next(obs for obs in cases[case_id]["observations"] if obs["phase"] == "task-trace")
            self.assertEqual((trace["schedule"], trace["returncode"], trace["stdout"]), (schedule, 0, "7\n"))
            self.assertIn(f"task=0 {event} op=receive", trace["stderr"])
        for case_id, expected_stdout in (("fibonacci", "fib(10) = 55\nfib(46) = 1836311903\n"),
                                         ("integer-context", "-3\n-3.5\n13\n"),
                                         ("branch-edges", "then\nreturn=1\nelse\nreturn=-1\n"),
                                         ("short-circuit", "false\ntrue\nfalse\n"),
                                         ("match-queue", "empty\npaused\nready\n"),
                                         ("enum-payload", "idle\nqueued 3\nretry\nheld 7\n"),
                                         ("pattern-bindings", "idle\nready 2\nempty\nreview\n"),
                                         ("string-patterns", "accepted\nretry\nhold\nunknown\nempty\nskipped\n"),
                                         ("while-stream", "accepted\nretry\nunknown\ndone\n"), ("while-eof", "accepted\ndone\n"),
                                         ("array-read", "5 mg\n9 mg\n"),
                                         ("unit-fixed", "250 mg/s\n"),
                                         ("frame-fixed", "0 mm\n"), ("phi-fixed", "accepted\n")):
            run = next(obs for obs in cases[case_id]["observations"] if obs["phase"] == "run")
            self.assertEqual((run["returncode"], run["stdout"], run["stderr"]),
                             (0, expected_stdout, ""))
        for case_id, diagnosis in (("match-gap", ":4:5: [E_MATCH] non-exhaustive match: missing 5"),
                                   ("enum-gap", ":10:5: [E_MATCH] non-exhaustive match: missing Job::Held"),
                                   ("string-pattern-gap", ":11:5: [E_MATCH] non-exhaustive match: missing other strings"),
                                   ("while-repeated-move", ":19:5: [E_MOVE] loop may move 'record' more than once"),
                                   ("let-else-exit", ":10:68: [E_MATCH] the `else` block of a pattern binding must exit"),
                                   ("unit", ":5:22: [E_UNIT]"),
                                   ("forbidden-unit", ":5:18: [E_UNIT] forbidden unit abbreviation 'cc' "
                                                      "at character 1 of unit 'cc'; use 'mL' instead"),
                                   ("frame", ":5:33: [E_SPACE]"),
                                   ("phi", ":4:26: [E_PHI]"), ("literal-range", ":3:22: [E_TYPE]")):
            for obs in cases[case_id]["observations"]:
                self.assertEqual((obs["returncode"], obs["stdout"]), (1, ""))
                self.assertIn(diagnosis, obs["stderr"])
        combined = next(obs for obs in cases["div-zero"]["observations"] if obs["phase"] == "combined")
        self.assertTrue(combined["stdout"].startswith("first\nsecond\n"))
        self.assertIn("div-zero.sal:4:18: [E_RUNTIME]", combined["stdout"])
        for name in SOURCES:
            self.assertEqual((self.project / name).read_bytes(), (ROOT / name).read_bytes())

    def test_previous_approval_identifies_its_evidence_even_if_this_run_fails(self):
        path = self.project / REVIEW_PATH
        path.parent.mkdir(parents=True)
        shutil.copyfile(ROOT / REVIEW_PATH, path)
        record = json.loads(path.read_text(encoding="utf-8"))
        report = record["evidence"]["report"]
        self.assertEqual((report["mode"], report["status"], len(report["cases"])),
                         ("full", "passed", 10))
        self.assertTrue(all(row["status"] == "passed" for row in report["cases"] + report["stages"]))
        counts = {s["id"]: s["tests"] for s in report["stages"] if "tests" in s}
        self.assertEqual(counts.pop("sanitizer-cli"), 27)
        self.assertEqual(sum(counts.values()), 135)

        self.replace("examples/integers.sal", "i32 = 10", "i32 = 11")
        current = self.report(code=1)
        self.assertIsNone(current["git_head"])
        self.assertEqual(current["recorded_technical_review"], {
            "scope": "prototype_test_results", "status": "approved", "reviewed_on": "2026-11-18",
            "reviewed_commit": "3ed62fa20107e3dda9dbbc94f19318c78c005592", "record": str(REVIEW_PATH),
        })

    # 형식이나 기준 커밋이 맞지 않는 승인 기록은 현재 실행의 사람 검토 근거로 표시할 수 없다.
    def test_invalid_review_record_cannot_supply_an_approval(self):
        path = self.project / REVIEW_PATH
        path.parent.mkdir(parents=True)
        saved = json.loads((ROOT / REVIEW_PATH).read_text(encoding="utf-8"))["review"]
        for contents in ("{", "[]", json.dumps({"review": {**saved, "reviewed_commit": "0" * 40}}),
                         json.dumps({"review": {**saved, "scope": "pilot"}})):
            with self.subTest(contents=contents):
                path.write_text(contents, encoding="utf-8")
                self.assertIsNone(self.report()["recorded_technical_review"])

    def test_multiple_mismatches_remain_visible(self):
        self.replace("examples/integers.sal", "i32 = 10", "i32 = 11")
        self.replace("tests/prototype/cases/unit.sal", "fn main()", "\nfn main()")
        report = self.report(code=1)
        failed = {case["id"] for case in report["cases"] if case["status"] == "failed"}
        self.assertEqual(failed, {"integer-context", "unit"})
        self.assertEqual({row["id"] for row in report["hazards"] if row["status"] == "failed"},
                         {"HZ-P0-01", "HZ-P0-04"})

    def test_one_hazard_runs_its_distinct_cases_and_exposes_the_observations(self):
        rep = self.report("--hazard", "HZ-P0-06")
        row, = rep["hazards"]
        self.assertEqual((rep["mode"], row["id"], row["status"]), ("hazard", "HZ-P0-06", "passed"))
        cases = {case["id"]: case for case in rep["cases"]}
        self.assertEqual(set(cases), {"drop-normal", "unwind-assert", "panic-cleanup"})
        self.assertEqual(len(rep["cases"]), len(cases))
        combined = next(obs for obs in cases["panic-cleanup"]["observations"] if obs["phase"] == "combined")
        self.assertEqual(combined["stdout"].splitlines(), [
            "begin", "audit:worker", "audit:caller", "tests/run/p0-panic-cleanup.sal:10:5: [E_RUNTIME] assertion failed"])
        self.assertEqual((combined["returncode"], row["fixtures"]), (1, ["tests/run/p0-panic-cleanup.sal"]))

    def test_design_only_hazard_and_failed_build_never_claim_an_observation(self):
        (self.compiler / "Makefile").write_text("all:\n\t@false\n", encoding="utf-8")
        target = "`case:integer-unit-loss`, `tests/ui/p0-integer-unit.sal`"
        path = "`tests/ui/p0-integer-unit.sal`"
        self.replace("spec/p0-hazards.md", target, path)
        for selected, count in (("HZ-P0-12", 1), ("HZ-P0-14", 0)):
            rep = self.report("--hazard", selected, status="design_only")
            self.assertEqual((rep["cases"], rep["stages"], rep["hazards"][0]["status"]), ([], [], "design_only"))
            self.assertEqual(rep["hazard_syntax"]["passed"], count)
        rep = self.report("--hazard", "HZ-P0-06", code=2)
        self.assertEqual((rep["cases"], rep["hazards"][0]["status"]), ([], "not_run"))
        self.replace("spec/p0-hazards.md", path, target)
        self.assertEqual(self.report("--full", "--hazard", "HZ-P0-12", code=2)["stages"][0]["id"], "build")
        for selected in ("HZ-P0-999", ""):
            self.assertEqual(self.report("--hazard", selected, code=2)["stages"][0]["id"], "hazard-links")

    def test_invalid_hazard_links_are_reported_at_the_source_before_running_cases(self):
        path = self.project / "spec/p0-hazards.md"
        text = path.read_text(encoding="utf-8")
        for before, after in (("`CL-03`", "`CL-999`"), ("`case:mutable-unit`", "`case:missing`"),
                              ("`case:unit-fixed`", "`case:unit`"), ("| HZ-P0-02 |", "| HZ-P0-01 |"),
                              ("\n| HZ-P0-10 |", "\n\n| HZ-P0-10 |"),
                              ("`tests/ui/p0-integer-unit.sal`", "`tests/ui/missing.sal`"),
                              ("`tests/ui/p0-integer-unit.sal`", "`tests/ui/../../examples/arrays.sal`"),
                              ("`CL-03`, `case:unit`", "`case:unit`")):
            with self.subTest(after=after):
                self.assertIn(before, text)
                path.write_text(text.replace(before, after, 1), encoding="utf-8")
                rep = self.report(code=2)
                self.assertEqual((rep["cases"], rep["stages"][0]["id"]), ([], "hazard-links"))
                self.assertRegex(rep["stages"][0]["detail"], r"spec/p0-hazards\.md:\d+")

    def test_hazard_fixture_grammar_reports_the_original_position(self):
        fixture = self.project / "tests/run/p0-optional-chain.sal"
        fixture.write_text("module typo;\nfn main() { let x = ; }\n", encoding="utf-8")
        rep = self.report("--hazard", "HZ-P0-13", code=2)
        self.assertEqual((rep["hazard_syntax"]["checked"], rep["hazard_syntax"]["passed"]), (1, 0))
        self.assertIn("tests/run/p0-optional-chain.sal:2:21:", rep["stages"][0]["detail"])

    def test_examples_in_prose_do_not_define_hazards_but_a_detached_table_row_is_an_error(self):
        path = self.project / "spec/p0-hazards.md"
        text = path.read_text(encoding="utf-8")
        row = next(line for line in text.splitlines() if line.startswith("| HZ-P0-01 |"))
        samples = f"\n```text\n{row}\n```\n\n<!--\n{row}\n-->\n"
        path.write_text(text + samples, encoding="utf-8")
        self.report("--hazard", "HZ-P0-14", status="design_only")
        path.write_text(text + samples + f"\n| Notes | Ref |\n|---|---|\n{row}\n", encoding="utf-8")
        error = self.report(code=2)["stages"][0]
        self.assertIn("outside the matrix", error["detail"])

    def test_ambiguous_claims_and_blank_or_outside_fixtures_identify_the_broken_link(self):
        registry = self.project / "spec/claims.md"
        original = registry.read_text(encoding="utf-8")
        row = next(line for line in original.splitlines() if line.startswith("| CL-03 |"))
        registry.write_text(original.replace(row, row + "\n" + row), encoding="utf-8")
        self.assertRegex(self.report(code=2)["stages"][0]["detail"], r"spec/claims\.md:\d+")
        registry.write_text(original, encoding="utf-8")
        fixture = self.project / "tests/run/p0-nan-min-max.sal"
        fixture.write_text("   \n", encoding="utf-8")
        self.assertIn(fixture.name, self.report(code=2)["stages"][0]["detail"])
        fixture.unlink()
        outside = self.caller / "other.sal"
        outside.write_text("module other; fn main() {}", encoding="utf-8")
        fixture.symlink_to(outside)
        self.assertIn(fixture.name, self.report(code=2)["stages"][0]["detail"])

    def test_passing_another_case_cannot_mark_a_planned_fixture_as_executed(self):
        self.replace("spec/p0-hazards.md", "`case:integer-unit-loss`, `tests/ui/p0-integer-unit.sal`",
                     "`tests/ui/p0-integer-unit.sal`, `case:integer-context`")
        rep = self.report("--hazard", "HZ-P0-12", status="partial")
        row, = rep["hazards"]
        self.assertEqual(row["planned_fixtures"], ["tests/ui/p0-integer-unit.sal"])
        self.assertEqual((row["status"], rep["cases"][0]["status"]), ("partial", "passed"))

    def test_order_and_protected_output_are_checked(self):
        self.binary.unlink()
        self.binary.write_text(
            "#!/usr/bin/env python3\nimport os, subprocess, sys\nfrom pathlib import Path\n"
            f"exe = {str(REAL_BINARY)!r}\ncmd, path = sys.argv[1], sys.argv[-1]\n"
            "if Path(path).name in ('div-zero.sal', 'drop-normal.sal') and cmd == 'run':\n"
            "    r = subprocess.run([exe, cmd, path], capture_output=True)\n"
            "    os.write(2, r.stderr)\n    os.write(1, r.stdout)\n    sys.exit(r.returncode)\n"
            "if Path(path).name == 'phi.sal' and 'cases' in Path(path).parts:\n"
            "    r = subprocess.run([exe, cmd, path], capture_output=True)\n"
            "    os.write(2, r.stderr.rstrip(b'\\n') + b' SYNTHETIC-ID\\n')\n    sys.exit(r.returncode)\n"
            "if Path(path).name == 'unit.sal' and 'cases' in Path(path).parts:\n"
            "    r = subprocess.run([exe, cmd, path], capture_output=True)\n"
            "    os.write(2, r.stderr.replace(b': [E_UNIT]', b': error: [E_UNIT]'))\n"
            "    sys.exit(r.returncode)\n"
            "os.execv(exe, [exe, *sys.argv[1:]])\n", encoding="utf-8",
        )
        self.binary.chmod(0o755)
        result = self.report(code=1)
        failed = {case["id"] for case in result["cases"] if case["status"] == "failed"}
        self.assertEqual(failed, {"unit", "phi", "div-zero", "drop-normal"})
        self.assertNotIn("SYNTHETIC-ID", json.dumps(result))

    def test_missing_input_and_failed_build_cannot_pass(self):
        (self.project / SOURCES[0]).unlink()
        self.report(code=2)
        (self.compiler / "Makefile").write_text("all:\n\t@exit 1\n", encoding="utf-8")
        result = self.report(code=2)
        self.assertTrue(any(s["id"] == "build" and s["status"] == "error" for s in result["stages"]))

    def test_same_output_does_not_hide_the_wrong_channel_schedule(self):
        self.binary.unlink()
        self.binary.write_text(
            "#!/usr/bin/env python3\nimport os, sys\n"
            f"exe = {str(REAL_BINARY)!r}\n"
            "args = [('receiver-first' if a == 'sender-first' else a) for a in sys.argv[1:]]\n"
            "os.execv(exe, [exe, *args])\n", encoding="utf-8")
        self.binary.chmod(0o755)
        report = self.report(code=1)
        failed = [case for case in report["cases"] if case["status"] == "failed"]
        self.assertEqual([case["id"] for case in failed], ["channel-ready"])
        trace = next(obs for obs in failed[0]["observations"] if obs["phase"] == "task-trace")
        self.assertEqual((trace["returncode"], trace["stdout"]), (0, "7\n"))
        self.assertIn("await-suspend", failed[0]["detail"])

    def test_missing_final_clock_advance_fails_even_with_correct_effects(self):
        self.replace("examples/timeout.sal", "    time::sleep_until(5).await;\n}",
                     "    time::sleep_until(4).await;\n}")
        report = self.report(code=1)
        failed = [case for case in report["cases"] if case["status"] == "failed"]
        self.assertEqual([case["id"] for case in failed], ["timeout-cancel"])
        result = next(obs for obs in failed[0]["observations"] if obs["phase"] == "combined")
        self.assertEqual((result["returncode"], result["stdout"]), (0, "audit:drop-child\ntimeout\n"))
        self.assertIn("clock tick=4", failed[0]["detail"])

    def test_job_start_order_is_checked_when_results_are_identical(self):
        self.replace("examples/cpu_jobs.sal",
                     "tile_total([10, 20, 30, 40]), task::Priority::High",
                     "tile_total([10, 20, 30, 40]), task::Priority::Low")
        report = self.report(code=1)
        failed = [case for case in report["cases"] if case["status"] == "failed"]
        self.assertEqual([case["id"] for case in failed], ["scoped-cpu-jobs"])
        trace = next(obs for obs in failed[0]["observations"] if obs["phase"] == "task-trace")
        self.assertEqual((trace["returncode"], trace["stdout"]), (0, "tiles 10, 100, adjusted 115\n"))
        self.assertIn("task=3 job-start priority=Low", failed[0]["detail"])

    def test_window_limit_is_checked_even_if_all_results_arrive_in_order(self):
        self.replace("examples/windowed_jobs.sal", "let window: i32 = 8;", "let window: i32 = 9;")
        report = self.report(code=1)
        failed = [case for case in report["cases"] if case["status"] == "failed"]
        self.assertEqual([case["id"] for case in failed], ["windowed-cpu-jobs"])
        trace = next(obs for obs in failed[0]["observations"] if obs["phase"] == "task-trace")
        self.assertEqual(trace["stdout"], "3\n2\n" * 4 + "5\n")
        self.assertIn("이벤트 순서", failed[0]["detail"])

    # 같은 스케줄·감사 기록을 갖는 오답을 넣어 검수기가 원자적 읽기의 최종 반환값까지 확인하는지 검사한다.
    def test_incorrect_atomic_return_fails_with_the_same_trace_and_no_effects(self):
        self.replace("examples/atomic.sal", "    result.recv().await\n", "    result.recv().await + 1\n")
        report = self.report(code=1)
        failed = [case for case in report["cases"] if case["status"] == "failed"]
        self.assertEqual({case["id"] for case in failed}, {"atomic-before", "atomic-after"})
        for case in failed:
            self.assertIn("main 반환값", case["detail"])
            self.assertNotIn("이벤트 순서", case["detail"])

    def test_stale_repair_is_reported(self):
        self.replace("tests/prototype/cases/phi.sal", 'log::info(f"patient {id}");',
                     'log::info(f"record {id}");')
        self.report(code=2)

    def test_full_propagates_failure_from_a_regression_command(self):
        cli = self.project / "tests/prototype/test_cli.py"
        cli.write_text('print("intentional regression")\nraise SystemExit(1)\n', encoding="utf-8")
        result = self.report("--full", code=1)
        self.assertEqual(result["mode"], "full")
        self.assertEqual([(s["id"], s["status"]) for s in result["stages"]],
                         [("build", "passed"), ("cli", "failed")])
        self.assertIn("intentional regression", result["stages"][-1]["detail"])

    # 일부 진행 출력에서 성공 개수를 잘못 추정하지 않도록 시험기가 최종 집계한 수를 사용한다.
    def test_suite_count_uses_the_complete_runner_summary(self):
        cli = self.project / "tests/prototype/test_cli.py"
        cli.write_text('print("Ran 8 unrelated commands")\n', encoding="utf-8")
        last = self.report("--full", code=2)["stages"][-1]
        self.assertEqual((last["id"], last["status"]), ("cli", "error"))

        cli.write_text("import atexit, sys, unittest\n"
                       "atexit.register(lambda: print('x' * 5000))\n"
                       "class Count(unittest.TestCase):\n"
                       "    def test_one(self): pass\n"
                       "unittest.main(argv=[sys.argv[0]])\n", encoding="utf-8")
        stages = self.report("--full", code=2)["stages"]
        self.assertEqual(stages[1], {"id": "cli", "status": "passed", "tests": 1, "skipped": 0})
        self.assertEqual((stages[2]["id"], stages[2]["status"]), ("frontend-golden", "error"))

    def test_skipped_tests_are_counted_per_stage(self):
        # 품질 지표의 단계별 건너뜀(tools/quality.py)이 읽는 값이다. 건너뜀이 있는 통과·실패 단계에서 마지막 요약 줄의
        # skipped=N을 세고, 다른 숫자(expected failures 등)를 건너뜀으로 읽지 않는지 본다.
        cli = self.project / "tests/prototype/test_cli.py"
        body = ("import sys, unittest\n"
                "class Count(unittest.TestCase):\n"
                "    def test_one(self): pass\n"
                "    @unittest.skip('도구 없음')\n"
                "    def test_two(self): pass\n"
                "    @unittest.skip('원본 없음')\n"
                "    def test_three(self): pass\n"
                "    @unittest.expectedFailure\n"
                "    def test_four(self): self.fail()\n")
        cli.write_text(body + "unittest.main(argv=[sys.argv[0]])\n", encoding="utf-8")
        stages = self.report("--full", code=2)["stages"]
        self.assertEqual(stages[1], {"id": "cli", "status": "passed", "tests": 4, "skipped": 2})
        cli.write_text(body + "    def test_five(self): self.fail()\nunittest.main(argv=[sys.argv[0]])\n", encoding="utf-8")
        stages = self.report("--full", code=1)["stages"]
        self.assertEqual((stages[1]["status"], stages[1]["skipped"]), ("failed", 2))

    def stub_full_mode(self, suite):
        """--full의 Python 단계를 모두 suite 하나로 바꾸고, 문서 검사와 Makefile을 대역으로 둔다. make·ln만 든 명령
        디렉터리를 돌려준다(cargo가 없어 rust 단계에서 멈춘다)."""
        for name in ("tests/prototype/test_cli.py", "tests/prototype/test_frontend_golden.py",
                     "tests/prototype/test_diagnostics_catalog.py", "tests/prototype/test_cli_contract.py",
                     "tests/prototype/test_examples.py", "tests/unit/test_frontend.py",
                     "tests/doc/test_doccheck.py", "tests/doc/test_design_syntax.py",
                     "tests/doc/test_guide_examples.py", "tests/doc/test_compiler_examples.py",
                     "tests/m1/test_unit_oracle.py", "tests/m1/test_hl7_corpus.py", "tests/m1/test_hl7_dictionary.py",
                     "tests/m1/test_fhir_corpus.py", "tests/m1/test_dicom_corpus.py",
                     "tests/m1/test_dicom_dictionary.py", "tests/m1/test_ucum_dictionary.py",
                     "tests/m1/test_hu_oracle.py", "tests/m1/test_seed_catalog.py",
                     "tests/m2/test_equivalence.py", "tests/g2/test_coverage.py", "tests/g2/test_prototype.py",
                     "tests/g2/test_engines.py", "tests/g2/test_engine_parity.py",
                     "tests/claims/test_claims.py", "tests/claims/test_claims_harness.py",
                     "tests/prototype/test_g1_comparison.py", "tests/verify/test_suite_registry.py",
                     "tests/verify/test_coverage_tool.py", "tests/verify/test_mutate_tool.py",
                     "tests/acceptance/test_acceptance.py", "tests/verify/test_acceptance_tool.py",
                     "tests/verify/test_quality_tool.py"):
            path = self.project / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(suite, encoding="utf-8")
        doccheck = self.project / "tools/doccheck/check.py"
        doccheck.parent.mkdir(exist_ok=True)
        doccheck.write_text('print("ok")\n', encoding="utf-8")
        (self.compiler / "Makefile").write_text(
            'all:\n\t@test -x "$(BUILD_DIR)/salus" || ln -s "$(CURDIR)/build/salus" "$(BUILD_DIR)/salus"\n'
            'sanitized-runtime:\n\t@:\n',
            encoding="utf-8",
        )
        commands = self.caller / "commands"
        commands.mkdir()
        for tool in ("make", "ln"):
            (commands / tool).symlink_to(shutil.which(tool))
        return commands

    def test_missing_rust_stops_full_mode_after_python_and_sanitizer(self):
        # 테스트가 하나뿐인 실제 Python 스위트로 오케스트레이션을 적은 비용으로 실행해 본다.
        commands = self.stub_full_mode("import sys, unittest\nclass Sample(unittest.TestCase):\n"
                                       "    def test_one(self): self.assertTrue(True)\n"
                                       "unittest.main(argv=[sys.argv[0]])\n")
        env = dict(os.environ, PATH=str(commands), SALUS_CLANGXX=str(commands / "clang++"))
        missing = self.report("--full", code=2, env=env)["stages"][-1]
        self.assertEqual((missing["id"], missing["status"]), ("diagnostics", "error"))
        self.assertIn("clang++", missing["detail"])
        (commands / "clang++").symlink_to(shutil.which("true"))
        result = self.report("--full", code=2, env=env)
        stages = result["stages"]
        self.assertEqual((stages[-1]["id"], stages[-1]["status"]), ("rust", "error"))
        self.assertIn("cargo", stages[-1]["detail"])
        self.assertTrue(all(s["status"] == "passed" for s in stages[:-1]))
        # 단계를 더하고 위 시험 대역을 빠뜨리거나, 등록을 빠뜨리면 이 목록이 달라진다.
        self.assertEqual([s["id"] for s in stages], [
            "build", "cli", "frontend-golden", "diagnostics", "cli-contract", "examples", "frontend-unit",
            "doccheck", "doc-tests", "design-syntax", "guide-examples", "compiler-examples", "m1",
            "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus", "m1-dicom-corpus", "m1-dicom-dictionary",
            "m1-ucum-dictionary", "m1-hu-oracle", "m1-seed-catalog", "m2", "g2-audit", "g2-prototype",
            "g2-engines", "g2-parity", "claims", "acceptance", "claims-harness", "g1-comparison", "suite-registry",
            "coverage-tool", "mutate-tool", "acceptance-tool", "quality-tool",
            "sanitizer-build", "sanitizer-cli", "sanitizer-diagnostics", "sanitizer-frontend",
            "sanitizer-engines", "rust"])
        self.assertEqual(list(self.compiler.glob("build-verify-*")), [])

    def stub_remaining_stages(self, suite):
        """rust 뒤 Python 단계의 시험 파일도 suite로 바꾼다. 빠짐을 선언한 실행이 끝까지 가는지 볼 때 쓴다."""
        for name in ("tests/m2/test_rehearsal.py", "tests/m2/test_salus.py", "tests/m2/test_network.py",
                     "tests/m2/test_restart.py", "tests/prototype/test_comparison.py", "tests/prototype/test_pilot.py",
                     "tests/prototype/test_ai_authoring.py", "tests/verify/test_verify.py"):
            path = self.project / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(suite, encoding="utf-8")

    SAMPLE = ("import sys, unittest\nclass Sample(unittest.TestCase):\n"
              "    def test_one(self): self.assertTrue(True)\n"
              "unittest.main(argv=[sys.argv[0]])\n")
    # 이 대역 환경(PATH에 make·ln·가짜 clang++만 있다)에서 없음을 선언한 도구가 필요한 단계다. 의존 관계가 아니라
    # 단계마다 자기 도구가 없어서 빠진다(M2·comparison·pilot은 rust 단계의 산출물을 쓰지 않고 직접 빌드한다).
    UNAVAILABLE = ["rust", "m2-live", "m2-salus", "m2-network", "m2-restart", "comparison", "pilot",
                   "editor-lint", "debug-adapter", "test-explorer", "editor-modules"]

    def test_declared_missing_tools_mark_stages_unavailable_and_the_run_continues(self):
        # 선언 없이는 rust에서 오류(2)로 멈추는 같은 환경(위 시험)에서, cargo·rustc·node의 없음을 사유와 함께 선언하면
        # 그 도구가 필요한 단계만 빠지고 뒤의 ai-authoring·verify-tests까지 돈다. 빠진 단계를 통과로 세는 구현(상태
        # passed, 목록 없음)이나 빠짐 뒤에 멈추는 구현을 구별한다.
        commands = self.stub_full_mode(self.SAMPLE)
        self.stub_remaining_stages(self.SAMPLE)
        (commands / "clang++").symlink_to(shutil.which("true"))
        env = dict(os.environ, PATH=str(commands), SALUS_CLANGXX=str(commands / "clang++"))
        declare = ["--full", "--allow-missing-tool", "cargo=이 기계에 Rust 도구 체인이 없다",
                   "--allow-missing-tool", "rustc=이 기계에 Rust 도구 체인이 없다",
                   "--allow-missing-tool", "node=대역 PATH에 Node.js가 없다"]
        result = self.report(*declare, code=0, env=env, status="incomplete")
        stages = {s["id"]: s for s in result["stages"]}
        self.assertEqual([s["id"] for s in result["stages"] if s["status"] == "unavailable"], self.UNAVAILABLE)
        self.assertEqual([s["id"] for s in result["unavailable_stages"]], self.UNAVAILABLE)
        self.assertTrue(all(s["status"] == "passed" for s in result["stages"] if s["id"] not in self.UNAVAILABLE))
        self.assertEqual(result["stages"][-1]["id"], "verify-tests")
        self.assertEqual(stages["rust"]["missing_tools"], ["cargo", "rustc"])
        self.assertEqual(stages["rust"]["reason"], "cargo 없음: 이 기계에 Rust 도구 체인이 없다; "
                                                   "rustc 없음: 이 기계에 Rust 도구 체인이 없다")
        self.assertEqual(stages["m2-live"]["missing_tools"], ["rustc"])
        self.assertNotIn("tests", stages["rust"])
        self.assertEqual(result["declared_missing_tools"], [
            {"tool": "cargo", "reason": "이 기계에 Rust 도구 체인이 없다"},
            {"tool": "rustc", "reason": "이 기계에 Rust 도구 체인이 없다"},
            {"tool": "node", "reason": "대역 PATH에 Node.js가 없다"}])
        # node를 선언하지 않으면 Rust 단계는 빠지고, 선언하지 않은 도구가 없는 첫 단계(editor-lint)에서 지금처럼 멈춘다.
        partial = self.report(*declare[:-2], code=2, env=env)
        self.assertEqual((partial["stages"][-1]["id"], partial["stages"][-1]["status"]), ("editor-lint", "error"))
        self.assertIn("Node.js", partial["stages"][-1]["detail"])
        # cargo만 선언하고 rustc를 빠뜨리면 rust 단계는 빠지지 않고 오류다(선언하지 않은 도구를 함께 빼지 않는다).
        half = self.report("--full", "--allow-missing-tool", "cargo=없음", code=2, env=env)
        self.assertEqual((half["stages"][-1]["id"], half["stages"][-1]["status"]), ("rust", "error"))
        self.assertIn("rustc", half["stages"][-1]["detail"])
        self.assertEqual(half["unavailable_stages"], [])

    def test_missing_tool_declarations_need_a_reason_an_absent_tool_and_full_mode(self):
        # 사유 없는 선언, 단계가 요구하지 않는 도구, 두 번 선언, 이 환경에 실제로 있는 도구(가짜 cargo를 PATH에 둔다),
        # --full 없는 선언은 아무것도 빌드·실행하지 않고 종료 코드 2다. 있는 도구를 빼는 요청을 받는 구현은 도구가 있는
        # 환경에서 rust 단계를 피하는 데 쓰일 수 있다.
        commands = self.stub_full_mode(self.SAMPLE)
        (commands / "cargo").symlink_to(shutil.which("true"))
        env = dict(os.environ, PATH=str(commands))
        for args, message in ((["--full", "--allow-missing-tool", "rustc"], "사유가 필요하다"),
                              (["--full", "--allow-missing-tool", "rustc=  "], "사유가 필요하다"),
                              (["--full", "--allow-missing-tool", "gcc=없음"], "어느 단계도 요구하지 않는"),
                              (["--full", "--allow-missing-tool", "rustc=a", "--allow-missing-tool", "rustc=b"], "두 번"),
                              (["--full", "--allow-missing-tool", "cargo=없다고 주장"], "이 환경에 있다"),
                              (["--allow-missing-tool", "rustc=없음"], "--full과 함께만")):
            with self.subTest(args=args):
                rep = self.report(*args, code=2, env=env)
                self.assertEqual([s["id"] for s in rep["stages"]], ["missing-tools"])
                self.assertIn(message, rep["stages"][0]["detail"])
                self.assertEqual((rep["cases"], rep["unavailable_stages"]), ([], []))

    def test_relative_clang_path_is_anchored_to_the_caller_directory(self):
        # 도구 사전 검사는 호출자의 작업 디렉터리에서 하고 단계는 저장소 루트에서 실행한다. 경로 구분자가 든 상대
        # SALUS_CLANGXX는 시작할 때 호출자 기준 절대 경로로 바뀌어 단계에 넘어가고, 구분자가 없는 이름은 PATH에서 찾도록
        # 그대로 넘어간다. 대역 스위트가 단계마다 자기 환경의 값을 기대값과 정확히 대조한다.
        commands = self.stub_full_mode("import os, sys, unittest\nclass Tool(unittest.TestCase):\n"
                                       "    def test_tool(self):\n"
                                       "        self.assertEqual(os.environ.get('SALUS_CLANGXX'), os.environ['EXPECT_CLANGXX'])\n"
                                       "unittest.main(argv=[sys.argv[0]])\n")
        (commands / "clang++").symlink_to(shutil.which("true"))
        # 자식의 os.getcwd()는 심볼릭 링크를 푼 경로다(macOS의 /var → /private/var).
        anchored = os.path.join(os.path.realpath(self.caller), "commands/clang++")
        for given, seen in (("commands/clang++", anchored), ("clang++", "clang++")):
            with self.subTest(given):
                env = dict(os.environ, PATH=str(commands), SALUS_CLANGXX=given, EXPECT_CLANGXX=seen)
                stages = self.report("--full", code=2, env=env)["stages"]
                self.assertEqual([(s["id"], s["status"]) for s in stages if s["status"] != "passed"], [("rust", "error")])
                self.assertIn(("sanitizer-engines", "passed"), [(s["id"], s["status"]) for s in stages])

    def test_full_mode_registers_every_stage_in_order(self):
        # 위 시험은 Rust가 없어 rust 단계에서 멈추므로 그 뒤(m2-live부터 verify-tests까지)의 등록 누락을 보지 못한다.
        # 단계를 실행하지 않고 격리된 체크아웃의 full_stages()가 내는 ID 전체를 한 번 대조한다. 첫 build 단계는
        # 호출자가 따로 실행하므로 이 목록에 없다.
        probe = ("import json, runpy, sys\nfrom pathlib import Path\n"
                 "module = runpy.run_path(sys.argv[1])\n"
                 "stages = [stage[0] for stage in module['full_stages'](Path('salus'))]\n"
                 "print(json.dumps([stages, sorted(module['STAGE_TOOLS']), sorted(module['STAGE_PREREQUISITES']),\n"
                 "                  sorted({p for ps in module['STAGE_PREREQUISITES'].values() for p in ps})]))\n")
        run = subprocess.run([sys.executable, "-IB", "-c", probe, str(self.script)], cwd=self.caller,
                             capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        stages, tool_keys, dependents, prerequisites = json.loads(run.stdout)
        # 필요 도구·선행 단계 표의 이름이 단계 이름과 어긋나면(오타, 이름을 바꾼 단계) 그 단계의 사전 검사와 빠짐 전파가
        # 조용히 사라진다.
        self.assertEqual([name for name in tool_keys + dependents + prerequisites if name not in stages], [])
        self.assertEqual(stages, [
            "cli", "frontend-golden", "diagnostics", "cli-contract", "examples", "frontend-unit",
            "doccheck", "doc-tests", "design-syntax", "guide-examples", "compiler-examples", "m1",
            "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus", "m1-dicom-corpus", "m1-dicom-dictionary",
            "m1-ucum-dictionary", "m1-hu-oracle", "m1-seed-catalog", "m2", "g2-audit", "g2-prototype",
            "g2-engines", "g2-parity", "claims", "acceptance", "claims-harness", "g1-comparison", "suite-registry",
            "coverage-tool", "mutate-tool", "acceptance-tool", "quality-tool",
            "sanitizer-build", "sanitizer-cli", "sanitizer-diagnostics", "sanitizer-frontend",
            "sanitizer-engines", "rust", "m2-live", "m2-salus", "m2-network", "m2-restart", "comparison", "pilot",
            "ai-authoring", "editor-lint", "debug-adapter", "test-explorer", "editor-modules", "verify-tests"])
        self.assertEqual(list(self.compiler.glob("build-verify-*")), [], "새니타이저 빌드 디렉터리를 정리하지 않았다")


def load_verify():
    spec = importlib.util.spec_from_file_location("salus_verify_for_test", ROOT / "tools/verify.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class StageSelection(unittest.TestCase):
    """가짜 단계와 가짜 도구 탐지로 run_stages의 빠짐·선행 단계·멈춤 규칙을 본다. 실제 단계 목록에서 선행 단계를 가진
    것은 새니타이저 빌드뿐이고 그 빌드에는 선언으로 뺄 도구가 없어서, 빠짐의 전파는 이렇게만 실행된다."""

    def setUp(self):
        self.verify = load_verify()
        self.verify.STAGE_TOOLS = {"needs-fake": ("fake-tool",), "needs-two": ("fake-tool", "other-tool"),
                                   "needs-present": ("present-tool",)}
        self.verify.STAGE_PREREQUISITES = {"uses-output": ("needs-fake",)}
        self.verify.TOOL_GUIDANCE = {"fake-tool": "가짜 도구 안내", "other-tool": "다른 도구 안내"}
        self.verify.tool_present = lambda tool: tool == "present-tool"
        self.ran = []

    def runner(self, sid, kind, cmd, binary):
        # run_stage처럼 필요한 도구가 없으면 오류, 이름이 fails면 실패다.
        self.ran.append(sid)
        if not all(self.verify.tool_present(tool) for tool in self.verify.STAGE_TOOLS.get(sid, ())):
            return {"id": sid, "status": "error", "detail": "도구 없음"}
        return {"id": sid, "status": "failed" if sid == "fails" else "passed"}

    def run_ids(self, ids, declared):
        stages = self.verify.run_stages([(sid, "unittest", [], None) for sid in ids], declared, lambda message: None,
                                        runner=self.runner)
        return [(s["id"], s["status"]) for s in stages], {s["id"]: s for s in stages}

    def test_unavailable_stage_propagates_to_its_dependents_only(self):
        # 빠진 단계의 산출물을 쓰는 단계는 실행하지 않고 "선행 단계 없음"으로 빠진다. 의존하지 않는 단계는 실행하고, 빠짐
        # 뒤에도 멈추지 않으며, 그 뒤의 실패에서는 지금처럼 멈춘다.
        order, by_id = self.run_ids(["needs-fake", "uses-output", "needs-present", "independent", "fails", "after"],
                                    {"fake-tool": "가짜 도구가 없다"})
        self.assertEqual(order, [("needs-fake", "unavailable"), ("uses-output", "unavailable"),
                                 ("needs-present", "passed"), ("independent", "passed"), ("fails", "failed")])
        self.assertEqual(self.ran, ["needs-present", "independent", "fails"])
        self.assertEqual(by_id["needs-fake"]["reason"], "fake-tool 없음: 가짜 도구가 없다")
        self.assertEqual((by_id["uses-output"]["requires"], by_id["uses-output"]["reason"]),
                         (["needs-fake"], "선행 단계 없음: needs-fake"))

    def test_undeclared_or_partly_declared_missing_tools_still_stop_the_run(self):
        # 선언이 없으면 runner(실제로는 run_stage의 도구 사전 검사)가 지금처럼 오류를 낸다. 필요한 도구 둘 가운데 하나만
        # 선언하면 빠짐이 아니라 오류이고, 선언하지 않은 도구를 이름으로 알린다.
        order, _ = self.run_ids(["needs-fake", "after"], {})
        self.assertEqual((order, self.ran), ([("needs-fake", "error")], ["needs-fake"]))
        order, by_id = self.run_ids(["needs-two", "after"], {"fake-tool": "없음"})
        self.assertEqual(order, [("needs-two", "error")])
        self.assertIn("other-tool", by_id["needs-two"]["detail"])

    def test_console_names_unavailable_stages_on_the_last_line(self):
        # 종료 코드 0인 부분 실행이 사람용 출력에서 전체 통과처럼 보이지 않아야 한다.
        rep = {"mode": "full", "status": "incomplete", "git_head": None, "cases": [], "hazards": [],
               "recorded_technical_review": None,
               "stages": [{"id": "rust", "status": "unavailable", "detail": "실행하지 않음 · cargo 없음: 사유"}],
               "unavailable_stages": [{"id": "rust", "reason": "cargo 없음: 사유"}]}
        out = io.StringIO()
        with redirect_stdout(out):
            self.verify.print_console(rep, 0)
        lines = out.getvalue().splitlines()
        self.assertIn("빠짐  rust", lines)
        self.assertIn("자동 검증 통과(빠진 단계 있음)", out.getvalue())
        self.assertTrue(lines[-1].startswith("부분 실행 · 빠진 단계 1개(rust)"), lines[-1])


if __name__ == "__main__":
    unittest.main()
