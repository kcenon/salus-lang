"""Run the source programs in the G2 draft through the current Salus CLI."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
PLAN = ROOT / "review/g2-coverage/plan.json"


class PrototypeObservations(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.source = Path(self.temp.name) / "probe.sal"

    def run_salus(self, command, *, combine=False):
        return subprocess.run(
            [str(BINARY), command, str(self.source)], text=True, timeout=10,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT if combine else subprocess.PIPE,
        )

    def check_source(self, program):
        self.source.write_text(program, encoding="utf-8")
        check = self.run_salus("check")
        self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""))

    def test_planned_source_programs(self):
        expected = {
            "argument-order": ["left", "right", "23"],
            "nested-call": ["inner", "outer", "7"],
        }
        cases = json.loads(PLAN.read_bytes())["cases"]
        sources = {case["id"]: case for case in cases if case["form"] == "salus"}
        self.assertEqual(set(sources), set(expected))
        for case_id, case in sources.items():
            with self.subTest(case=case_id):
                lines = expected[case_id]
                self.assertEqual(case["effects"], ["stdout:" + line for line in lines])
                self.assertEqual(case["outcome"], {"return": "unit"})
                self.check_source(case["input"])
                run = self.run_salus("run")
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (0, "\n".join(lines) + "\n", ""))

    def test_prototype_runtime_error_preserves_prior_effects_and_location(self):
        # This prototype-specific f64 probe is outside G2's integer panic corpus.
        self.check_source(
            'module probe.precision;\nfn main() {\n'
            '    io::println("first");\n    io::println("second");\n'
            '    let x = 7.0 / 0.0;\n    io::println("after");\n}\n'
        )
        run = self.run_salus("run", combine=True)
        self.assertEqual(run.returncode, 1)
        self.assertEqual(run.stdout.splitlines(),
                         ["first", "second", f"{self.source}:5:17: [E_RUNTIME] division by zero"])

    def test_registered_integer_panic_sites(self):
        self.assert_registered_panics((
            ("div-zero", "integer-div-zero", "divide", 4, 18, "/", "i32 division by zero"),
            ("overflow-add", "overflow", "checked-add", 4, 18, "+", "i32 overflow in `+`"),
        ))

    def test_registered_contract_sites(self):
        self.assert_registered_panics((
            ("precondition", "pre", "positive-input", 4, 5, "pre(", "precondition failed in `positive`"),
            ("postcondition", "post", "positive-result", 4, 5, "post(", "postcondition failed in `positive`"),
        ))

    def test_registered_array_bound(self):
        self.assert_registered_panics((
            ("out-of-bounds", "bounds", "read-index", 5, 11, "[", "array index out of bounds"),
        ))

    def test_registered_normal_and_unwind_drops(self):
        cases = {c["id"]: c for c in json.loads(PLAN.read_bytes())["cases"]}
        for case_id in ("drop-normal", "unwind-assert"):
            with self.subTest(case=case_id):
                case = cases[case_id]
                self.source = PLAN.parent / "sources" / (case_id + ".sal")
                panic = case_id == "unwind-assert"
                expected_points = ["mir.drop.unwind", "panic.assert"] if panic else ["mir.drop.normal"]
                self.assertEqual(case["points"], expected_points)
                if panic:
                    self.assertEqual(case["outcome"], {"panic": {"code": "assert", "site": "check-state"}})
                    line = self.source.read_text(encoding="utf-8").splitlines()[12]
                    self.assertTrue(line.startswith("assert(false)", 8))
                else:
                    self.assertEqual(case["outcome"], {"return": "unit"})
                checked = self.run_salus("check")
                self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                effects = case["effects"]
                self.assertTrue(all(e.startswith(("stdout:", "audit:")) for e in effects))
                stdout = "".join(e.removeprefix("stdout:") + "\n" for e in effects if e.startswith("stdout:"))
                audit = "".join(e + "\n" for e in effects if e.startswith("audit:"))
                ordered = "".join(e.removeprefix("stdout:") + "\n" for e in effects)
                diagnostic = f"{self.source}:13:9: [E_RUNTIME] assertion failed\n" if panic else ""
                run = self.run_salus("run")
                self.assertEqual((run.returncode, run.stdout, run.stderr), (int(panic), stdout, audit + diagnostic))
                merged = self.run_salus("run", combine=True)
                self.assertEqual((merged.returncode, merged.stdout), (int(panic), ordered + diagnostic))

    def assert_registered_panics(self, probes):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        for case_id, code, site, line, column, symbol, diagnostic in probes:
            with self.subTest(case=case_id):
                self.source = PLAN.parent / "sources" / (case_id + ".sal")
                source_line = self.source.read_text(encoding="utf-8").splitlines()[line - 1]
                self.assertTrue(source_line.startswith(symbol, column - 1))
                self.assertEqual(cases[case_id]["outcome"], {"panic": {"code": code, "site": site}})
                checked = self.run_salus("check")
                self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                run = self.run_salus("run")
                self.assertEqual(run.returncode, 1)
                self.assertEqual(run.stderr, f"{self.source}:{line}:{column}: [E_RUNTIME] {diagnostic}\n")
                effects = cases[case_id]["effects"]
                self.assertTrue(all(effect.startswith("stdout:") for effect in effects))
                self.assertEqual(run.stdout, "".join(effect.removeprefix("stdout:") + "\n" for effect in effects))
                combined = self.run_salus("run", combine=True)
                self.assertEqual((combined.returncode, combined.stdout), (1, run.stdout + run.stderr))

    def test_registered_branch_edges_and_return_values(self):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        # The probe prints the return value after the branch's own effects. main returns void.
        self.check_source((ROOT / "examples/branches.sal").read_text(encoding="utf-8"))
        run = self.run_salus("run")
        self.assertEqual((run.returncode, run.stderr), (0, ""))
        self.assertEqual(run.stdout, "then\nreturn=1\nelse\nreturn=-1\n")
        observations = iter(run.stdout.splitlines())
        for edge in ("true", "false"):
            with self.subTest(edge=edge):
                case = cases["branch-" + edge]
                self.assertEqual(case["points"], ["mir.branch." + edge])
                self.assertEqual(["stdout:" + next(observations)], case["effects"])
                result = next(observations)
                self.assertTrue(result.startswith("return="))
                self.assertEqual({"return": "i32:" + result.removeprefix("return=")}, case["outcome"])
        self.assertEqual(list(observations), [])


if __name__ == "__main__":
    unittest.main()
