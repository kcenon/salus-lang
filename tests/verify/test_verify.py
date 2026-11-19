"""Run the user verification entry point from outside an isolated fixture checkout."""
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
    "examples/atomic.sal",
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
        for name in ("tools/verify.py", *SOURCES):
            dest = self.project / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, dest)
        self.compiler = self.project / "compiler/prototype"
        self.binary = self.compiler / "build/salus"
        self.binary.parent.mkdir(parents=True)
        self.binary.symlink_to(REAL_BINARY)
        (self.compiler / "Makefile").write_text("all:\n\t@:\n", encoding="utf-8")

    def report(self, *args, code=0, env=None):
        run = subprocess.run([sys.executable, "-IB", str(self.script), "--json", *args],
                             cwd=self.caller, capture_output=True, text=True, env=env, timeout=30)
        report = json.loads(run.stdout)
        self.assertEqual(run.stderr, "")
        self.assertEqual(run.returncode, code, (run.stdout, run.stderr))
        self.assertEqual(report["status"], {0: "passed", 1: "failed", 2: "error"}[code])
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
                    "array-read", "out-of-bounds", "drop-normal", "unwind-assert", "channel-ready",
                    "channel-suspend", "timeout-cancel", "atomic-before", "atomic-after",
                    "literal-range", "div-zero", "overflow-add",
                    "unit", "frame", "phi", "unit-fixed", "frame-fixed", "phi-fixed"}
        self.assertEqual((set(cases), len(result["cases"])), (expected, len(expected)))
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
                                   ("unit", ":5:22: [E_UNIT]"), ("frame", ":5:33: [E_SPACE]"),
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
        self.assertEqual(stages[1], {"id": "cli", "status": "passed", "tests": 1})
        self.assertEqual((stages[2]["id"], stages[2]["status"]), ("doccheck", "error"))

    def test_missing_rust_stops_full_mode_after_python_and_sanitizer(self):
        # Exercise orchestration cheaply using real one-test Python suites.
        suite = ("import sys, unittest\nclass Sample(unittest.TestCase):\n"
                 "    def test_one(self): self.assertTrue(True)\n"
                 "unittest.main(argv=[sys.argv[0]])\n")
        for name in ("tests/prototype/test_cli.py", "tests/doc/test_doccheck.py", "tests/doc/test_design_syntax.py",
                     "tests/m1/test_unit_oracle.py",
                     "tests/m2/test_equivalence.py", "tests/g2/test_coverage.py", "tests/g2/test_prototype.py",
                     "tests/g2/test_engines.py"):
            path = self.project / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(suite, encoding="utf-8")
        doccheck = self.project / "tools/doccheck/check.py"
        doccheck.parent.mkdir()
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
        env = dict(os.environ, PATH=str(commands), SALUS_CLANGXX=str(commands / "clang++"))
        missing = self.report("--full", code=2, env=env)["stages"][-1]
        self.assertEqual((missing["id"], missing["status"]), ("m1", "error"))
        self.assertIn("clang++", missing["detail"])
        (commands / "clang++").symlink_to(shutil.which("true"))
        result = self.report("--full", code=2, env=env)
        stages = result["stages"]
        self.assertEqual((stages[-1]["id"], stages[-1]["status"]), ("rust", "error"))
        self.assertIn("cargo", stages[-1]["detail"])
        self.assertTrue(all(s["status"] == "passed" for s in stages[:-1]))
        self.assertIn("sanitizer-cli", [s["id"] for s in stages])
        self.assertEqual(list(self.compiler.glob("build-verify-*")), [])


if __name__ == "__main__":
    unittest.main()
