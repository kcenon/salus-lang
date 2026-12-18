"""Track Z3 tests: Phase 2 borrow checker foundations (general &mut parameters and aliasing checks)."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class MutBorrowParamsTests(unittest.TestCase):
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

    def test_mut_borrow_of_move_capture_persists_across_calls(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "move_capture.sal",
                "module demo.move_capture;\n"
                "struct Token { id: i32; }\n"
                "fn step(p: &mut Token) -> i32 { p.id += 1; p.id }\n"
                "fn main() {\n"
                "    var y = Token { id: 0 };\n"
                "    var bump = move || { step(&mut y) };\n"
                "    io::println(bump());\n"
                "    io::println(bump());\n"
                "}\n",
            )
            self.assert_three_engines(src, "1\n2\n")

    def test_mut_struct_param_in_place_mutation_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "mut_counter.sal",
                "module demo.mut_counter;\n"
                "struct Counter {\n"
                "    count: i32;\n"
                "    fn bump(&mut self, delta: i32) {\n"
                "        self.count = self.count + delta;\n"
                "    }\n"
                "}\n"
                "fn increment(c: &mut Counter, n: i32) {\n"
                "    c.count = c.count + n;\n"
                "}\n"
                "fn forward_bump(c: &mut Counter) {\n"
                "    increment(c, 5);\n"
                "    c.bump(3);\n"
                "}\n"
                "fn transfer(from: &mut Counter, to: &mut Counter, amount: i32) {\n"
                "    from.count = from.count - amount;\n"
                "    to.count = to.count + amount;\n"
                "}\n"
                "fn main() {\n"
                "    var a = Counter { count: 10 };\n"
                "    var b = Counter { count: 2 };\n"
                "    increment(&mut a, 4);\n"
                "    forward_bump(&mut a);\n"
                "    transfer(&mut a, &mut b, 7);\n"
                "    io::println(a.count);\n"
                "    io::println(b.count);\n"
                "}\n",
            )
            # a: 10 + 4 + 5 + 3 - 7 = 15, b: 2 + 7 = 9
            self.assert_three_engines(src, "15\n9\n")

    def test_mut_vec_param_mutation_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "mut_vec.sal",
                "module demo.mut_vec;\n"
                "fn append_two(xs: &mut Vec<i32>, a: i32, b: i32) {\n"
                "    xs.push(a);\n"
                "    xs.push(b);\n"
                "}\n"
                "fn main() {\n"
                "    var nums = Vec::<i32>::new();\n"
                "    append_two(&mut nums, 11, 22);\n"
                "    io::println(nums.len());\n"
                "    io::println(nums[0] + nums[1]);\n"
                "}\n",
            )
            self.assert_three_engines(src, "2\n33\n")

    def test_mut_borrow_aliasing_and_immutability_rejected(self):
        cases = [
            (
                "immutable_binding",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn inc(c: &mut Counter) { c.count = c.count + 1; }\n"
                "fn main() {\n"
                "    let c = Counter { count: 1 };\n"
                "    inc(&mut c);\n"
                "}\n",
                "[E_BORROW]",
            ),
            (
                "double_mut_alias",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn swap_add(a: &mut Counter, b: &mut Counter) {\n"
                "    a.count = a.count + b.count;\n"
                "}\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    swap_add(&mut c, &mut c);\n"
                "}\n",
                "[E_BORROW]",
            ),
            (
                "shared_and_mut_alias",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn copy_into(src: &Counter, dst: &mut Counter) {\n"
                "    dst.count = src.count;\n"
                "}\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    copy_into(&c, &mut c);\n"
                "}\n",
                "[E_BORROW]",
            ),
            (
                "mut_and_shared_alias",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn copy_into(dst: &mut Counter, src: &Counter) {\n"
                "    dst.count = src.count;\n"
                "}\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    copy_into(&mut c, &c);\n"
                "}\n",
                "[E_BORROW]",
            ),
            (
                "shared_param_cannot_reborrow_mut",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn inc(c: &mut Counter) { c.count = c.count + 1; }\n"
                "fn bad(c: &Counter) { inc(&mut c); }\n"
                "fn main() {}\n",
                "[E_BORROW]",
            ),
            (
                "async_mut_param_rejected",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "async fn inc(c: &mut Counter) { c.count = c.count + 1; }\n"
                "fn main() {}\n",
                "[E_BORROW]",
            ),
            (
                "local_borrow_across_await_rejected",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "async fn tick() -> i32 { 1 }\n"
                "async fn bad() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r = &mut c;\n"
                "    let _ = tick().await;\n"
                "    r.count = 2;\n"
                "}\n"
                "fn main() {}\n",
                "[E_BORROW]",
            ),
            (
                "mut_arg_concurrent_field_read_rejected",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn bump(c: &mut Counter, delta: i32) { c.count = c.count + delta; }\n"
                "fn main() { var c = Counter { count: 1 }; bump(&mut c, c.count); }\n",
                "[E_BORROW]",
            ),
            (
                "mut_arg_across_await_rejected",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn bump(c: &mut Counter, delta: i32) { c.count = c.count + delta; }\n"
                "async fn tick() -> i32 { 1 }\n"
                "async fn bad() { var c = Counter { count: 1 }; bump(&mut c, tick().await); }\n"
                "fn main() {}\n",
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
