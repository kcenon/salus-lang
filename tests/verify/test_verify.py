"""격리된 픽스처 체크아웃 밖에서 사용자 검증 진입점을 실행한다."""
import contextlib
from contextlib import redirect_stdout
import importlib.util
import io
import json
import os
import re
import runpy
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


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


def untimed(stages):
    """단계 결과에서 걸린 시간(seconds)을 뺀다. 값이 실행마다 달라 사전 전체를 대조할 때 쓴다."""
    return [{key: value for key, value in stage.items() if key != "seconds"} for stage in stages]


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
        for directory in ("tests/ui", "tests/run", "stdlib"):
            shutil.copytree(ROOT / directory, self.project / directory)
        # These fixtures stop before the editor stages and have no installed npm packages.
        (self.caller / "node").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        (self.caller / "node").chmod(0o755)
        self.compiler = self.project / "compiler/prototype"
        self.binary = self.compiler / "build/salus"
        self.binary.parent.mkdir(parents=True)
        self.binary.symlink_to(REAL_BINARY)
        rt_archive = REAL_BINARY.parent / "libsalus_rt.a"
        if rt_archive.is_file():
            (self.binary.parent / "libsalus_rt.a").symlink_to(rt_archive)
        (self.compiler / "Makefile").write_text("all:\n\t@:\n", encoding="utf-8")

    def report(self, *args, code=0, env=None, status=None):
        # 격리된 대역의 사전 검사에는 실제 Clang이 필요 없다. --hazard(3엔진)와 도구 탐지 시험만 실제 Clang/환경을 쓴다.
        if env is None:
            env = dict(os.environ, PATH=str(self.caller) + os.pathsep + os.environ["PATH"])
            if "--hazard" not in args:
                env["SALUS_CLANGXX"] = sys.executable
        run = subprocess.run([sys.executable, "-IB", str(self.script), "--json", *args],
                             cwd=self.caller, capture_output=True, text=True, env=env,
                             timeout=60 if "--hazard" in args else 30)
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

    def test_missing_editor_dependencies_stop_full_verification_before_the_build(self):
        node = self.caller / "node"
        node.write_text("#!/bin/sh\necho 'npm --prefix editors/vscode ci --ignore-scripts' >&2\nexit 2\n",
                        encoding="utf-8")
        node.chmod(0o755)
        env = dict(os.environ, PATH=str(self.caller) + os.pathsep + os.environ["PATH"], SALUS_CLANGXX=sys.executable)
        report = self.report("--full", code=2, env=env)
        self.assertEqual(report["cases"], [])
        self.assertEqual([s["id"] for s in report["stages"]], ["editor-dependencies"])
        self.assertIn("npm --prefix editors/vscode ci", report["stages"][0]["detail"])
        self.assertEqual(self.report(env=env)["status"], "passed")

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
                    "local-modules", "hl7-required-fields-ack", "order-version-effects", "hl7-lenient-profile",
                    "units-display-entry", "net-bounded-timeouts", "idempotent-archive", "audit-fail-closed", "journal-restart", "correction-task-lock", "archive-coercion", "literal-range", "div-zero", "overflow-add",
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
        self.assertEqual(rows["HZ-P0-14"]["cases"], ["units-display-entry"])
        self.assertEqual(rows["HZ-P0-14"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-15"]["cases"], ["audit-fail-closed"])
        self.assertEqual(rows["HZ-P0-15"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-16"]["cases"], ["net-bounded-timeouts"])
        self.assertEqual(rows["HZ-P0-16"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-17"]["cases"], ["hl7-required-fields-ack"])
        self.assertEqual(rows["HZ-P0-17"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-18"]["cases"], ["journal-restart"])
        self.assertEqual(rows["HZ-P0-18"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-19"]["cases"], ["order-version-effects"])
        self.assertEqual(rows["HZ-P0-19"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-20"]["cases"], ["hl7-lenient-profile"])
        self.assertEqual(rows["HZ-P0-20"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-21"]["cases"], ["idempotent-archive"])
        self.assertEqual(rows["HZ-P0-21"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-22"]["cases"], ["correction-task-lock"])
        self.assertEqual(rows["HZ-P0-22"]["planned_fixtures"], [])
        self.assertEqual(rows["HZ-P0-23"]["cases"], ["archive-coercion"])
        self.assertEqual(rows["HZ-P0-23"]["planned_fixtures"], [])
        self.assertTrue(all(row["status"] == ("passed" if row["cases"] else "design_only") for row in rows.values()))
        fixtures = {path for row in rows.values() for path in row["fixtures"]}
        self.assertEqual({item["path"] for item in result["hazard_syntax"]["items"]}, fixtures)
        self.assertEqual(result["hazard_syntax"]["passed"], len(fixtures))
        for case in cases.values():
            self.assertEqual(case["status"], "passed", case)
            phases = {o["phase"] for o in case["observations"]}
            self.assertTrue(phases.isdisjoint({"mir", "mir-combined", "native", "native-combined"}), phases)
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
        phases = {obs["phase"] for obs in cases["panic-cleanup"]["observations"]}
        self.assertLessEqual({"check", "run", "combined", "mir", "mir-combined", "native", "native-combined"}, phases)
        expected_lines = [
            "begin", "audit:worker", "audit:caller", "tests/run/p0-panic-cleanup.sal:10:5: [E_RUNTIME] assertion failed"]
        for phase_name in ("combined", "mir-combined", "native-combined"):
            combined = next(obs for obs in cases["panic-cleanup"]["observations"] if obs["phase"] == phase_name)
            self.assertEqual(combined["stdout"].splitlines(), expected_lines)
            self.assertEqual(combined["returncode"], 1)
        self.assertEqual(row["fixtures"], ["tests/run/p0-panic-cleanup.sal"])

    def test_hazard_mode_runs_all_three_engines_including_static_rejections(self):
        rep_unit = self.report("--hazard", "HZ-P0-01")
        self.assertEqual(rep_unit["hazards"][0]["status"], "passed")
        for case in rep_unit["cases"]:
            self.assertLessEqual({"check", "run", "mir", "native"}, {o["phase"] for o in case["observations"]})
        for hid, cid in (("HZ-P0-14", "units-display-entry"),
                         ("HZ-P0-15", "audit-fail-closed"),
                         ("HZ-P0-16", "net-bounded-timeouts"),
                         ("HZ-P0-17", "hl7-required-fields-ack"),
                         ("HZ-P0-18", "journal-restart"),
                         ("HZ-P0-19", "order-version-effects"),
                         ("HZ-P0-20", "hl7-lenient-profile"),
                         ("HZ-P0-21", "idempotent-archive"),
                         ("HZ-P0-22", "correction-task-lock"),
                         ("HZ-P0-23", "archive-coercion")):
            rep = self.report("--hazard", hid)
            row, = rep["hazards"]
            self.assertEqual((row["id"], row["status"]), (hid, "passed"))
            case, = rep["cases"]
            self.assertEqual((case["id"], case["status"]), (cid, "passed"))
            phases = {o["phase"] for o in case["observations"]}
            self.assertLessEqual({"check", "run", "mir", "native"}, phases)
            if cid == "hl7-lenient-profile":
                self.assertIn("native-combined", phases)

    def test_design_only_hazard_and_failed_build_never_claim_an_observation(self):
        (self.compiler / "Makefile").write_text("all:\n\t@false\n", encoding="utf-8")
        target = "`case:integer-unit-loss`, `tests/ui/p0-integer-unit.sal`"
        path = "`tests/ui/p0-integer-unit.sal`"
        target14 = "`CL-23`, `case:units-display-entry`, `tests/run/p0-units-display-entry.sal`"
        path14 = "`CL-23`"
        self.replace("spec/p0-hazards.md", target, path)
        self.replace("spec/p0-hazards.md", target14, path14)
        for selected, count in (("HZ-P0-12", 1), ("HZ-P0-14", 0)):
            rep = self.report("--hazard", selected, status="design_only")
            self.assertEqual((rep["cases"], rep["stages"], rep["hazards"][0]["status"]), ([], [], "design_only"))
            self.assertEqual(rep["hazard_syntax"]["passed"], count)
        rep = self.report("--hazard", "HZ-P0-06", code=2)
        self.assertEqual((rep["cases"], rep["hazards"][0]["status"]), ([], "not_run"))
        self.replace("spec/p0-hazards.md", path, target)
        self.replace("spec/p0-hazards.md", path14, target14)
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
        text_d = text.replace("`CL-23`, `case:units-display-entry`, `tests/run/p0-units-display-entry.sal`", "`CL-23`", 1)
        path.write_text(text_d + samples, encoding="utf-8")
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

    def stub_lint(self):
        """lint 단계(tools/lint.py)를 늘 통과하는 대역으로 둔다. 실제 검사는 LintTool이 본다."""
        lint = self.project / "tools/lint.py"
        lint.write_text('print("lint ok")\n', encoding="utf-8")

    def test_full_propagates_failure_from_a_regression_command(self):
        cli = self.project / "tests/prototype/test_cli.py"
        cli.write_text('print("intentional regression")\nraise SystemExit(1)\n', encoding="utf-8")
        self.stub_lint()
        result = self.report("--full", code=1)
        self.assertEqual(result["mode"], "full")
        self.assertEqual([(s["id"], s["status"]) for s in result["stages"]],
                         [("build", "passed"), ("lint", "passed"), ("cli", "failed")])
        self.assertIn("intentional regression", result["stages"][-1]["detail"])

    def test_lint_warnings_the_compiler_does_not_know_stay_in_the_report_of_a_passed_stage(self):
        # tools/lint.py는 모르는 이름을 빼고 통과할 수 있다. 그 사실이 단계 결과에서 사라지면 다른 clang에서 덜 검사한
        # 통과가 같은 통과로 보인다.
        cli = self.project / "tests/prototype/test_cli.py"
        cli.write_text('raise SystemExit(1)\n', encoding="utf-8")
        lint = self.project / "tools/lint.py"
        lint.write_text('print("이 컴파일러가 지원하지 않는 경고 2개(검사하지 않음): -Wfirst, -Wsecond")\nprint("경고 0건")\n',
                        encoding="utf-8")
        stage = self.report("--full", code=1)["stages"][1]
        self.assertEqual((stage["id"], stage["status"], stage["unsupported_warnings"]),
                         ("lint", "passed", ["-Wfirst", "-Wsecond"]))
        self.assertIn("검사하지 않은 경고 2개: -Wfirst, -Wsecond", stage["detail"])
        self.stub_lint()
        self.assertNotIn("unsupported_warnings", self.report("--full", code=1)["stages"][1])

    # 일부 진행 출력에서 성공 개수를 잘못 추정하지 않도록 시험기가 최종 집계한 수를 사용한다.
    def test_suite_count_uses_the_complete_runner_summary(self):
        cli = self.project / "tests/prototype/test_cli.py"
        cli.write_text('print("Ran 8 unrelated commands")\n', encoding="utf-8")
        self.stub_lint()
        last = self.report("--full", code=2)["stages"][-1]
        self.assertEqual((last["id"], last["status"]), ("cli", "error"))

        cli.write_text("import atexit, sys, unittest\n"
                       "atexit.register(lambda: print('x' * 5000))\n"
                       "class Count(unittest.TestCase):\n"
                       "    def test_one(self): pass\n"
                       "unittest.main(argv=[sys.argv[0]])\n", encoding="utf-8")
        stages = untimed(self.report("--full", code=2)["stages"])
        self.assertEqual(stages[2], {"id": "cli", "status": "passed", "tests": 1, "skipped": 0})
        self.assertEqual((stages[3]["id"], stages[3]["status"]), ("frontend-golden", "error"))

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
        self.stub_lint()
        stages = untimed(self.report("--full", code=2)["stages"])
        self.assertEqual(stages[2], {"id": "cli", "status": "passed", "tests": 4, "skipped": 2})
        cli.write_text(body + "    def test_five(self): self.fail()\nunittest.main(argv=[sys.argv[0]])\n", encoding="utf-8")
        stages = self.report("--full", code=1)["stages"]
        self.assertEqual((stages[2]["status"], stages[2]["skipped"]), ("failed", 2))

    def stub_full_mode(self, suite):
        """--full의 Python 단계를 모두 suite 하나로 바꾸고, 문서 검사와 Makefile을 대역으로 둔다. make·ln만 든 명령
        디렉터리를 돌려준다(cargo가 없어 rust 단계에서 멈춘다)."""
        for name in ("tests/prototype/test_cli.py", "tests/prototype/test_frontend_golden.py",
                     "tests/prototype/test_diagnostics_catalog.py", "tests/prototype/test_cli_contract.py",
                     "tests/prototype/test_examples.py", "tests/prototype/test_examples_e2e.py", "tests/unit/test_frontend.py",
                     "tests/doc/test_doccheck.py", "tests/doc/test_design_syntax.py",
                     "tests/doc/test_guide_examples.py", "tests/doc/test_compiler_examples.py",
                     "tests/m1/test_unit_oracle.py", "tests/m1/test_hl7_corpus.py", "tests/m1/test_hl7_dictionary.py",
                     "tests/m1/test_fhir_corpus.py", "tests/m1/test_dicom_corpus.py",
                     "tests/m1/test_dicom_dictionary.py", "tests/m1/test_ucum_dictionary.py",
                     "tests/m1/test_hu_oracle.py", "tests/m1/test_hu_two_paths.py",
                     "tests/m1/test_track_m_reproducibility.py", "tests/m1/test_seed_catalog.py",
                     "tests/m2/test_equivalence.py", "tests/g2/test_coverage.py", "tests/g2/test_prototype.py",
                     "tests/g2/test_engines.py", "tests/g2/test_engine_parity.py",
                     "tests/claims/test_claims.py", "tests/claims/test_claims_evidence.py", "tests/perf/test_perf_guarantees.py",
                     "tests/prototype/test_p1b_acceptance.py", "tests/prototype/test_supervisor_and_dev.py",
                     "tests/prototype/test_compiler_audit_and_allow.py", "tests/prototype/test_phi_generic.py",
                     "tests/prototype/test_cli_lint_and_safety_class.py", "tests/prototype/test_cli_pkg_lock.py",
                     "tests/prototype/test_editor_formatter_contract.py", "tests/prototype/test_cli_extern_bindgen.py",
                     "tests/prototype/test_coding_parse.py", "tests/prototype/test_cli_sbom_provenance.py",
                     "tests/prototype/test_cli_seal_diagnostics.py", "tests/prototype/test_cli_evidence_coverage.py",
                     "tests/prototype/test_units_display_entry.py", "tests/prototype/test_release_output_channels.py", "tests/prototype/test_gateway_product_claims.py", "tests/prototype/test_scoped_async_borrow.py",
                     "tests/prototype/test_multiplatform_docker.py", "tests/prototype/test_devcontainer_contract.py",
                     "tests/prototype/test_cli_cross_target.py", "tests/prototype/test_semantic_units.py",
                     "tests/prototype/test_release_security.py", "tests/prototype/test_mir_verify.py", "tests/prototype/test_ast_freeze.py",
                     "tests/g2/test_native_lifecycle_asan.py",
                     "tests/g2/test_g2_evidence_contract.py",
                     "tests/prototype/test_m2_a08_a40.py", "tests/m2/test_ack_measure_summary.py",
                     "tests/m2/test_g3_evidence_contract.py",
                     "tests/prototype/test_g3b_reconcile_and_hu.py", "tests/prototype/test_m4_gateway_differential.py",
                     "tests/prototype/test_sbom_sealed_integrity.py", "tests/prototype/test_m5_and_evidence.py",
                     "tests/prototype/test_cvd_drill.py", "tests/prototype/test_qualification_kit.py",
                     "tests/prototype/test_g4_review_dossier.py",
                     "tests/dicom/test_echo.py", "tests/dicom/test_store.py", "tests/dicom/test_query_retrieve.py",
                     "tests/dicom/test_mwl_acceptance.py", "tests/dicom/test_stgcmt_acceptance.py", "tests/prototype/test_fhir_ig_acceptance.py", "tests/prototype/test_volume_3d_acceptance.py", "tests/g2/test_target_approval_contract.py", "tests/dicom/test_mpps_acceptance.py", "tests/prototype/test_fhirpath_acceptance.py", "tests/prototype/test_fhir_r5_acceptance.py", "tests/prototype/test_process_env_time_io.py", "tests/prototype/test_filesystem_io.py", "tests/prototype/test_ergonomics_text_dx.py", "tests/prototype/test_map_and_json.py", "tests/prototype/test_native_extern_c.py", "tests/prototype/test_general_net_and_stdlib.py", "tests/prototype/test_sqlite_and_gateway_live.py", "tests/prototype/test_rt_pool_abi.py", "tests/prototype/test_rt_exec_abi.py", "tests/prototype/test_rt_tls_http_abi.py", "tests/prototype/test_rt_framing_abi.py", "tests/prototype/test_rt_db_crash_recovery.py", "tests/prototype/test_rt_observability_abi.py", "tests/prototype/test_rt_pacs_bridge_abi.py", "tests/prototype/test_kcenon_live_link.py", "tests/prototype/test_build_autolink.py", "tests/prototype/test_i64_arithmetic.py", "tests/prototype/test_pkg_lock_imports.py", "tests/prototype/test_cli_lsp.py", "tests/prototype/test_u32_and_bitwise.py", "tests/prototype/test_stage7_primitives.py", "tests/prototype/test_stage7_slices.py", "tests/prototype/test_stage7_phi_ownership.py", "tests/prototype/test_phase2c_box_vec_ptr_json.py", "tests/prototype/test_phase3_secret_phi_dogfooding.py", "tests/prototype/test_phase4_tcb_coverage.py", "tests/prototype/test_stdlib_codec_datetime_worker.py", "tests/prototype/test_stdlib_crypto_and_doc.py", "tests/prototype/test_stdlib_path_cli.py", "tests/prototype/test_cli_modules_fmt.py", "tests/prototype/test_cli_repl.py", "tests/prototype/test_cli_repl_native.py", "tests/prototype/test_cli_debug_reload.py", "tests/prototype/test_cli_record_interrupted.py", "tests/prototype/test_cli_lang_core.py", "tests/prototype/test_cli_record_revision.py", "tests/prototype/test_cli_record_resume.py",
                     "tests/backends/test_c99_vs_kcenon_parity.py",
                     "tests/fuzz/differential/test_differential_parity.py",
                     "tests/fuzz/differential/test_independent_oracle.py",
                     "tests/prototype/test_array_assign_and_float_range.py",
                     "tests/prototype/test_boundary_guardrails.py",
                     "tests/prototype/test_build_stamp_schema.py",
                     "tests/prototype/test_combinators_and_assoc_types.py",
                     "tests/prototype/test_declarative_sal_runner.py",
                     "tests/prototype/test_generic_destructor_debug_repl.py",
                     "tests/prototype/test_generic_enums_and_impls.py",
                     "tests/prototype/test_integer_unit_convert.py",
                     "tests/prototype/test_lang_core_completeness.py",
                     "tests/prototype/test_lang_ergonomics_and_combinators.py",
                     "tests/prototype/test_mir_precision_mode.py",
                     "tests/prototype/test_wave2_claim_subscopes.py",
                     "tests/prototype/test_local_and_disjoint_borrows.py",
                     "tests/prototype/test_multi_param_generics.py",
                     "tests/prototype/test_mut_borrow_params.py",
                     "tests/prototype/test_nll_and_cross_feature.py",
                     "tests/prototype/test_opus55_compiler_soundness.py",
                     "tests/prototype/test_opus55_runtime_systems.py",
                     "tests/prototype/test_opus55_stdlib_pure.py",
                     "tests/prototype/test_pacs_v2_decoder.py",
                     "tests/prototype/test_pacs_v2_client.py",
                     "tests/prototype/test_ref_returns_and_concept_check.py",
                     "tests/prototype/test_safety_class_and_phi_map.py",
                     "tests/prototype/test_stdlib_core_modules.py",
                     "tests/prototype/test_stdlib_medical_modules.py",
                     "tests/prototype/test_stdlib_tui.py",
                     "tests/prototype/test_sync_and_collections.py",
                     "tests/prototype/test_three_engine_fuzz.py",
                     "tests/prototype/test_g3_product_fuzz.py",
                     "tests/prototype/test_g3b_product_fuzz.py",
                     "tests/prototype/test_validate_ref.py",
                     "tests/acceptance/test_acceptance.py",
                     "tests/claims/test_claims_harness.py", "tests/prototype/test_g1_comparison.py",
                     "tests/verify/test_suite_registry.py", "tests/verify/test_coverage_tool.py",
                     "tests/verify/test_mutate_tool.py", "tests/verify/test_acceptance_tool.py",
                     "tests/verify/test_quality_tool.py"):
            path = self.project / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(suite, encoding="utf-8")
        doccheck = self.project / "tools/doccheck/check.py"
        doccheck.parent.mkdir(exist_ok=True)
        doccheck.write_text('print("ok")\n', encoding="utf-8")
        self.stub_lint()
        (self.compiler / "Makefile").write_text(
            'all:\n\t@test -x "$(BUILD_DIR)/salus" || ln -s "$(CURDIR)/build/salus" "$(BUILD_DIR)/salus"\n'
            'sanitized-runtime:\n\t@: > "$(BUILD_DIR)/libsalus_rt_sanitized.a"\n',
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
        missing = self.report("--full", "--allow-missing-tool", "node=없음", code=2, env=env)["stages"][-1]
        self.assertEqual((missing["id"], missing["status"]), ("lint", "error"))
        self.assertIn("clang++", missing["detail"])
        (commands / "clang++").symlink_to(shutil.which("true"))
        result = self.report("--full", "--allow-missing-tool", "node=없음", code=2, env=env)
        stages = result["stages"]
        self.assertEqual((stages[-1]["id"], stages[-1]["status"]), ("rust", "error"))
        self.assertIn("cargo", stages[-1]["detail"])
        self.assertTrue(all(s["status"] == "passed" for s in stages[:-1]))
        # 단계를 더하고 위 시험 대역을 빠뜨리거나, 등록을 빠뜨리면 이 목록이 달라진다.
        self.assertEqual([s["id"] for s in stages], [
            "build", "lint", "cli", "frontend-golden", "diagnostics", "cli-contract", "examples", "examples-e2e", "frontend-unit",
            "doccheck", "doc-tests", "design-syntax", "guide-examples", "compiler-examples", "m1",
            "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus", "m1-dicom-corpus", "m1-dicom-dictionary",
            "m1-ucum-dictionary", "m1-hu-oracle", "m1-hu-two-paths", "track-m-reproducibility", "m1-seed-catalog",
            "m2", "g2-audit", "g2-prototype", "g2-engines", "g2-parity", "claims", "claims-evidence", "perf-guarantees",
            "p1b-acceptance", "supervisor-dev", "compiler-audit-allow", "phi-generic", "cli-lint-safety-class",
            "cli-pkg-lock", "editor-formatter-contract", "cli-extern-bindgen", "coding-parse", "cli-sbom-provenance",
            "cli-seal-diagnostics", "cli-evidence-coverage", "units-display-entry", "release-output-channels", "gateway-product-claims", "scoped-async-borrow",
            "multiplatform-docker", "devcontainer-contract",
            "cli-cross-target", "semantic-units", "release-security", "mir-verify", "ast-freeze", "native-runtime", "native-lifecycle-asan",
            "g2-linux-evidence-contract", "m2-a08-a40", "m2-ack-measure", "g3-linux-evidence-contract",
            "g3b-reconcile-hu", "m4-gateway-differential",
            "sbom-sealed-integrity", "m5-evidence", "cvd-drill", "qualification-kit", "g4-review-dossier", "dicom-echo", "dicom-store", "dicom-query-retrieve", "dicom-mwl-acceptance", "dicom-stgcmt-acceptance", "fhir-ig-acceptance", "volume-3d-acceptance", "target-approval-contract", "dicom-mpps-acceptance", "fhirpath-subset-acceptance", "fhir-r5-compat-acceptance", "process-env-time-io", "filesystem-io", "ergonomics-text-dx", "map-and-json", "native-extern-c", "general-net-and-stdlib", "sqlite-and-gateway-live", "rt-pool-abi", "rt-exec-abi", "rt-tls-http-abi", "rt-framing-abi", "rt-db-crash-recovery", "rt-observability-abi", "rt-pacs-bridge-abi", "kcenon-live-link", "build-autolink", "i64-arithmetic", "pkg-lock-imports", "cli-lsp", "u32-and-bitwise", "stage7-primitives", "stage7-slices", "stage7-phi-ownership", "phase2c-box-vec-ptr-json", "phase3-secret-phi-dogfooding", "phase4-tcb-coverage", "stdlib-codec-datetime", "stdlib-crypto-and-doc", "stdlib-path-cli",
            "cli-modules-fmt", "cli-repl", "cli-repl-native", "cli-debug-reload",
            "cli-record-interrupted", "cli-lang-core", "cli-record-revision", "cli-record-resume",
            "c99-vs-kcenon-parity", "differential-parity", "independent-oracle", "array-assign-and-float-range",
            "boundary-guardrails", "build-stamp-schema", "combinators-and-assoc-types", "declarative-sal-runner", "generic-destructor-debug-repl", "generic-enums-and-impls",
            "integer-unit-convert",
            "lang-core-completeness", "lang-ergonomics-and-combinators", "mir-precision-mode", "wave2-claim-subscopes", "local-and-disjoint-borrows",
            "multi-param-generics", "mut-borrow-params", "nll-and-cross-feature",
            "opus55-compiler-soundness", "opus55-runtime-systems", "opus55-stdlib-pure", "pacs-v2-decoder", "pacs-v2-client",
            "ref-returns-and-concept-check", "safety-class-and-phi-map", "stdlib-core-modules",
            "stdlib-medical-modules", "stdlib-tui", "sync-collections", "three-engine-fuzz", "g3-product-fuzz", "g3b-product-fuzz", "validate-ref",
            "acceptance", "claims-harness", "g1-comparison", "suite-registry",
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
        # 같은 환경(위 시험)에서 cargo·rustc·node의 없음을 사유와 함께 선언하면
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
        # 편집기 시험을 골랐지만 Node 부재를 선언하지 않으면 빌드 전에 멈춘다.
        partial = self.report(*declare[:-2], code=2, env=env)
        self.assertEqual(partial["cases"], [])
        self.assertEqual([(s["id"], s["status"]) for s in partial["stages"]], [("editor-dependencies", "error")])
        self.assertIn("Node.js", partial["stages"][-1]["detail"])
        # cargo만 선언하고 rustc를 빠뜨리면 rust 단계는 빠지지 않고 오류다(선언하지 않은 도구를 함께 빼지 않는다).
        half = self.report("--full", "--allow-missing-tool", "cargo=없음", "--allow-missing-tool", "node=없음",
                           code=2, env=env)
        self.assertEqual((half["stages"][-1]["id"], half["stages"][-1]["status"]), ("rust", "error"))
        self.assertIn("rustc", half["stages"][-1]["detail"])
        self.assertEqual(half["unavailable_stages"], [])

    def test_declared_missing_clang_skips_native_stages_and_their_prerequisites(self):
        commands = self.stub_full_mode(self.SAMPLE)
        self.stub_remaining_stages(self.SAMPLE)
        env = dict(os.environ, PATH=str(commands), SALUS_CLANGXX=str(commands / "absent"))
        report = self.report("--full", "--allow-missing-tool", "clang++=없음", "--allow-missing-tool", "cargo=없음",
                             "--allow-missing-tool", "rustc=없음", "--allow-missing-tool", "node=없음",
                             code=0, env=env, status="incomplete")
        stages = {s["id"]: s for s in report["stages"]}
        native = set(load_verify().REGRESSION_SUITES) - {"boundary-guardrails", "build-stamp-schema", "validate-ref"}
        for sid in native | {"native-runtime", "native-lifecycle-asan", "qualification-kit", "g4-review-dossier", "perf-guarantees",
                             "frontend-unit", "sanitizer-build", "sanitizer-frontend", "sanitizer-engines"}:
            self.assertEqual(stages[sid]["status"], "unavailable", sid)
        self.assertEqual(stages["native-lifecycle-asan"]["requires"], ["native-runtime"])
        self.assertEqual(stages["array-assign-and-float-range"]["requires"], ["native-runtime"])
        self.assertEqual(stages["stage7-slices"]["requires"], ["native-runtime"])
        self.assertEqual(stages["stage7-phi-ownership"]["requires"], ["native-runtime"])
        self.assertEqual(stages["sanitizer-cli"]["requires"], ["sanitizer-build"])
        self.assertEqual(stages["m2-network"]["missing_tools"], ["rustc", "clang++"])
        self.assertEqual(stages["test-explorer"]["missing_tools"], ["node", "clang++"])
        for sid in ("boundary-guardrails", "build-stamp-schema", "validate-ref", "verify-tests"):
            self.assertEqual(stages[sid]["status"], "passed")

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
                              (["--allow-missing-tool", "rustc=없음"], "와 함께만 쓴다")):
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
                stages = self.report("--full", "--allow-missing-tool", "node=없음", code=2, env=env)["stages"]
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
                 "                  sorted({p for ps in module['STAGE_PREREQUISITES'].values() for p in ps}),\n"
                 "                  module['selection_table_problems'](stages)]))\n")
        run = subprocess.run([sys.executable, "-IB", "-c", probe, str(self.script)], cwd=self.caller,
                             capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        stages, tool_keys, dependents, prerequisites, table = json.loads(run.stdout)
        # 변경 기반 선택의 대응표(STAGE_INPUTS)와 빠른 검증(FAST_STAGES)이 단계 이름과 어긋나면 새 단계가 --changed에서
        # 늘 돌거나, 지운 단계를 가리키는 규칙이 남는다.
        self.assertEqual(table, [])
        # 필요 도구·선행 단계 표의 이름이 단계 이름과 어긋나면(오타, 이름을 바꾼 단계) 그 단계의 사전 검사와 빠짐 전파가
        # 조용히 사라진다.
        self.assertEqual([name for name in tool_keys + dependents + prerequisites if name not in stages], [])
        self.assertEqual(stages, [
            "lint", "cli", "frontend-golden", "diagnostics", "cli-contract", "examples", "examples-e2e", "frontend-unit",
            "doccheck", "doc-tests", "design-syntax", "guide-examples", "compiler-examples", "m1",
            "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus", "m1-dicom-corpus", "m1-dicom-dictionary",
            "m1-ucum-dictionary", "m1-hu-oracle", "m1-hu-two-paths", "track-m-reproducibility", "m1-seed-catalog",
            "m2", "g2-audit", "g2-prototype", "g2-engines", "g2-parity", "claims", "claims-evidence", "perf-guarantees",
            "p1b-acceptance", "supervisor-dev", "compiler-audit-allow", "phi-generic", "cli-lint-safety-class",
            "cli-pkg-lock", "editor-formatter-contract", "cli-extern-bindgen", "coding-parse", "cli-sbom-provenance",
            "cli-seal-diagnostics", "cli-evidence-coverage", "units-display-entry", "release-output-channels", "gateway-product-claims", "scoped-async-borrow",
            "multiplatform-docker", "devcontainer-contract",
            "cli-cross-target", "semantic-units", "release-security", "mir-verify", "ast-freeze", "native-runtime", "native-lifecycle-asan",
            "g2-linux-evidence-contract", "m2-a08-a40", "m2-ack-measure", "g3-linux-evidence-contract",
            "g3b-reconcile-hu", "m4-gateway-differential",
            "sbom-sealed-integrity", "m5-evidence", "cvd-drill", "qualification-kit", "g4-review-dossier", "dicom-echo", "dicom-store", "dicom-query-retrieve", "dicom-mwl-acceptance", "dicom-stgcmt-acceptance", "fhir-ig-acceptance", "volume-3d-acceptance", "target-approval-contract", "dicom-mpps-acceptance", "fhirpath-subset-acceptance", "fhir-r5-compat-acceptance", "process-env-time-io", "filesystem-io", "ergonomics-text-dx", "map-and-json", "native-extern-c", "general-net-and-stdlib", "sqlite-and-gateway-live", "rt-pool-abi", "rt-exec-abi", "rt-tls-http-abi", "rt-framing-abi", "rt-db-crash-recovery", "rt-observability-abi", "rt-pacs-bridge-abi", "kcenon-live-link", "build-autolink", "i64-arithmetic", "pkg-lock-imports", "cli-lsp", "u32-and-bitwise", "stage7-primitives", "stage7-slices", "stage7-phi-ownership", "phase2c-box-vec-ptr-json", "phase3-secret-phi-dogfooding", "phase4-tcb-coverage", "stdlib-codec-datetime", "stdlib-crypto-and-doc", "stdlib-path-cli",
            "cli-modules-fmt", "cli-repl", "cli-repl-native", "cli-debug-reload",
            "cli-record-interrupted", "cli-lang-core", "cli-record-revision", "cli-record-resume",
            "c99-vs-kcenon-parity", "differential-parity", "independent-oracle", "array-assign-and-float-range",
            "boundary-guardrails", "build-stamp-schema", "combinators-and-assoc-types", "declarative-sal-runner", "generic-destructor-debug-repl", "generic-enums-and-impls",
            "integer-unit-convert",
            "lang-core-completeness", "lang-ergonomics-and-combinators", "mir-precision-mode", "wave2-claim-subscopes", "local-and-disjoint-borrows",
            "multi-param-generics", "mut-borrow-params", "nll-and-cross-feature",
            "opus55-compiler-soundness", "opus55-runtime-systems", "opus55-stdlib-pure", "pacs-v2-decoder", "pacs-v2-client",
            "ref-returns-and-concept-check", "safety-class-and-phi-map", "stdlib-core-modules",
            "stdlib-medical-modules", "stdlib-tui", "sync-collections", "three-engine-fuzz", "g3-product-fuzz", "g3b-product-fuzz", "validate-ref",
            "acceptance", "claims-harness", "g1-comparison", "suite-registry",
            "coverage-tool", "mutate-tool", "acceptance-tool", "quality-tool",
            "sanitizer-build", "sanitizer-cli", "sanitizer-diagnostics", "sanitizer-frontend",
            "sanitizer-engines", "rust", "m2-live", "m2-salus", "m2-network", "m2-restart", "comparison", "pilot",
            "ai-authoring", "editor-lint", "debug-adapter", "test-explorer", "editor-modules", "verify-tests"])
        self.assertEqual(list(self.compiler.glob("build-verify-*")), [], "새니타이저 빌드 디렉터리를 정리하지 않았다")

    def staged_environment(self):
        """--full의 모든 단계를 한 건짜리 대역 시험으로 바꾸고, make·ln·git과 가짜 clang++만 든 PATH를 돌려준다."""
        commands = self.stub_full_mode(self.SAMPLE)
        self.stub_remaining_stages(self.SAMPLE)
        (commands / "clang++").symlink_to(shutil.which("true"))
        (commands / "git").symlink_to(shutil.which("git"))
        # 사용자의 전역 Git 설정(훅, 서명)이 시험 저장소의 커밋에 끼어들지 않게 한다.
        return dict(os.environ, PATH=str(commands), SALUS_CLANGXX=str(commands / "clang++"),
                    GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")

    def test_fast_runs_its_stages_and_reports_the_rest_as_skipped_not_passed(self):
        # 건너뛴 단계를 통과로 세는 구현(status passed), 건너뛸 단계를 실행하는 구현, 실행하지 않은 단계에 시간을 붙이는
        # 구현을 구별한다. Rust·Node가 없는 PATH에서도 그 도구가 필요한 단계는 건너뛰므로 선언 없이 끝난다.
        env = self.staged_environment()
        verify = load_verify()
        result = self.report("--fast", code=0, env=env, status="selective")
        self.assertEqual(result["mode"], "fast")
        ran = [s["id"] for s in result["stages"] if s["status"] != "skipped"]
        self.assertEqual(ran, ["build", *[sid for sid in verify.STAGE_INPUTS if sid in verify.FAST_STAGES]])
        self.assertTrue(all(s["status"] == "passed" for s in result["stages"] if s["id"] in ran))
        skipped = [s for s in result["stages"] if s["status"] == "skipped"]
        self.assertEqual([s["id"] for s in skipped], [sid for sid in verify.STAGE_INPUTS if sid not in verify.FAST_STAGES])
        self.assertEqual(result["skipped_stages"], [{"id": s["id"], "reason": s["reason"]} for s in skipped])
        self.assertTrue(all(s["reason"] and "seconds" not in s for s in skipped))
        # 단계별·전체·사례 시간이 숫자로 남는다.
        self.assertTrue(all(isinstance(s["seconds"], float) and s["seconds"] >= 0
                            for s in result["stages"] if s["id"] in ran))
        self.assertGreaterEqual(result["seconds"], result["cases_seconds"])
        self.assertEqual(result["unavailable_stages"], [])

    def git(self, *args, env):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false",
                        *args], cwd=self.project, env=env, check=True, capture_output=True)

    def test_changed_skips_stages_the_change_cannot_affect_and_runs_everything_otherwise(self):
        env = self.staged_environment()
        # 실제 저장소처럼 빌드가 만든 런타임 아카이브를 변경 경로에서 제외한다.
        ignore = Path("compiler/prototype/.gitignore")
        shutil.copyfile(ROOT / ignore, self.project / ignore)
        (self.project / "docs").mkdir()
        (self.project / "docs/note.md").write_text("# 메모\n", encoding="utf-8")
        self.git("init", "-q", "-b", "develop", env=env)
        self.git("add", "-A", env=env)
        self.git("commit", "-q", "--no-verify", "-m", "기준", env=env)
        # 기준 커밋 뒤의 커밋하지 않은 문서 변경만 있다. 처리계 단계는 건너뜀과 사유로 남고 문서를 읽는 단계는 돈다.
        (self.project / "docs/note.md").write_text("# 메모\n고침\n", encoding="utf-8")
        docs = self.report("--changed", code=0, env=env, status="selective")
        by_id = {s["id"]: s for s in docs["stages"]}
        self.assertEqual((docs["mode"], docs["selection"]["base"], docs["selection"]["changed_paths"]),
                         ("changed", "develop", ["docs/note.md"]))
        self.assertIsNone(docs["selection"]["full_reason"])
        # 고른 단계 목록은 실제로 실행한 단계(첫 build 제외)와 같다. 첫 실패에서 멈춰도 계획은 이 목록으로 남는다.
        self.assertEqual(docs["selection"]["stages"], [s["id"] for s in docs["stages"][1:] if s["status"] != "skipped"])
        # examples는 docs/usage.md만 읽으므로 다른 문서의 변경에는 건너뛴다.
        for sid in ("lint", "cli", "frontend-unit", "g2-engines", "sanitizer-build", "sanitizer-cli", "rust", "examples", "examples-e2e"):
            self.assertEqual((by_id[sid]["status"], "seconds" in by_id[sid]), ("skipped", False), sid)
        for sid in ("doccheck", "doc-tests", "guide-examples", "compiler-examples"):
            self.assertEqual(by_id[sid]["status"], "passed", sid)
        self.assertEqual({s["id"] for s in docs["skipped_stages"]},
                         {sid for sid, s in by_id.items() if s["status"] == "skipped"})
        # 대응표에 없는 경로(추적하지 않는 새 파일)가 하나라도 있으면 아무것도 건너뛰지 않는다. 그때는 --full과 같이 도구
        # 없음을 선언해야 끝까지 가고, 결과는 선택 실행이 아니다(incomplete).
        (self.project / "notes").mkdir()
        (self.project / "notes/todo.txt").write_text("할 일\n", encoding="utf-8")
        declare = ["--allow-missing-tool", "cargo=대역 PATH에 없다", "--allow-missing-tool", "rustc=대역 PATH에 없다",
                   "--allow-missing-tool", "node=대역 PATH에 없다"]
        unknown = self.report("--changed", *declare, code=0, env=env, status="incomplete")
        self.assertIn("notes/todo.txt", unknown["selection"]["full_reason"])
        self.assertEqual(unknown["skipped_stages"], [])
        self.assertEqual(unknown["stages"][-1]["id"], "verify-tests")
        # 검증 도구 자신이 바뀌어도 전체를 돈다(이 파일에 단계 정의와 대응표가 있다).
        (self.project / "notes/todo.txt").unlink()
        with (self.project / "tools/verify.py").open("a", encoding="utf-8") as script:
            script.write("# 바뀐 검증 도구\n")
        itself = self.report("--changed", *declare, code=0, env=env, status="incomplete")
        self.assertIn("tools/verify.py", itself["selection"]["full_reason"])
        self.assertEqual(itself["skipped_stages"], [])
        # 기준 뒤에 커밋한 변경도 본다(base...HEAD). 이름을 바꾼 파일은 옛 경로도 바뀐 경로다. 작업 트리는 깨끗하다.
        (self.project / "tools/verify.py").write_bytes((ROOT / "tools/verify.py").read_bytes())
        self.git("checkout", "-q", "-b", "work", env=env)
        self.git("mv", "docs/note.md", "docs/moved.md", env=env)
        self.git("add", "-A", env=env)
        self.git("commit", "-q", "--no-verify", "-m", "옮김", env=env)
        committed = self.report("--changed", code=0, env=env, status="selective")
        self.assertEqual(committed["selection"]["changed_paths"], ["docs/moved.md", "docs/note.md"])
        # 바뀐 경로가 없으면 경고를 남긴다(비교 기준을 잘못 준 경우가 눈에 띄게).
        nothing = self.report("--changed", "--base", "work", code=0, env=env, status="selective")
        self.assertEqual(nothing["selection"]["changed_paths"], [])
        self.assertIn("바뀐 경로가 없다", nothing["selection"]["warning"])
        # 없는 기준은 아무것도 빌드·실행하지 않고 환경 오류다.
        missing = self.report("--changed", "--base", "no-such-branch", code=2, env=env)
        self.assertEqual(([s["id"] for s in missing["stages"]], missing["cases"]), (["changed-paths"], []))

    def test_ci_profile_runs_only_selected_stages_and_matches_workflow(self):
        env = self.staged_environment()
        verify = load_verify()
        self.assertTrue(set(verify.CI_PROFILES["safety-pr"]).isdisjoint(verify.CI_PROFILES["track-m-reference"]))
        self.assertTrue(set(verify.CI_PROFILES["safety-pr"]).isdisjoint(verify.CI_PROFILES["kcenon-live"]))
        for profile in ("safety-pr", "track-m-reference", "safety-pr-sanitizers", "dicom-interop", "kcenon-live"):
            with self.subTest(profile=profile):
                result = self.report("--ci-profile", profile, code=0, env=env, status="selective")
                self.assertEqual(result["mode"], "ci-profile")
                self.assertEqual(result["selection"]["kind"], "ci-profile")
                self.assertEqual(result["selection"]["profile"], profile)
                chosen = set(verify.CI_PROFILES[profile])
                chosen |= {prior for sid in chosen for prior in verify.STAGE_PREREQUISITES.get(sid, ())}
                ran = [s["id"] for s in result["stages"] if s["status"] != "skipped"]
                self.assertEqual(ran, ["build", *[sid for sid in verify.STAGE_INPUTS if sid in chosen]])
                self.assertTrue(all(s["status"] == "passed" for s in result["stages"] if s["id"] in ran))
                skipped = [s for s in result["stages"] if s["status"] == "skipped"]
                self.assertEqual([s["id"] for s in skipped],
                                 [sid for sid in verify.STAGE_INPUTS if sid not in chosen])
                self.assertEqual(result["skipped_stages"],
                                 [{"id": s["id"], "reason": s["reason"]} for s in skipped])
                self.assertEqual(result["unavailable_stages"], [])
                self.assertEqual(result["partial_skip_stages"], [])
                self.assertEqual(list(self.compiler.glob("build-verify-*")), [])

        listed = subprocess.run([sys.executable, "-IB", str(self.script), "--list-profile", "safety-pr"],
                                cwd=self.caller, capture_output=True, text=True, env=env, timeout=30)
        self.assertEqual(listed.returncode, 0, listed.stderr)
        payload = json.loads(listed.stdout)
        self.assertEqual(payload["profile"], "safety-pr")
        self.assertEqual([s["id"] for s in payload["stages"]],
                         [sid for sid in verify.STAGE_INPUTS if sid in verify.CI_PROFILES["safety-pr"]])
        self.assertEqual(list(self.compiler.glob("build-verify-*")), [])

        reg_yml = (ROOT / ".github/workflows/prototype-regression.yml").read_text(encoding="utf-8")
        self.assertIn("--ci-profile safety-pr", reg_yml)
        self.assertIn("--ci-profile track-m-reference", reg_yml)
        self.assertIn("--ci-profile safety-pr-sanitizers", reg_yml)
        self.assertNotIn("for suite in", reg_yml)
        covered = verify.workflow_covered_suites(ROOT)
        for profile in ("safety-pr", "track-m-reference", "safety-pr-sanitizers"):
            for entry in verify.resolve_ci_profile(profile):
                if entry["suite"] and entry["suite"].startswith(("tests/", "review/")):
                    self.assertIn(entry["suite"], covered["prototype-regression.yml"], f"{profile}:{entry['id']}")
        for entry in verify.resolve_ci_profile("dicom-interop"):
            if entry["suite"] and entry["suite"].startswith(("tests/", "review/")):
                self.assertIn(entry["suite"], covered["prototype-units.yml"], f"dicom-interop:{entry['id']}")
        for entry in verify.resolve_ci_profile("kcenon-live"):
            if entry["suite"] and entry["suite"].startswith(("tests/", "review/")):
                self.assertIn(entry["suite"], covered["kcenon-live-link.yml"], f"kcenon-live:{entry['id']}")
        for orphan_suite in (
            "review/gateway-model/test_gwmodel.py",
            "tests/prototype/test_comparison.py",
            "tests/prototype/test_pilot.py",
        ):
            self.assertIn(orphan_suite, covered["prototype-regression.yml"])
        self.assertIn("tests/acceptance/test_acceptance.py", covered["prototype-quality.yml"])
        self.assertEqual(list((ROOT / "compiler/prototype").glob("build-verify-*")), [])

    def test_ci_profile_fails_closed_when_required_stage_is_unavailable(self):
        env = self.staged_environment()
        (self.project / "tests/prototype/test_m2_a08_a40.py").write_text(
            "import sys, unittest\nclass Sample(unittest.TestCase):\n"
            "    @unittest.skip('missing dependency')\n"
            "    def test_one(self): self.fail()\n"
            "unittest.main(argv=[sys.argv[0]])\n",
            encoding="utf-8",
        )
        rep = self.report("--ci-profile", "track-m-reference", code=1, env=env, status="failed")
        self.assertEqual([s["id"] for s in rep["unavailable_stages"]], ["m2-a08-a40"])
        console = subprocess.run([sys.executable, "-IB", str(self.script), "--ci-profile", "track-m-reference"],
                                 cwd=self.caller, capture_output=True, text=True, env=env, timeout=30)
        self.assertEqual(console.returncode, 1)
        self.assertIn("CI 프로필 실패", console.stdout)
        self.assertIn("m2-a08-a40", console.stdout)

    def test_partial_skips_are_reported_in_console_and_json(self):
        env = self.staged_environment()
        (self.project / "tests/prototype/test_m2_a08_a40.py").write_text(
            "import sys, unittest\nclass Sample(unittest.TestCase):\n"
            "    def test_one(self): self.assertTrue(True)\n"
            "    def test_two(self): self.assertTrue(True)\n"
            "    @unittest.skip('optional fixture')\n"
            "    def test_three(self): self.fail()\n"
            "unittest.main(argv=[sys.argv[0]])\n",
            encoding="utf-8",
        )
        rep = self.report("--ci-profile", "track-m-reference", code=0, env=env, status="selective")
        self.assertEqual(rep["partial_skip_stages"], [{"id": "m2-a08-a40", "tests": 3, "skipped": 1}])
        console = subprocess.run([sys.executable, "-IB", str(self.script), "--ci-profile", "track-m-reference"],
                                 cwd=self.caller, capture_output=True, text=True, env=env, timeout=30)
        self.assertEqual(console.returncode, 0)
        self.assertIn("m2-a08-a40  (3건, 건너뜀 1건)", console.stdout)
        self.assertIn("부분 건너뜀 · 1개 단계에서 1건 건너뜀 (m2-a08-a40=1/3)", console.stdout)


def load_verify():
    spec = importlib.util.spec_from_file_location("salus_verify_for_test", ROOT / "tools/verify.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class StageExecution(unittest.TestCase):
    def setUp(self):
        self.verify = load_verify()
        self.verify.tool_present = lambda tool: True

    def test_editor_stages_cover_every_node_suite_once_and_pin_the_checkout(self):
        binary = Path(sys.executable)
        scripts = []
        external = dict(SALUS_TEST_COMPILER="external", SALUS_TEST_LAUNCH_CONFIG="external",
                        SALUS_TEST_LANGUAGE_SERVER="external")
        with mock.patch.dict(os.environ, external), mock.patch.object(
                self.verify, "execute", return_value=(0, "# pass 3\n# skipped 2\n", "")) as execute:
            for stage in self.verify.full_stages(binary):
                if stage[1] != "node":
                    continue
                scripts.extend(arg for arg in stage[2] if arg.endswith(".test.cjs"))
                with self.subTest(stage=stage[0]):
                    result = self.verify.run_stage(*stage)
                    self.assertEqual((result["status"], result["tests"], result["skipped"]), ("passed", 3, 2))
                    env = execute.call_args.kwargs["env"]
                    self.assertEqual(env["SALUS_TEST_COMPILER"], str(binary.resolve()))
                    src = ROOT / "editors/vscode/src"
                    self.assertEqual(env["SALUS_TEST_LAUNCH_CONFIG"], str(src / "launch-config.cjs"))
                    self.assertEqual(env["SALUS_TEST_LANGUAGE_SERVER"], str(src / "language-server.cjs"))
        expected = [p.relative_to(ROOT).as_posix() for p in (ROOT / "editors/vscode/test").glob("*.test.cjs")]
        self.assertCountEqual(scripts, expected)

    def test_regressions_use_the_selected_build_even_with_an_external_binary(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "another build" / "salus"
            binary.parent.mkdir()
            binary.symlink_to(sys.executable)
            target = (set(self.verify.REGRESSION_SUITES) - {"boundary-guardrails", "build-stamp-schema", "validate-ref"}) | {"qualification-kit", "g4-review-dossier"}
            with mock.patch.dict(os.environ, SALUS_BIN="external"), mock.patch.object(
                    self.verify, "execute", return_value=(0, "Ran 1 test in 0.001s\nOK\n", "")) as execute:
                for stage in self.verify.full_stages(binary):
                    if stage[0] in target:
                        target.remove(stage[0])
                        with self.subTest(stage=stage[0]):
                            self.assertEqual(self.verify.run_stage(*stage)["status"], "passed")
                            env = execute.call_args.kwargs["env"]
                            self.assertEqual(env["SALUS_BIN"], str(binary.resolve()))
                            self.assertEqual(os.environ["SALUS_BIN"], "external")
                self.assertFalse(target)

    def test_missing_or_non_executable_compiler_stops_a_mixed_suite(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "salus"
            stage = next(stage for stage in self.verify.full_stages(binary) if stage[0] == "differential-parity")
            with mock.patch.object(self.verify, "execute") as execute:
                for state in ("missing", "not executable"):
                    if state == "not executable":
                        binary.write_bytes(b"")
                        binary.chmod(0o644)
                    result = self.verify.run_stage(*stage)
                    self.assertEqual(result["status"], "error", state)
                    self.assertIn(str(binary), result["detail"])
                execute.assert_not_called()

    def test_empty_success_and_all_skipped_suites_are_not_passes(self):
        for count, skipped, status in ((0, 0, "error"), (3, 3, "unavailable"), (3, 2, "passed")):
            with self.subTest(count=count, skipped=skipped):
                log = f"Ran {count} tests in 0.04s\n\nOK (skipped={skipped})\n"
                with mock.patch.object(self.verify, "execute", return_value=(0, log, "")):
                    result = self.verify.run_stage("suite", "unittest", [sys.executable, "-IB", __file__])
                self.assertEqual(result["status"], status)
                if status == "unavailable":
                    self.assertTrue(result["reason"])
                    self.assertEqual((result["tests"], result["skipped"]), (3, 3))

    def test_native_regression_modules_bind_the_requested_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            selected = Path(tmp) / "selected" / "salus"
            with mock.patch.dict(os.environ, SALUS_BIN=str(selected)):
                for sid, (path, *_) in self.verify.REGRESSION_SUITES.items():
                    if "clang++" in self.verify.STAGE_TOOLS.get(sid, ()):
                        with self.subTest(stage=sid):
                            self.assertEqual(runpy.run_path(str(ROOT / path))["SALUS"], selected)

    def test_successful_make_without_a_sanitized_archive_is_an_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "libsalus_rt_sanitized.a"
            with mock.patch.object(self.verify, "execute", return_value=(0, "", "")):
                result = self.verify.run_stage("native-runtime", "archive", ["make", "sanitized-runtime"], archive)
            self.assertEqual(result["status"], "error")
            self.assertIn(str(archive), result["detail"])


class StageSelection(unittest.TestCase):
    """가짜 단계와 가짜 도구 탐지로 run_stages의 빠짐·선행 단계·멈춤 규칙을 본다."""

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


    def test_skipped_stages_are_not_run_and_do_not_stop_the_run(self):
        # 건너뜀은 실행하지 않고 다음 단계로 가며, 그 뒤의 실패에서는 지금처럼 멈춘다.
        stages = self.verify.run_stages([(sid, "unittest", [], None) for sid in ("a", "b", "fails", "after")], {},
                                        lambda message: None, runner=self.runner, skip={"b", "after"},
                                        skip_reason="사유")
        self.assertEqual([(s["id"], s["status"]) for s in stages], [("a", "passed"), ("b", "skipped"), ("fails", "failed")])
        self.assertEqual((self.ran, stages[1]["reason"]), (["a", "fails"], "사유"))

    def test_console_groups_skipped_stages_and_says_it_is_not_a_full_pass(self):
        rep = {"mode": "fast", "status": "selective", "git_head": None, "cases": [], "hazards": [],
               "recorded_technical_review": None, "unavailable_stages": [],
               "stages": [{"id": "lint", "status": "passed", "seconds": 4.0},
                          {"id": "cli", "status": "skipped", "reason": "빠른 검증에서 뺌"},
                          {"id": "rust", "status": "skipped", "reason": "빠른 검증에서 뺌"}],
               "skipped_stages": [{"id": "cli", "reason": "빠른 검증에서 뺌"}, {"id": "rust", "reason": "빠른 검증에서 뺌"}]}
        out = io.StringIO()
        with redirect_stdout(out):
            self.verify.print_console(rep, 0)
        lines = out.getvalue().splitlines()
        self.assertIn("통과  lint  4.0초", lines)
        self.assertIn("건너뜀  2개 · 빠른 검증에서 뺌", lines)
        self.assertIn("  cli, rust", lines)
        self.assertIn("자동 검증 통과(건너뛴 단계 있음)", out.getvalue())
        self.assertTrue(lines[-1].startswith("선택 실행 · 건너뛴 단계 2개"), lines[-1])


class ChangeSelection(unittest.TestCase):
    """실제 대응표(STAGE_INPUTS)로 바뀐 경로에서 단계를 고른다. 단계 이름의 일치는 VerificationCLI의 등록 시험이 본다."""

    def setUp(self):
        self.verify = load_verify()
        self.stages = list(self.verify.STAGE_INPUTS)
        self.processor_only = {"cli", "frontend-golden", "diagnostics", "cli-contract", "frontend-unit", "m1",
                               "g2-engines", "g2-parity", "sanitizer-build", "sanitizer-cli", "sanitizer-engines"}

    def select(self, *paths):
        return self.verify.select_for_changes(self.stages, list(paths))

    def test_regular_sanitized_archive_is_selected_for_both_consumers(self):
        for sid, path in (("native-lifecycle-asan", "tests/g2/test_native_lifecycle_asan.py"),
                          ("array-assign-and-float-range", "tests/prototype/test_array_assign_and_float_range.py")):
            chosen, reason, _ = self.select(path)
            self.assertIsNone(reason)
            self.assertLessEqual({sid, "native-runtime"}, chosen)
            self.assertLess(self.stages.index("native-runtime"), self.stages.index(sid))

    def test_documentation_change_skips_processor_stages_but_runs_its_readers(self):
        chosen, reason, matched = self.select("docs/usage.md")
        self.assertIsNone(reason)
        self.assertEqual(chosen & self.processor_only, set())
        # examples는 docs/usage.md의 명령과 줄 번호를 대조하므로 처리계 단계이면서 문서 변경에 돈다.
        self.assertLessEqual({"doccheck", "examples", "compiler-examples"}, chosen)
        self.assertEqual(set(matched), {"docs/usage.md"})

    def test_processor_change_runs_its_stages_but_not_unrelated_ones(self):
        chosen, reason, _ = self.select("compiler/prototype/typeck/engine.cpp")
        self.assertIsNone(reason)
        self.assertLessEqual(self.processor_only | {"lint", "verify-tests"}, chosen)
        self.assertEqual(chosen & {"doc-tests", "design-syntax", "m1-hl7-corpus", "rust"}, set())

    def test_unknown_path_or_the_tool_and_build_definitions_run_everything(self):
        # 대응표가 모르는 경로가 문서 변경과 함께 있어도 전체다. Makefile은 처리계 디렉터리 안이라 대응표에 걸리지만
        # 빌드 정의라 전체를 돈다(그 규칙이 없으면 처리계 단계만 고른다).
        for paths, words in (((".github/workflows/x.yml", "docs/usage.md"), "대응표에 없는 경로"),
                             (("compiler/prototype/Makefile",), "빌드 정의"),
                             (("tools/verify.py",), "검증 도구")):
            with self.subTest(paths=paths):
                chosen, reason, _ = self.select(*paths)
                self.assertEqual(chosen, set(self.stages))
                self.assertIn(words, reason)
                self.assertIn(paths[0], reason)
        # 파일 항목은 그 파일만, 디렉터리 항목은 그 아래만 가리킨다.
        self.assertFalse(self.verify.path_matches("README.md.orig", "README.md"))
        self.assertFalse(self.verify.path_matches("docs/guidelines.md", "docs/guide/"))

    def test_a_chosen_stage_brings_the_stage_whose_output_it_uses(self):
        # test_cli.py는 일반 빌드와 새니타이저 빌드 양쪽에서 돈다. sanitizer-cli를 고르면 그 빌드(sanitizer-build)도 돈다.
        chosen, _, _ = self.select("tests/prototype/test_cli.py")
        self.assertLessEqual({"cli", "sanitizer-cli", "sanitizer-build"}, chosen)
        self.assertNotIn("g2-engines", chosen)

    def test_paths_the_review_found_missing_now_select_their_stages(self):
        # 교차 검증에서 확인한 경로와 실행 단계의 연결이다.
        for path, stage in (("tests/fuzz/valid_programs.hpp", "frontend-unit"),
                            ("tests/m2/test_network.py", "m2-ack-measure"),
                            ("review/m2-equivalence/evidence/37a3415-linux-x86-64/ack-measure.jsonl",
                             "g3-linux-evidence-contract"),
                            ("review/m2-equivalence/rehearse.py", "m2-ack-measure"),
                            ("compiler/prototype/cli/main.cpp", "m2-ack-measure"),
                            ("stdlib/salus/datetime.sal", "pkg-lock-imports"),
                            ("stdlib/salus/codec.sal", "stdlib-codec-datetime"),
                            ("stdlib/salus/json.sal", "opus55-compiler-soundness"),
                            ("stdlib/salus/pool.sal", "kcenon-live-link"),
                            ("tests/fuzz/valid_programs.hpp", "sanitizer-frontend"),
                            ("review/g1-ownership/candidates.json", "g1-comparison"),
                            ("review/prototype-pilot/pilot.py", "g1-comparison"),
                            ("review/prototype-pilot/cases.json", "g1-comparison"),
                            ("review/m1-hl7/corpus/a01-original.hl7", "m1-seed-catalog"),
                            ("review/m1-fhir/corpus/patient.json", "m1-seed-catalog"),
                            ("review/m1-dicom/corpus/ct.dcm", "m1-seed-catalog"),
                            ("review/m1-seeds.tsv", "track-m-reproducibility"),
                            ("review/m1-fhir/corpus/patient-primitive-extension.json", "track-m-reproducibility"),
                            ("tests/m2/test_equivalence.py", "track-m-reproducibility"),
                            ("tools/gateway_journal.py", "track-m-reproducibility"),
                            ("tools/quarantine_cli.py", "track-m-reproducibility"),
                            ("examples/dicom/ct_fixture.sal", "m1-dicom-corpus"),
                            ("docs/07-regulatory.md", "doc-tests"), ("README.md", "doc-tests"),
                            ("examples/fibonacci.sal", "doc-tests"), ("spec/claims.md", "doc-tests"),
                            ("spec/diagnostics.md", "doc-tests"),
                            ("tests/run/p0-nan-min-max.sal", "examples"), ("tests/ui/p0-unused-result.sal", "examples"),
                            ("review/g2-coverage/linked/main.sal", "debug-adapter"),
                            ("spec/diagnostics.md", "guide-examples"),
                            ("tools/doccheck/scan.py", "acceptance"), ("tools/doccheck/scan.py", "acceptance-tool"),
                            ("spec/claims.md", "acceptance"), ("spec/claims.md", "acceptance-tool"),
                            # StageInputsCoverReads(verify-tests)는 모든 단계의 시험 파일과 그 모듈을 훑는다. 다른 단계의
                            # 시험 파일에 새 경로를 더한 변경에서 그 시험이 건너뛰어지면 대응표의 빈틈을 놓친다.
                            ("tests/m1/test_hu_oracle.py", "verify-tests"),
                            ("editors/vscode/test/lint.test.cjs", "verify-tests"),
                            ("review/g1-comparison/prepare.py", "verify-tests"), ("tools/acceptance.py", "verify-tests")):
            with self.subTest(path=path, stage=stage):
                chosen, reason, _ = self.select(path)
                self.assertIsNone(reason)
                self.assertIn(stage, chosen)

    def test_a_file_named_as_claim_evidence_selects_the_claim_stages(self):
        # 주장 단계는 evidence.json이 가리키는 파일이 있는지 본다. 그 파일을 지우거나 옮긴 변경에서도 돌아야 한다.
        stages = {"claims", "claims-evidence", "claims-harness"}
        evidence = ROOT / "tests/claims/CL-74/evidence.json"
        for path in json.loads(evidence.read_text(encoding="utf-8"))["verification_tests"]:
            with self.subTest(path=path):
                chosen, reason, _ = self.select(path)
                self.assertIsNone(reason)
                self.assertLessEqual(stages, chosen)
        self.assertEqual(self.select("tests/prototype/test_cli.py")[0] & stages, set())
        # 목록은 evidence.json에서 읽는다. 형식이 틀린 파일이 있어도 검증 도구는 뜨고 나머지를 읽는다.
        with tempfile.TemporaryDirectory() as tmp:
            for claim, text in (("CL-01", '{"verification_tests": ["tests/new/test_a.py", "tests/claims/CL-01"]}'),
                                ("CL-02", "{"), ("CL-03", "[]"), ("CL-04", '{"verification_tests": 1}')):
                folder = Path(tmp) / "tests/claims" / claim
                folder.mkdir(parents=True)
                (folder / "evidence.json").write_text(text, encoding="utf-8")
            self.assertEqual(self.verify.claim_test_inputs(Path(tmp)), (self.verify.Broad("tests/new/test_a.py"),))

    def test_a_broad_entry_does_not_make_an_unread_path_known(self):
        # suite-registry는 tests/·review/ 아래 시험 파일의 이름만 본다. 그 항목에만 걸리는 경로를 아는 경로로 치면
        # 새 도우미나 새 디렉터리의 자료가 suite-registry만 돌리고 끝난다. 다른 단계가 내용을 읽는 경로는 그대로 고른다.
        for path in ("tests/conftest.py", "tests/newdir/helper.py", "review/newdir/notes.txt", "examples/new.json"):
            with self.subTest(path=path):
                chosen, reason, _ = self.select(path)
                self.assertEqual(chosen, set(self.stages))
                self.assertIn("넓은 항목에만 걸리고", reason)
        chosen, reason, _ = self.select("tests/m2/test_equivalence.py")
        self.assertIsNone(reason)
        self.assertLessEqual({"m2", "suite-registry"}, chosen)
        self.assertTrue(self.verify.path_matches("docs/guide/a.md", "docs/**/*.md"))
        self.assertTrue(self.verify.path_matches("docs/a.md", "docs/**/*.md"))
        self.assertFalse(self.verify.path_matches("docs/a.png", "docs/**/*.md"))

    def test_a_stage_missing_from_the_table_is_never_skipped(self):
        # 건너뛸 단계는 대응표에 있는 단계 가운데 고르지 않은 것이다. 표에 아직 없는 새 단계는 늘 돈다.
        skip = self.verify.skipped_for({"doccheck"})
        self.assertIn("cli", skip)
        self.assertNotIn("brand-new-stage", skip)
        stages = self.verify.run_stages([("brand-new-stage", "unittest", [], None), ("cli", "unittest", [], None)], {},
                                        lambda message: None, runner=lambda sid, *rest: {"id": sid, "status": "passed"},
                                        skip=skip, skip_reason="사유")
        self.assertEqual([(s["id"], s["status"]) for s in stages], [("brand-new-stage", "passed"), ("cli", "skipped")])

    def test_no_change_runs_only_the_always_stages(self):
        chosen, reason, _ = self.select()
        self.assertEqual((chosen, reason), ({sid for sid, entries in self.verify.STAGE_INPUTS.items()
                                             if entries == self.verify.ALWAYS}, None))

    def test_table_paths_exist_and_mismatches_are_reported(self):
        self.assertEqual(self.verify.selection_table_problems(self.stages, ROOT), [])
        # 지운 경로, 빈 입력, 단계 정의에 없는 이름, 표에 없는 단계, 빠른 검증의 없는 이름을 각각 알린다.
        self.verify.STAGE_INPUTS = {**self.verify.STAGE_INPUTS, "cli": ("tests/prototype/", "examples/gone/"),
                                    "frontend-golden": (), "renamed": ("docs/",)}
        self.verify.FAST_STAGES = (*self.verify.FAST_STAGES, "typo")
        problems = self.verify.selection_table_problems([*self.stages, "new-stage"], ROOT)
        self.assertEqual(problems, ["단계 대응표에 없는 단계: new-stage", "단계 대응표에 없는 단계 이름: renamed",
                                    "빠른 검증에 없는 단계 이름: typo", "cli: 없는 경로 examples/gone/",
                                    "frontend-golden: 입력이 비어 어떤 변경에도 실행되지 않는다"])

    def test_ci_profiles_validation_catches_typos_and_duplicates(self):
        self.verify.CI_PROFILES = {
            **self.verify.CI_PROFILES,
            "broken": ("cli", "cli", "no-such-stage"),
        }
        problems = self.verify.selection_table_problems(self.stages, ROOT)
        self.assertIn("CI 프로필 broken에 없는 단계 이름: no-such-stage", problems)
        self.assertIn("CI 프로필 broken에 중복된 단계가 있다", problems)


class StageInputsCoverReads(unittest.TestCase):
    """단계의 시험 파일과 그 파일이 가져오거나 부르는 모듈·스크립트(같은 디렉터리의 도우미 포함)에 나오는 문자열 가운데
    실제 저장소 경로인 것이 그 단계의 대응표 항목에 걸리는지 본다. 대응표가 낡아 --changed가 결과가 바뀌는 단계를
    건너뛰는 것을 막는다. 문자열 전체가 경로인 것만 본다(근거로 적은 `경로 (설명)`, `경로:줄`, `경로#절`은 읽기가 아니다).
    `/`·`.`·`-`가 없는 한 단어(`tests`, `docs` 같은 사전 키·가짜 체크아웃의 디렉터리 이름)는 보지 않는다. 그런 이름으로
    디렉터리를 이어 붙여 읽는 곳은 이 검사가 놓치므로 대응표 주석의 근거로 따로 확인했다."""

    STRING = re.compile(r'''"((?:[^"\\\n]|\\.)*)"|'((?:[^'\\\n]|\\.)*)'|`([^`]*)`''')
    INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
    IMPORT = re.compile(r'^\s*(?:from\s+(\w+)[\w.]*\s+import|import\s+(\w+))', re.M)
    REQUIRE = re.compile(r'require\(\s*["\']([^"\']+)["\']')
    CODE = (".py", ".cjs", ".js", ".cpp", ".hpp", ".h", ".c", ".sh")
    # (단계, 경로): 사유. 단계가 "*"이면 모든 단계다.
    EXCEPTIONS = {
        ("array-assign-and-float-range", "tests/prototype/test_cli.py"): "네이티브 REPL 환경 변수의 관례를 설명하는 주석이다",
        ("doccheck", "tests/doc/prelude/projects.json"): "compiler_examples.py의 읽기다. check.py --syntax는 그 모듈을 부르지 않는다",
        ("doccheck", "tests/doc/prelude/sections.json"): "위와 같다",
        ("design-syntax", "README.md"): "CommandTests가 임시 디렉터리에 쓰는 가짜 문서의 이름이다",
        ("design-syntax", "spec/claims.md"): "위와 같다",
        ("design-syntax", "spec/diagnostics.md"): "위와 같다",
        ("g1-comparison", "README.md"): "prepare.py가 만드는 묶음 안의 파일 이름이다(내용은 review/g1-comparison/participant.md)",
        ("claims", "tools/doccheck"): "sys.path에 넣는 디렉터리다. 가져오는 모듈은 claims.py뿐이며 그 파일은 대응표에 있다",
        ("claims", "README.md"): "가져온 tools/doccheck/claims.py의 _resolve_doc이 선언 위치를 찾을 때 읽는 이름이다. 주장 시험은 parse_registry만 부른다",
        ("suite-registry", "compiler/prototype"): "격리된 사본에 만드는 빈 디렉터리 이름이다",
        ("multiplatform-docker", "default.profraw"): ".dockerignore에 포함되어야 하는 패턴 문자열을 검증할 뿐 파일을 읽지 않는다",
        **{(sid, name): "확장 package.json/package.cjs의 파일 목록이다(패키징 산출물이며 해당 시험 단계가 직접 읽지 않는다)"
           for sid in ("editor-lint", "debug-adapter", "test-explorer", "editor-modules")
           for name in ("README.md", "TRADEMARKS.md", "THIRD-PARTY-NOTICES.txt")},
        ("cli-cross-target", "README.md"): "확장 package.json/package.cjs가 가리키는 editors/vscode/README.md다(editors/vscode/에 든다)",
        ("cli-cross-target", "tools/verify.py"): "standalone VS Code 템플릿에 저장소 내부 경로가 없는지 검증하는 금지 토큰 문자열이며 파일을 읽지 않는다",
        **{("doccheck", path): "anchors.py가 디렉터리 존재 여부나 과거 문서 접두사 예외만 검사할 뿐 컴파일러 소스 내용을 읽지 않는다"
           for path in ("compiler/prototype", "docs/adr", "docs/prereg")},
        **{("doc-tests", path): "anchors.py/test_doccheck.py가 디렉터리 존재 여부나 과거 문서 접두사 예외, 임시 디렉터리 가짜 파일 이름을 확인한다"
           for path in ("compiler/prototype", "compiler/prototype/version.hpp", "docs/adr", "docs/prereg")},
        ("verify-tests", "README.md"): "가져온 tools/doccheck 모듈이 받은 root 아래에서 찾는 이름이다(가짜 체크아웃)",
        ("verify-tests", "README.ko.md"): "가져온 tools/doccheck/parity.py가 받은 root 아래에서 찾는 이름이다(가짜 체크아웃)",
        ("verify-tests", "spec/claims.ko.md"): "위와 같다",
        ("verify-tests", "spec/diagnostics.md"): "위와 같다",
        ("verify-tests", "spec/diagnostics.ko.md"): "위와 같다",
        ("verify-tests", "spec/korean-terminology.json"): "위와 같다",
        ("verify-tests", "runtime/abi"): "위와 같다",
        ("verify-tests", "runtime/adapters/kcenon_ecosystem.json"): "위와 같다",
        **{("verify-tests", path): "가져온 tools/doccheck/parity.py 또는 anchors.py가 받은 root 아래에서 확인하는 문서/경로다(가짜 체크아웃)"
           for path in (
               "AGENTS.md",
               "SECURITY.md",
               "SECURITY.ko.md",
               "docs/04-dual-execution.md",
               "docs/04-dual-execution.ko.md",
               "docs/07-regulatory.ko.md",
               "docs/README.md",
               "docs/README.ko.md",
               "docs/adr",
               "docs/anomalies.md",
               "docs/anomalies.ko.md",
               "docs/architecture.md",
               "docs/architecture.ko.md",
               "docs/guide/cheatsheet.md",
               "docs/guide/cheatsheet.ko.md",
               "docs/guide/faq.md",
               "docs/guide/faq.ko.md",
               "docs/guide/safety.md",
               "docs/guide/safety.ko.md",
               "docs/guide/status.md",
               "docs/guide/status.ko.md",
               "docs/guide/stdlib.md",
               "docs/guide/stdlib.ko.md",
               "docs/images/diagrams",
               "docs/korean-terminology.md",
               "docs/prereg",
               "docs/runtime/kcenon-runtime-abi.md",
               "docs/runtime/kcenon-runtime-abi.ko.md",
               "docs/safety-manual.md",
               "docs/safety-manual.ko.md",
               "docs/tui-architecture.md",
               "docs/tui-architecture.ko.md",
           )},
        **{("verify-tests", path): "ChangeSelection이 select_for_changes·path_matches에 넘기는 가상의 경로다(읽지 않는다)"
           for path in ("docs/usage.md", "docs/07-regulatory.md", "docs/guide")},
        **{(sid, "tests/prototype"): "문자열 리터럴 '.'(구두점 접미사, LSP 트리거 문자 또는 DICOM OID 바이트)이 here='tests/prototype'와 합쳐진 것이며 디렉터리를 읽지 않는다"
           for sid in ("kcenon-live-link", "rt-observability-abi", "rt-pacs-bridge-abi", "phase4-tcb-coverage")},
        ("*", "tests/prototype/shim_cov_obs_extra.inc"): "shim_sanitizer_harness.c(tools/coverage.py 및 prototype-regression.yml 전용 독립 C99 하네스)의 #include 조각이며 개별 Python 시험 단계가 읽지 않는다",
        ("*", "tests/prototype/shim_cov_net_extra.inc"): "위와 같다",
    }

    @classmethod
    def setUpClass(cls):
        cls.verify = load_verify()
        # 최상위 `.vscode/`는 추적하지 않는 개인 설정이다. 있으면 편집기 시험이 임시 작업 폴더에 쓰는 같은 이름과 겹친다.
        skip = {".git", ".vscode", "node_modules", "__pycache__"}
        cls.files, cls.dirs = set(), set()
        for top, dirnames, filenames in os.walk(ROOT):
            dirnames[:] = [d for d in dirnames if d not in skip and not d.startswith(("build", ".salus"))]
            rel = Path(top).relative_to(ROOT).as_posix()
            if rel != ".":
                cls.dirs.add(rel)
            cls.files.update((name if rel == "." else f"{rel}/{name}") for name in filenames if name != ".git")

    def repo_path(self, base, text):
        path = os.path.normpath(os.path.join(base, text))
        # 최상위 디렉터리 하나(`tests`, `tools` …)는 `..`을 이어 붙인 결과이거나 한 단어 이름과 같아 보지 않는다.
        top_dir = "/" not in path and path in self.dirs
        return path if not path.startswith("..") and not top_dir and (path in self.files or path in self.dirs) else None

    def reads(self, path):
        """파일 하나에서 (저장소 경로들, 더 훑을 파일들)."""
        text = (ROOT / path).read_text(encoding="utf-8", errors="replace")
        here = os.path.dirname(path)
        found, follow, dirs = set(), set(), [here]
        if path.endswith((".cpp", ".hpp", ".h", ".c")):
            for name in self.INCLUDE.findall(text):
                hit = self.repo_path(here, name)
                if hit:
                    found.add(hit)
                    follow.add(hit)
            return found, follow
        for match in self.STRING.finditer(text):
            literal = next(group for group in match.groups() if group is not None).strip().rstrip("/")
            literal = literal[2:] if literal.startswith("./") else literal
            if (not literal or literal.startswith(("/", "-", "$", "{")) or "#" in literal or "*" in literal
                    or re.search(r":\d", literal) or not re.search(r"[/.-]", literal)):
                continue
            for base in ("", here, os.path.dirname(here)):
                hit = self.repo_path(base, literal)
                if hit:
                    found.add(hit)
                    if hit in self.files and hit.endswith(self.CODE):
                        follow.add(hit)
                    if hit in self.dirs:
                        dirs.append(hit)
                    break
        for first, second in self.IMPORT.findall(text):
            for directory in dirs:
                module = f"{directory}/{first or second}.py".lstrip("/")
                if module in self.files:
                    found.add(module)
                    follow.add(module)
        for name in self.REQUIRE.findall(text):
            for suffix in ("", ".js", ".cjs"):
                hit = self.repo_path(here, name + suffix)
                if hit and hit in self.files:
                    found.add(hit)
                    follow.add(hit)
                    break
        return found, follow

    def stage_reads(self, argv):
        start = [arg for arg in argv if isinstance(arg, str) and arg in self.files]
        queue = list(start)
        for path in start:  # 시험 디렉터리의 도우미(시험 파일이 아닌 코드)
            if path.startswith("tests/") or path.startswith("editors/vscode/test/"):
                folder = os.path.dirname(path)
                queue += [f for f in self.files if os.path.dirname(f) == folder and f.endswith(self.CODE)
                          and not os.path.basename(f).startswith("test_") and not f.endswith(".test.cjs")]
        seen, found = set(), set()
        while queue:
            path = queue.pop()
            if path in seen:
                continue
            seen.add(path)
            # 처리계 소스는 PROCESSOR가, tools/verify.py는 전체 실행이 덮는다. 다른 단계의 시험 파일은 그 단계가 본다.
            if (path.startswith(self.verify.PROCESSOR) or path == "tools/verify.py"
                    or (os.path.basename(path).startswith("test_") and path not in start)):
                continue
            hits, more = self.reads(path)
            found |= hits
            queue += sorted(more - seen)
        return found

    def covered(self, sid, path):
        entries = self.verify.STAGE_INPUTS[sid]
        if path in self.dirs:
            return any(self.verify.entry_pattern(e).endswith("/") and (path + "/").startswith(self.verify.entry_pattern(e))
                       for e in entries)
        return any(self.verify.path_matches(path, entry) for entry in entries)

    def excused(self, sid, path):
        for (stage, entry), reason in self.EXCEPTIONS.items():
            if stage in (sid, "*") and (path == entry.rstrip("/") or (entry.endswith("/") and path.startswith(entry))):
                return True
        return False

    def test_every_repository_path_a_stage_names_is_one_of_its_inputs(self):
        probe = ("import json, runpy, sys\nfrom pathlib import Path\n"
                 "module = runpy.run_path(sys.argv[1])\n"
                 "print(json.dumps([[s[0], s[2]] for s in module['full_stages'](Path('salus')) if isinstance(s[2], list)]))\n")
        with tempfile.TemporaryDirectory() as tmp:
            shutil.copytree(ROOT / "tools", Path(tmp) / "tools", ignore=shutil.ignore_patterns("__pycache__"))
            (Path(tmp) / "compiler/prototype").mkdir(parents=True)
            run = subprocess.run([sys.executable, "-IB", "-c", probe, str(Path(tmp) / "tools/verify.py")],
                                 capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        missing = {}
        for sid, argv in json.loads(run.stdout):
            if self.verify.STAGE_INPUTS.get(sid) == self.verify.ALWAYS:
                continue
            gaps = sorted(path for path in self.stage_reads(argv)
                          if not self.covered(sid, path) and not self.excused(sid, path))
            if gaps:
                missing[sid] = gaps
        self.assertEqual(missing, {}, "tools/verify.py의 STAGE_INPUTS에 더하거나, 읽지 않는 문자열이면 EXCEPTIONS에 사유와 함께 둔다")

    def test_the_scan_finds_an_unlisted_read(self):
        # 위 검사가 실제 빈틈을 잡는지 본다. 검증자가 찾은 빈틈 하나(frontend.cpp의 #include)를 대응표에서 지우면 나온다.
        self.verify.STAGE_INPUTS = {**self.verify.STAGE_INPUTS,
                                    "frontend-unit": (self.verify.PROCESSOR, "tests/unit/")}
        reads = self.stage_reads(["tests/unit/test_frontend.py"])
        self.assertIn("tests/fuzz/valid_programs.hpp", reads)
        self.assertFalse(self.covered("frontend-unit", "tests/fuzz/valid_programs.hpp"))


def load_lint():
    spec = importlib.util.spec_from_file_location("salus_lint_for_test", ROOT / "tools/lint.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@unittest.skipUnless(shutil.which(os.environ.get("SALUS_CLANGXX") or "clang++"), "clang++가 없다")
class LintTool(unittest.TestCase):
    """tools/lint.py를 작은 임시 소스로 돌린다. 켠 경고는 실패(1), 보류한 경고는 통과하되 --withheld에 세고, 컴파일
    오류와 컴파일러가 모르는 경고 이름은 경고와 구별해 환경 문제(2)로 낸다."""

    def setUp(self):
        self.lint = load_lint()
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.source = Path(scratch.name)

    def run_lint(self, code, *args):
        (self.source / "sample.cpp").write_text(code, encoding="utf-8")
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = self.lint.main(["--source-dir", str(self.source), "--workers", "1", *args])
        return rc, out.getvalue() + err.getvalue()

    def test_enabled_warning_fails_and_withheld_warning_is_only_counted(self):
        self.assertEqual(self.run_lint("int main() { return 0; }\n")[0], 0)
        rc, text = self.run_lint("int main() { double d = 1.5; return (int)d; }\n")
        self.assertEqual(rc, 1, text)
        self.assertIn("-Wold-style-cast", text)
        # -Wsign-conversion은 보류 목록에 있다. 검사는 통과하고 --withheld만 그 위치를 센다.
        signed = "unsigned f(int x) { return x; }\nint main() { return static_cast<int>(f(1)); }\n"
        self.assertEqual(self.run_lint(signed)[0], 0)
        rc, text = self.run_lint(signed, "--withheld")
        self.assertEqual(rc, 0)
        self.assertRegex(text, r"\n\s+1  -Wsign-conversion\n")

    def test_compile_errors_are_environment_errors_even_with_enabled_warnings(self):
        # 컴파일 오류를 경고 실패(1)로 세면 헤더가 빠진 환경이 소스의 결함처럼 보인다. 켠 경고가 함께 나와도 2다.
        for code in ("int main() { return }\n", "int main() { double d = 1.5; return (int)d + }\n"):
            with self.subTest(code=code):
                rc, text = self.run_lint(code)
                self.assertEqual(rc, 2, text)
                self.assertIn("컴파일 실패", text)

    def test_too_few_warnings_to_check_is_an_environment_error(self):
        # 기본 경고 셋이 빠지거나 켠 경고가 모두 이 컴파일러가 모르는 이름이면 사실상 아무것도 검사하지 않는다. 통과(0)로
        # 끝내면 그런 환경의 검사가 깨끗한 소스처럼 보인다.
        cases = (("BASE_WARNINGS", ("-Wall", "-Wextra")), ("ENABLED", ()), ("ENABLED", ("-Wsuch-warning-for-salus",)))
        for name, value in cases:
            with self.subTest(name=name, value=value):
                self.lint = load_lint()
                setattr(self.lint, name, value)
                rc, text = self.run_lint("int main() { return 0; }\n")
                self.assertEqual(rc, 2, text)
                self.assertIn("검사할 경고가 모자라다", text)

    def test_a_warning_name_the_compiler_does_not_know_is_reported_and_the_rest_still_checked(self):
        # 다른 판의 clang이 모르는 이름이 있어도 단계가 그 이름 때문에 멈추지 않고, 뺀 이름을 출력에 밝히며, 나머지
        # 켠 경고로는 지금처럼 실패한다. 특정 clang 판의 이름 목록에 묶이지 않도록 존재하지 않는 이름을 더해 본다.
        self.lint.ENABLED = (*self.lint.ENABLED, "-Wsuch-warning-for-salus")
        rc, text = self.run_lint("int main() { return 0; }\n")
        self.assertEqual(rc, 0, text)
        self.assertIn("이 컴파일러가 지원하지 않는 경고 1개(검사하지 않음): -Wsuch-warning-for-salus", text)
        rc, text = self.run_lint("int main() { double d = 1.5; return (int)d; }\n")
        self.assertEqual(rc, 1, text)
        self.assertIn("-Wold-style-cast", text)
        self.assertIn("-Wsuch-warning-for-salus", text)


if __name__ == "__main__":
    unittest.main()
