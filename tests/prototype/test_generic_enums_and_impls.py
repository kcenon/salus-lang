"""Track L2 tests: generic enums (enum Either<L, R>), generic destructors, and generic impl blocks."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class GenericEnumsAndImplsTests(unittest.TestCase):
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

    def test_generic_enum_either_and_maybe_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "generic_enum.sal",
                "module demo.generic_enum;\n"
                "enum Either<L, R> {\n"
                "    Left(L),\n"
                "    Right(R),\n"
                "}\n"
                "enum Maybe<T> {\n"
                "    Just(T),\n"
                "    Nothing,\n"
                "}\n"
                "fn describe(e: Either<i32, str>) -> i32 {\n"
                "    match e {\n"
                "        Either::Left(n) => n * 2,\n"
                "        Either::Right(s) => text::byte_len(s),\n"
                "    }\n"
                "}\n"
                "fn main() {\n"
                "    let a = Either::<i32, str>::Left(21);\n"
                "    let b = Either::<i32, str>::Right(\"salus\");\n"
                "    let m1 = Maybe::<i32>::Just(9);\n"
                "    let m2 = Maybe::<i32>::Nothing;\n"
                "    io::println(describe(a));\n"
                "    io::println(describe(b));\n"
                "    match m1 {\n"
                "        Maybe::Just(v) => io::println(v),\n"
                "        Maybe::Nothing => io::println(0),\n"
                "    }\n"
                "    match m2 {\n"
                "        Maybe::Just(v) => io::println(v),\n"
                "        Maybe::Nothing => io::println(-1),\n"
                "    }\n"
                "}\n",
            )
            self.assert_three_engines(src, "42\n5\n9\n-1\n")

    def test_generic_enum_non_exhaustive_match_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "non_exhaustive.sal",
                "module m;\n"
                "enum Either<L, R> { Left(L), Right(R) }\n"
                "fn main() {\n"
                "    let e = Either::<i32, bool>::Left(1);\n"
                "    match e {\n"
                "        Either::Left(x) => io::println(x),\n"
                "    }\n"
                "}\n",
            )
            res = self.run_salus("check", str(src))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_MATCH", res.stderr)

    def test_generic_struct_destructor_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "generic_dtor.sal",
                "module demo.generic_dtor;\n"
                "struct Guard<T> {\n"
                "    tag: str;\n"
                "    value: T;\n"
                "    ~Guard() {\n"
                "        trace::audit(self.tag);\n"
                "    }\n"
                "}\n"
                "fn main() {\n"
                "    let g1 = Guard::<i32> { tag: \"drop-int\", value: 10 };\n"
                "    let g2 = Guard::<bool> { tag: \"drop-bool\", value: true };\n"
                "    io::println(g1.value);\n"
                "    io::println(g2.value);\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "10\ntrue\n",
                "audit:drop-bool\naudit:drop-int\n",
            )

    def test_generic_concept_impl_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "generic_impl.sal",
                "module demo.generic_impl;\n"
                "concept Tagable {\n"
                "    fn tag(&self) -> str;\n"
                "}\n"
                "struct Envelope<T> {\n"
                "    label: str;\n"
                "    payload: T;\n"
                "}\n"
                "impl<T> Tagable for Envelope<T> {\n"
                "    fn tag(&self) -> str { self.label }\n"
                "}\n"
                "fn print_tag<X: Tagable>(item: &X) {\n"
                "    io::println(item.tag());\n"
                "}\n"
                "fn main() {\n"
                "    let e1 = Envelope::<i32> { label: \"dose\", payload: 5 };\n"
                "    let e2 = Envelope::<bool> { label: \"alarm\", payload: false };\n"
                "    print_tag(&e1);\n"
                "    print_tag(&e2);\n"
                "}\n",
            )
            self.assert_three_engines(src, "dose\nalarm\n")


if __name__ == "__main__":
    unittest.main()
