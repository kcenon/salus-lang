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

    def test_derive_clone_containers_nested_and_generic_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "derive_clone_full.sal",
                "module demo.derive_clone_full;\n"
                "#[derive(Clone)]\n"
                "struct Leaf {\n"
                "    label: String;\n"
                "    count: i32;\n"
                "}\n"
                "#[derive(Clone)]\n"
                "struct Bag<T> {\n"
                "    items: Vec<T>;\n"
                "    note: Option<String>;\n"
                "    shared: Arc<String>;\n"
                "    inner: Leaf;\n"
                "}\n"
                "fn main() {\n"
                "    var v1: Vec<String> = Vec::<String>::new();\n"
                "    v1.push(String::from(\"alpha\"));\n"
                "    let v2 = v1.clone();\n"
                "    v1.push(String::from(\"beta\"));\n"
                "    let b1 = Bag::<String> {\n"
                "        items: v2,\n"
                "        note: Some(String::from(\"ok\")),\n"
                "        shared: Arc::new(String::from(\"arc-v\")),\n"
                "        inner: Leaf { label: String::from(\"leaf\"), count: 7 },\n"
                "    };\n"
                "    let b2 = b1.clone();\n"
                "    let o1: Option<String> = Some(String::from(\"opt\"));\n"
                "    let o2 = o1.clone();\n"
                "    io::println(f\"{v1.len()}:{b1.items.len()}:{b2.items[0]}:{b2.inner.label}:{b2.inner.count}:{b2.note ?? String::from(\"none\")}:{o2 ?? String::from(\"no\")}\");\n"
                "}\n",
            )
            self.assert_three_engines(src, "2:1:alpha:leaf:7:ok:opt\n")

            bad = self.write_case(
                Path(td),
                "non_clone_vec.sal",
                "module m;\n"
                "struct NonClone { c: Cell<i32>; }\n"
                "fn main() {\n"
                "    var xs: Vec<NonClone> = Vec::<NonClone>::new();\n"
                "    xs.push(NonClone { c: Cell::new(1) });\n"
                "    let _y = xs.clone();\n"
                "}\n",
            )
            res = self.run_salus("check", str(bad))
            self.assertEqual(res.returncode, 1, res.stderr)
            self.assertIn("[E_MOVE]", res.stderr)

    def test_concrete_partial_swapped_and_cross_file_impls(self):
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            self.write_case(
                td_path,
                "ext_target.sal",
                "module ext_target;\n"
                "export struct RemoteBox {\n"
                "    export val: i32;\n"
                "}\n",
            )
            src = self.write_case(
                td_path,
                "impl_variants.sal",
                "module demo.impl_variants;\n"
                "import ext_target;\n"
                "concept Show {\n"
                "    fn show(&self) -> str;\n"
                "}\n"
                "struct Box<T> {\n"
                "    v: T;\n"
                "}\n"
                "impl Show for Box<i32> {\n"
                "    fn show(&self) -> str { \"box-i32\" }\n"
                "}\n"
                "impl Show for Box<String> {\n"
                "    fn show(&self) -> str { \"box-str\" }\n"
                "}\n"
                "struct Pair<X, Y> {\n"
                "    left: X;\n"
                "    right: Y;\n"
                "}\n"
                "impl<A, B> Show for Pair<B, A> {\n"
                "    fn show(&self) -> str { \"pair-swapped\" }\n"
                "}\n"
                "impl Show for ext_target::RemoteBox {\n"
                "    fn show(&self) -> str { \"remote\" }\n"
                "}\n"
                "fn render<T: Show>(item: &T) -> str { item.show() }\n"
                "fn main() {\n"
                "    let bi = Box::<i32> { v: 1 };\n"
                "    let bs = Box::<String> { v: String::from(\"s\") };\n"
                "    let pr = Pair::<i32, bool> { left: 2, right: true };\n"
                "    let rb = ext_target::RemoteBox { val: 9 };\n"
                "    io::println(f\"{render(&bi)}:{render(&bs)}:{render(&pr)}:{render(&rb)}\");\n"
                "}\n",
            )
            self.assert_three_engines(src, "box-i32:box-str:pair-swapped:remote\n")

            partial_bad = self.write_case(
                td_path,
                "partial_mismatch.sal",
                "module m;\n"
                "concept OnlyI32Right { fn ok(&self) -> i32; }\n"
                "struct Pair<X, Y> { a: X; b: Y; }\n"
                "impl<T> OnlyI32Right for Pair<T, i32> { fn ok(&self) -> i32 { self.b } }\n"
                "fn check<P: OnlyI32Right>(p: &P) -> i32 { p.ok() }\n"
                "fn main() {\n"
                "    let bad = Pair::<bool, String> { a: true, b: String::from(\"no\") };\n"
                "    io::println(check(&bad));\n"
                "}\n",
            )
            r_bad = self.run_salus("check", str(partial_bad))
            self.assertEqual(r_bad.returncode, 1, r_bad.stderr)
            self.assertIn("[E_TYPE]", r_bad.stderr)


if __name__ == "__main__":
    unittest.main()
