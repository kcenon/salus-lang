"""Track Z2 tests: multi-parameter generics (struct Pair<A, B>, fn <T, U>) and concept bounds."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class MultiParamGenericsTests(unittest.TestCase):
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

    def assert_three_engines(self, path: Path, expected_out: str):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)
                self.assertEqual(res.stderr, "")

    def test_generic_pair_struct_and_methods_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "pair.sal",
                "module demo.pair;\n"
                "struct Pair<A, B> {\n"
                "    first: A;\n"
                "    second: B;\n"
                "    fn get_first(&self) -> A { self.first }\n"
                "    fn get_second(&self) -> B { self.second }\n"
                "}\n"
                "fn main() {\n"
                "    let p = Pair::<i32, str> { first: 42, second: \"mg\" };\n"
                "    let q: Pair<bool, f64> = Pair::<bool, f64> { first: true, second: 3.5 };\n"
                "    io::println(p.get_first());\n"
                "    io::println(p.get_second());\n"
                "    io::println(q.get_first());\n"
                "    io::println(q.get_second());\n"
                "}\n",
            )
            self.assert_three_engines(src, "42\nmg\ntrue\n3.5\n")

    def test_nested_multi_param_generic_structs_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "nested.sal",
                "module demo.nested;\n"
                "struct Pair<A, B> {\n"
                "    first: A;\n"
                "    second: B;\n"
                "}\n"
                "fn main() {\n"
                "    let inner = Pair::<i32, bool> { first: 7, second: true };\n"
                "    let outer: Pair<Pair<i32, bool>, str> = Pair::<Pair<i32, bool>, str> {\n"
                "        first: inner,\n"
                "        second: \"ok\",\n"
                "    };\n"
                "    io::println(outer.first.first);\n"
                "    io::println(outer.first.second);\n"
                "    io::println(outer.second);\n"
                "}\n",
            )
            self.assert_three_engines(src, "7\ntrue\nok\n")

    def test_multi_param_generic_free_functions_inferred_and_turbofish(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "swap.sal",
                "module demo.swap;\n"
                "struct Pair<A, B> {\n"
                "    first: A;\n"
                "    second: B;\n"
                "}\n"
                "struct Triple<A, B, C> {\n"
                "    a: A;\n"
                "    b: B;\n"
                "    c: C;\n"
                "}\n"
                "fn swap<A, B>(a: A, b: B) -> Pair<B, A> {\n"
                "    Pair::<B, A> { first: b, second: a }\n"
                "}\n"
                "fn make_triple<A, B, C>(a: A, b: B, c: C) -> Triple<A, B, C> {\n"
                "    Triple::<A, B, C> { a: a, b: b, c: c }\n"
                "}\n"
                "fn main() {\n"
                "    let s1 = swap(10, \"alpha\");\n"
                "    let s2 = swap::<bool, i32>(false, 99);\n"
                "    let t = make_triple::<i32, bool, str>(1, true, \"tri\");\n"
                "    io::println(s1.first);\n"
                "    io::println(s1.second);\n"
                "    io::println(s2.first);\n"
                "    io::println(s2.second);\n"
                "    io::println(t.a);\n"
                "    io::println(t.b);\n"
                "    io::println(t.c);\n"
                "}\n",
            )
            self.assert_three_engines(src, "alpha\n10\n99\nfalse\n1\ntrue\ntri\n")

    def test_concept_bounded_multi_param_generic_functions(self):
        with tempfile.TemporaryDirectory() as td:
            ok_src = self.write_case(
                Path(td),
                "bounded_ok.sal",
                "module demo.bounded;\n"
                "concept Scoreable {\n"
                "    fn score(&self) -> i32;\n"
                "}\n"
                "concept Named {\n"
                "    fn label(&self) -> str;\n"
                "}\n"
                "struct Vital {\n"
                "    value: i32;\n"
                "}\n"
                "struct Tag {\n"
                "    text: str;\n"
                "}\n"
                "impl Scoreable for Vital {\n"
                "    fn score(&self) -> i32 { self.value }\n"
                "}\n"
                "impl Named for Tag {\n"
                "    fn label(&self) -> str { self.text }\n"
                "}\n"
                "fn report<T: Scoreable, U: Named>(v: &T, t: &U) -> i32 {\n"
                "    io::println(t.label());\n"
                "    v.score()\n"
                "}\n"
                "fn main() {\n"
                "    let v = Vital { value: 98 };\n"
                "    let t = Tag { text: \"spo2\" };\n"
                "    io::println(report(&v, &t));\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "spo2\n98\n")

            bad_src = self.write_case(
                Path(td),
                "bounded_bad.sal",
                "module demo.bounded_bad;\n"
                "concept Scoreable {\n"
                "    fn score(&self) -> i32;\n"
                "}\n"
                "concept Named {\n"
                "    fn label(&self) -> str;\n"
                "}\n"
                "struct Vital {\n"
                "    value: i32;\n"
                "}\n"
                "impl Scoreable for Vital {\n"
                "    fn score(&self) -> i32 { self.value }\n"
                "}\n"
                "fn report<T: Scoreable, U: Named>(v: &T, t: &U) -> i32 {\n"
                "    v.score()\n"
                "}\n"
                "fn main() {\n"
                "    let v = Vital { value: 98 };\n"
                "    let _ = report(&v, &v);\n"
                "}\n",
            )
            res = self.run_salus("check", str(bad_src))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_TYPE", res.stderr)
            self.assertIn("does not implement concept `Named`", res.stderr)

    def test_multi_param_generic_diagnostics(self):
        cases = [
            (
                "struct_too_few",
                "module m;\nstruct Pair<A, B> { a: A; b: B; }\n"
                "fn main() { let _: Pair<i32> = Pair::<i32, i32> { a: 1, b: 2 }; }\n",
                "expects 2 type argument(s), got 1",
            ),
            (
                "struct_too_many",
                "module m;\nstruct Pair<A, B> { a: A; b: B; }\n"
                "fn main() { let _ = Pair::<i32, bool, str> { a: 1, b: true }; }\n",
                "expects 2 type argument(s), got 3",
            ),
            (
                "fn_turbofish_arity",
                "module m;\nfn first<A, B>(a: A, b: B) -> A { a }\n"
                "fn main() { let _ = first::<i32>(1, 2); }\n",
                "expects 2 type argument(s), got 1",
            ),
            (
                "dup_struct_param",
                "module m;\nstruct Bad<T, T> { a: T; }\nfn main() {}\n",
                "duplicate struct type parameter",
            ),
            (
                "dup_fn_param",
                "module m;\nfn bad<T, T>(x: T) -> T { x }\nfn main() {}\n",
                "duplicate function type parameter",
            ),
            (
                "unknown_bound",
                "module m;\nfn bad<T: NoSuchConcept>(x: T) -> T { x }\nfn main() {}\n",
                "unknown type bound",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(needle, res.stderr)


if __name__ == "__main__":
    unittest.main()
