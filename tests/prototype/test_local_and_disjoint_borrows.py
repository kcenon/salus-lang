"""Track L3 tests: local &T/&mut T bindings, disjoint field borrows, and borrow exclusivity."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class LocalAndDisjointBorrowsTests(unittest.TestCase):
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

    def test_local_shared_and_mut_ref_bindings_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "local_refs.sal",
                "module demo.local_refs;\n"
                "struct Counter {\n"
                "    count: i32;\n"
                "    fn add(&mut self, n: i32) { self.count = self.count + n; }\n"
                "    ~Counter() { trace::audit(\"drop-counter\"); }\n"
                "}\n"
                "fn bump(c: &mut Counter) { c.count = c.count + 1; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 10 };\n"
                "    {\n"
                "        let r: &Counter = &c;\n"
                "        let r2 = &c;\n"
                "        io::println(r.count + r2.count);\n"
                "    }\n"
                "    {\n"
                "        let mr: &mut Counter = &mut c;\n"
                "        mr.count = mr.count + 5;\n"
                "        mr.add(2);\n"
                "        bump(mr);\n"
                "    }\n"
                "    io::println(c.count);\n"
                "}\n",
            )
            # r+r2=20, c=10+5+2+1=18, destructor runs EXACTLY ONCE (no double drop!)
            self.assert_three_engines(src, "20\n18\n", "audit:drop-counter\n")

    def test_disjoint_field_mut_borrows_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "disjoint_fields.sal",
                "module demo.disjoint;\n"
                "struct CellBox { value: i32; }\n"
                "struct PairBox { left: CellBox; right: CellBox; }\n"
                "fn transfer(src: &mut CellBox, dst: &mut CellBox, n: i32) {\n"
                "    src.value = src.value - n;\n"
                "    dst.value = dst.value + n;\n"
                "}\n"
                "fn main() {\n"
                "    var p = PairBox { left: CellBox { value: 20 }, right: CellBox { value: 5 } };\n"
                "    transfer(&mut p.left, &mut p.right, 6);\n"
                "    {\n"
                "        let ml = &mut p.left;\n"
                "        let mr = &mut p.right;\n"
                "        ml.value = ml.value + 1;\n"
                "        mr.value = mr.value + 2;\n"
                "    }\n"
                "    io::println(p.left.value);\n"
                "    io::println(p.right.value);\n"
                "}\n",
            )
            # left: 20 - 6 + 1 = 15, right: 5 + 6 + 2 = 13
            self.assert_three_engines(src, "15\n13\n")

    def test_borrow_exclusivity_violations_rejected(self):
        cases = [
            (
                "mutate_owner_while_shared_borrowed",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r = &c;\n"
                "    c = Counter { count: 2 };\n"
                "    io::println(r.count);\n"
                "}\n",
                ":6:5: [E_BORROW]",
            ),
            (
                "second_mut_borrow_while_mut_borrowed",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let m1 = &mut c;\n"
                "    let m2 = &mut c;\n"
                "    io::println(m1.count + m2.count);\n"
                "}\n",
                ":6:19: [E_BORROW]",
            ),
            (
                "shared_borrow_while_mut_borrowed",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let m1 = &mut c;\n"
                "    let r1 = &c;\n"
                "    io::println(m1.count + r1.count);\n"
                "}\n",
                ":6:15: [E_BORROW]",
            ),
            (
                "overlapping_same_field_call",
                "module m;\n"
                "struct CellBox { value: i32; }\n"
                "struct PairBox { left: CellBox; right: CellBox; }\n"
                "fn transfer(a: &mut CellBox, b: &mut CellBox) { a.value = b.value; }\n"
                "fn main() {\n"
                "    var p = PairBox { left: CellBox { value: 1 }, right: CellBox { value: 2 } };\n"
                "    transfer(&mut p.left, &mut p.left);\n"
                "}\n",
                "[E_BORROW]",
            ),
            (
                "overlapping_parent_and_child_field_call",
                "module m;\n"
                "struct CellBox { value: i32; }\n"
                "struct PairBox { left: CellBox; right: CellBox; }\n"
                "fn bad(p: &PairBox, c: &mut CellBox) { c.value = p.left.value; }\n"
                "fn main() {\n"
                "    var p = PairBox { left: CellBox { value: 1 }, right: CellBox { value: 2 } };\n"
                "    bad(&p, &mut p.left);\n"
                "}\n",
                "[E_BORROW]",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, expected in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertEqual(res.returncode, 1, f"{name} should fail: {res.stderr}")
                    self.assertIn(expected, res.stderr)


if __name__ == "__main__":
    unittest.main()
