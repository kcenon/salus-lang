"""Track L5 tests: Option/Result/Vec combinators and concept associated types."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class CombinatorsAndAssocTypesTests(unittest.TestCase):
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

    def test_option_and_result_map_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "opt_res_map.sal",
                "module demo.opt_res_map;\n"
                "struct ErrCode { code: i32; }\n"
                "struct Tag {\n"
                "    v: i32;\n"
                "    ~Tag() { trace::audit(\"drop-tag\"); }\n"
                "}\n"
                "fn main() {\n"
                "    let factor: i32 = 3;\n"
                "    let a: i32? = Some(14);\n"
                "    let b: i32? = None;\n"
                "    let a2 = a.map(move |x: i32| x * factor);\n"
                "    let b2 = b.map(move |x: i32| x * factor);\n"
                "    io::println(a2 ?? 0);\n"
                "    io::println(b2 ?? -1);\n"
                "    let c: i32? = Some(14);\n"
                "    let tagged = c.map(|x| Tag { v: x + 1 });\n"
                "    match tagged {\n"
                "        Some(t) => io::println(t.v),\n"
                "        None => io::println(0),\n"
                "    }\n"
                "    let ok_v: Result<i32, ErrCode> = Ok(20);\n"
                "    let err_v: Result<i32, ErrCode> = Err(ErrCode { code: 404 });\n"
                "    let ok2 = ok_v.map(|x| x + 5);\n"
                "    let err2 = err_v.map(|x| x + 5);\n"
                "    match ok2 {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                "    match err2 {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "42\n-1\n15\n25\n404\n",
                "audit:drop-tag\n",
            )

    def test_vec_map_and_filter_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "vec_comb.sal",
                "module demo.vec_comb;\n"
                "fn main() {\n"
                "    var nums: Vec<i32> = Vec::<i32>::new();\n"
                "    nums.push(5);\n"
                "    nums.push(12);\n"
                "    nums.push(8);\n"
                "    nums.push(20);\n"
                "    let threshold: i32 = 10;\n"
                "    let big = nums.filter(move |x: i32| x > threshold);\n"
                "    let doubled = big.map(|x| x * 2);\n"
                "    io::println(nums.len());\n"
                "    io::println(big.len());\n"
                "    io::println(doubled.len());\n"
                "    var sum: i32 = 0;\n"
                "    for v in &doubled { sum = sum + v; }\n"
                "    io::println(sum);\n"
                "}\n",
            )
            self.assert_three_engines(src, "4\n2\n2\n64\n")

    def test_concept_associated_types_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "assoc_types.sal",
                "module demo.assoc_types;\n"
                "concept Container {\n"
                "    type Item;\n"
                "    fn first(&self) -> Self::Item;\n"
                "}\n"
                "struct IntBox { value: i32; }\n"
                "impl Container for IntBox {\n"
                "    type Item = i32;\n"
                "    fn first(&self) -> Self::Item { self.value }\n"
                "}\n"
                "struct BoolBox { flag: bool; }\n"
                "impl Container for BoolBox {\n"
                "    type Item = bool;\n"
                "    fn first(&self) -> Self::Item { self.flag }\n"
                "}\n"
                "fn extract<T: Container>(c: &T) -> T::Item {\n"
                "    c.first()\n"
                "}\n"
                "fn main() {\n"
                "    let ib = IntBox { value: 77 };\n"
                "    let bb = BoolBox { flag: true };\n"
                "    io::println(extract(&ib));\n"
                "    io::println(extract(&bb));\n"
                "}\n",
            )
            self.assert_three_engines(src, "77\ntrue\n")

    def test_concept_associated_type_errors(self):
        cases = [
            (
                "missing_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { fn first(&self) -> i32 { self.v } }\n"
                "fn main() {}\n",
                "E_TYPE",
            ),
            (
                "unknown_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; type Extra = bool; fn first(&self) -> Self::Item { self.v } }\n"
                "fn main() {}\n",
                "E_NAME",
            ),
            (
                "wrong_return_for_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; fn first(&self) -> bool { true } }\n"
                "fn main() {}\n",
                "E_TYPE",
            ),
            (
                "duplicate_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; type Item = i32; fn first(&self) -> Self::Item { self.v } }\n"
                "fn main() {}\n",
                "E_NAME",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, expected in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(expected, res.stderr)


if __name__ == "__main__":
    unittest.main()
