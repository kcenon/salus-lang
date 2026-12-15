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

    RECORDS = """module demo.references;
struct Item {
    id: i32;
    fn add(&mut self) { self.id += 1; }
    fn plus(&self, n: i32) -> i32 { self.id + n }
}
struct Pair {
    left: Item;
    right: Item;
    fn first(&self) -> &Item { &self.left }
}
fn view(p: &Pair) -> &Pair { p }
fn identity(p: &Item) -> &Item { p }
fn step(x: &mut Item) -> i32 { x.id += 1; x.id }
"""

    def test_inferred_shared_result_cannot_mutate_the_caller(self):
        source = self.RECORDS + """fn change(p: &Pair) {
    var q = view(p);
    let x = &mut q.left;
    x.id = 77;
}
fn main() {
    let a = Pair { left: Item { id: 1 }, right: Item { id: 2 } };
    change(&a);
    io::println(a.left.id);
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "change.sal", source)
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    result = self.run_salus("run", "--engine", engine, str(src))
                    self.assertEqual((result.returncode, result.stdout), (1, ""))
                    self.assertIn("[E_BORROW] a local reference binding", result.stderr)

    def test_shared_results_require_a_plain_immutable_binding(self):
        cases = {
            "method": "var q = p.first(); q.add();",
            "block": "var q = { view(p) }; q.left.add();",
            "match": "var q = match true { true => view(p), false => view(p) };",
            "loop": "var q = loop { break view(p); };",
            "pattern": "var q = view(p) else { return; }; q.left.add();",
            "alternatives": "let q | q = view(p); io::println(q.left.id);",
            "conditional": "if let q = view(p) { io::println(q.left.id); }",
            "while": "while let q = view(p) { io::println(q.left.id); break; }",
            "repeat": "let q = [view(p); 1];",
        }
        with tempfile.TemporaryDirectory() as td:
            for name, body in cases.items():
                with self.subTest(case=name):
                    source = self.RECORDS + "fn f(p: &Pair) { " + body + " }\nfn main() {}\n"
                    src = self.write_case(Path(td), name + ".sal", source)
                    result = self.run_salus("check", str(src))
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("[E_BORROW]", result.stderr)

    def test_shared_returns_support_reads_and_disjoint_changes(self):
        source = self.RECORDS + """fn main() {
    var p = Pair { left: Item { id: 1 }, right: Item { id: 2 } };
    let alias = if true { view(&p) } else { view(&p) };
    io::println(alias.left.id);
    p.left.add();
    io::println(p.first().id);
    io::println(view(&p).left.plus(3));
    io::println(identity(&p.left).plus(step(&mut p.right)));
    let _ = view(&p);
    p.left.add();
    io::println(p.left.id);
    io::println(p.right.id);
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "reads.sal", source)
            self.assert_three_engines(src, "1\n2\n5\n5\n3\n3\n")

    def test_repl_does_not_retain_inferred_references(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "session.sal", self.RECORDS + "fn main() {}\n")
            cells = ("let a = Pair { left: Item { id: 1 }, right: Item { id: 2 } };\n"
                     "let b = view(&a);\na.left.id\n:quit\n")
            result = subprocess.run([str(SALUS), "repl", str(src)], input=cells,
                                    capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "a : Pair\n1\n")
            self.assertIn("[E_BORROW]", result.stderr)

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
