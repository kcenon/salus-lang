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


if __name__ == "__main__":
    unittest.main()
