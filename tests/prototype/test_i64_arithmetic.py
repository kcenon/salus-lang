"""Tests for Unit C1 (#211): checked i64 arithmetic parity across AST, MIR, and LLVM native."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class I64ArithmeticTests(unittest.TestCase):
    def _run_all_engines(self, source: str) -> tuple[subprocess.CompletedProcess, subprocess.CompletedProcess, subprocess.CompletedProcess]:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "prog.sal"
            exe = tmp_path / "prog"
            src.write_text(source, encoding="utf-8")

            ast = subprocess.run([str(SALUS), "run", "--engine", "ast", str(src)], capture_output=True, text=True)
            mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(src)], capture_output=True, text=True)
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(src)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"native build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            return ast, mir, nat

    def test_i64_arithmetic_and_const_folding_three_engines(self) -> None:
        src = """\
module i64_arith;

const BASE: i64 = 1000000000000 + 250000000000;
const SCALED: i64 = BASE * 4;

fn main() -> i32 {
    let a: i64 = 5000000000;
    let b: i64 = 2000000000;
    let sum: i64 = a + b;
    let diff: i64 = a - b;
    let prod: i64 = 3000000 * 4000000;
    let quot: i64 = prod / 1000000;
    let rem: i64 = prod % 97;
    let neg: i64 = -diff;
    let lit_rhs: i64 = a + 42;
    let lit_lhs: i64 = 42 + a;

    var acc: i64 = 10000000000;
    acc += 5000000000;
    acc -= 2000000000;
    acc *= 2;
    acc /= 13;
    acc %= 1000;

    if SCALED != 5000000000000 { return 1; }
    if sum != 7000000000 { return 2; }
    if diff != 3000000000 { return 3; }
    if prod != 12000000000000 { return 4; }
    if quot != 12000000 { return 5; }
    if rem != 18 { return 6; }
    if neg != -3000000000 { return 7; }
    if lit_rhs != 5000000042 { return 9; }
    if lit_lhs != 5000000042 { return 10; }
    if acc != 0 { return 11; }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""
        ast, mir, nat = self._run_all_engines(src)
        self.assertEqual(ast.returncode, 0, f"AST failed: {ast.stderr}")
        self.assertIn("SALUS_TEST_OK", ast.stdout, f"AST assertions failed: {ast.stdout}")
        self.assertEqual(mir.returncode, 0, f"MIR failed: {mir.stderr}")
        self.assertIn("SALUS_TEST_OK", mir.stdout, f"MIR assertions failed: {mir.stdout}")
        self.assertEqual(nat.returncode, 0, f"Native failed: {nat.stderr}")
        self.assertIn("SALUS_TEST_OK", nat.stdout, f"Native assertions failed: {nat.stdout}")

    def test_i64_overflow_and_div_zero_traps_three_engines(self) -> None:
        cases = [
            ("add_overflow", "let x: i64 = 9223372036854775807; let y: i64 = x + 1;", "i64 overflow in `+`"),
            ("sub_overflow", "let x: i64 = -9223372036854775808; let y: i64 = x - 1;", "i64 overflow in `-`"),
            ("mul_overflow", "let x: i64 = 4000000000000; let y: i64 = x * x;", "i64 overflow in `*`"),
            ("div_zero", "let x: i64 = 100; let z: i64 = 0; let y: i64 = x / z;", "i64 division by zero"),
            ("rem_zero", "let x: i64 = 100; let z: i64 = 0; let y: i64 = x % z;", "i64 division by zero"),
            ("div_min_neg1", "let x: i64 = -9223372036854775808; let z: i64 = -1; let y: i64 = x / z;", "i64 overflow in `/`"),
            ("neg_min", "let x: i64 = -9223372036854775808; let y: i64 = -x;", "i64 overflow in `-`"),
        ]
        for name, body, expected_msg in cases:
            with self.subTest(case=name):
                src = f"module trap;\nfn main() -> i32 {{\n    {body}\n    return 0;\n}}\n"
                ast, mir, nat = self._run_all_engines(src)
                for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                    self.assertNotEqual(res.returncode, 0, f"{label} did not trap for {name}")
                    self.assertIn(expected_msg, res.stderr, f"{label} stderr mismatch for {name}: {res.stderr}")

    def test_i64_mixed_with_i32_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "mix.sal"
            src.write_text(
                "module mix;\nfn main() -> i32 {\n    let a: i64 = 10;\n    let b: i32 = 2;\n    let c: i64 = a + b;\n    return 0;\n}\n",
                encoding="utf-8",
            )
            chk = subprocess.run([str(SALUS), "check", str(src)], capture_output=True, text=True)
            self.assertEqual(chk.returncode, 1)
            self.assertIn("E_TYPE", chk.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
