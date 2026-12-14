"""Track L4 tests: returning &T references with lifetime safety and definition-site concept checking."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class RefReturnsAndConceptCheckTests(unittest.TestCase):
    def run_salus(self, *args):
        return subprocess.run(
            [str(SALUS), *args],
            capture_output=True,
            text=True,
            timeout=60,
        )

    def write_case(self, tmp: Path, name: str, code: str) -> Path:
        path = tmp / name
        path.write_text(code, encoding="utf-8")
        return path

    def assert_three_engines(self, path: Path, expected_out: str, expected_err: str = ""):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)
                self.assertEqual(res.stderr, expected_err)

    def test_returning_shared_struct_ref_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "ref_return.sal",
                "module demo.ref_return;\n"
                "struct Metric {\n"
                "    value: i32;\n"
                "    ~Metric() { trace::audit(\"drop-metric\"); }\n"
                "}\n"
                "struct Record {\n"
                "    primary: Metric;\n"
                "    fn get_primary(&self) -> &Metric { &self.primary }\n"
                "}\n"
                "fn pick_first(a: &Metric, b: &Metric) -> &Metric {\n"
                "    if a.value >= b.value { return a; }\n"
                "    b\n"
                "}\n"
                "fn main() {\n"
                "    let m1 = Metric { value: 120 };\n"
                "    let m2 = Metric { value: 80 };\n"
                "    let winner: &Metric = pick_first(&m1, &m2);\n"
                "    let rec = Record { primary: Metric { value: 99 } };\n"
                "    let p: &Metric = rec.get_primary();\n"
                "    io::println(winner.value);\n"
                "    io::println(p.value);\n"
                "}\n",
            )
            # 3 Metric objects created (m1, m2, rec.primary) => exactly 3 drops (zero double-drop!)
            self.assert_three_engines(
                src,
                "120\n99\n",
                "audit:drop-metric\naudit:drop-metric\naudit:drop-metric\n",
            )

    def test_dangling_local_ref_return_rejected(self):
        cases = [
            (
                "return_ref_to_local_tail",
                "module m;\n"
                "struct Boxed { v: i32; }\n"
                "fn bad(other: &Boxed) -> &Boxed {\n"
                "    let local = Boxed { v: other.v };\n"
                "    &local\n"
                "}\n"
                "fn main() {}\n",
                "E_BORROW",
            ),
            (
                "return_ref_to_local_stmt",
                "module m;\n"
                "struct Boxed { v: i32; }\n"
                "fn bad(other: &Boxed) -> &Boxed {\n"
                "    let local = Boxed { v: other.v };\n"
                "    return &local;\n"
                "}\n"
                "fn main() {}\n",
                "E_BORROW",
            ),
            (
                "return_alias_to_local",
                "module m;\n"
                "struct Boxed { v: i32; }\n"
                "fn bad(other: &Boxed) -> &Boxed {\n"
                "    let local = Boxed { v: other.v };\n"
                "    let alias = &local;\n"
                "    alias\n"
                "}\n"
                "fn main() {}\n",
                "E_BORROW",
            ),
            (
                "return_ref_without_input_borrow",
                "module m;\n"
                "struct Boxed { v: i32; }\n"
                "fn bad() -> &Boxed {\n"
                "    let local = Boxed { v: 1 };\n"
                "    &local\n"
                "}\n"
                "fn main() {}\n",
                "E_TYPE",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, expected in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(expected, res.stderr)

    def test_definition_site_concept_bound_checking_even_when_uncalled(self):
        cases = [
            (
                "unknown_concept_method",
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn uncalled<T: Scoreable>(x: &T) -> i32 {\n"
                "    x.nonexistent()\n"
                "}\n"
                "fn main() {}\n",
                "not declared on concept `Scoreable`",
            ),
            (
                "wrong_concept_method_arity",
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn uncalled<T: Scoreable>(x: &T) -> i32 {\n"
                "    x.score(1, 2)\n"
                "}\n"
                "fn main() {}\n",
                "expects 0 argument(s), got 2",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn("E_TYPE", res.stderr)
                    self.assertIn(needle, res.stderr)


if __name__ == "__main__":
    unittest.main()
