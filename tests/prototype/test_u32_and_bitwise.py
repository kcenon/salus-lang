"""Tests for Unit M1 (#223): u32 arithmetic and bitwise/shift ops parity across AST, MIR, and LLVM native."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class U32AndBitwiseTests(unittest.TestCase):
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

    def test_u32_arithmetic_and_bitwise_three_engines(self) -> None:
        src = """\
module u32_bit_ops;

const MASK: u32 = (0xFF00 | 0x00F0) & 0xFFF0;
const SHIFTED: u32 = (1 << 16) + (3 << 8);
const INV_U32: u32 = ~0;
const BIT_I32: i32 = (0x1234 ^ 0x0F0F) >> 2;
const BIT_I64: i64 = (1 << 40) | (1 << 20);

fn main() -> i32 {
    let a: u32 = 3000000000;
    let b: u32 = 1000000000;
    let sum: u32 = a + b;
    let diff: u32 = a - b;
    let prod: u32 = 60000 * 60000;
    let quot: u32 = prod / 10000;
    let rem: u32 = prod % 97;

    var acc: u32 = 100;
    acc += 50;
    acc -= 25;
    acc *= 4;
    acc /= 5;
    acc %= 30;

    let u_and: u32 = 0xF0F0 & 0x0FF0;
    let u_or: u32 = 0xF000 | 0x00F0;
    let u_xor: u32 = 0xFF00 ^ 0x0FF0;
    let u_shl: u32 = 1 << 31;
    let u_shr: u32 = u_shl >> 31;
    let u_not: u32 = ~0xFFFFFF00;

    let s_neg: i32 = -16;
    let s_ashr: i32 = s_neg >> 2;
    let s_shl: i32 = 3 << 4;
    let s_not: i32 = ~0;
    let s_prec: bool = (7 & 1) == 1 && 6 & 1 == 0;

    let l_val: i64 = 1 << 40;
    let l_shr: i64 = l_val >> 32;
    let l_neg: i64 = -32;
    let l_ashr: i64 = l_neg >> 3;
    let l_not: i64 = ~0;

    let nested: Option<Option<i32>> = Some(Some(42));
    let nested_ok: bool = match nested {
        Some(Some(v)) => v == 42,
        _ => false,
    };

    if MASK != 0xFFF0 { return 1; }
    if SHIFTED != 66304 { return 2; }
    if INV_U32 != 4294967295 { return 3; }
    if BIT_I32 != 1918 { return 4; }
    if BIT_I64 != 1099512676352 { return 5; }
    if sum != 4000000000 { return 6; }
    if diff != 2000000000 { return 7; }
    if prod != 3600000000 { return 8; }
    if quot != 360000 { return 9; }
    if rem != 73 { return 10; }
    if acc != 10 { return 11; }
    if u_and != 0x00F0 { return 12; }
    if u_or != 0xF0F0 { return 13; }
    if u_xor != 0xF0F0 { return 14; }
    if u_shl != 2147483648 { return 15; }
    if u_shr != 1 { return 16; }
    if u_not != 0x000000FF { return 17; }
    if s_ashr != -4 { return 18; }
    if s_shl != 48 { return 19; }
    if s_not != -1 { return 20; }
    if !s_prec { return 21; }
    if l_shr != 256 { return 22; }
    if l_ashr != -4 { return 23; }
    if l_not != -1 { return 24; }
    if !nested_ok { return 25; }
    return 0;
}
"""
        ast, mir, nat = self._run_all_engines(src)
        self.assertEqual(ast.returncode, 0, f"AST failed: {ast.stderr}")
        self.assertEqual(mir.returncode, 0, f"MIR failed: {mir.stderr}")
        self.assertEqual(nat.returncode, 0, f"Native failed: {nat.stderr}")

    def test_u32_and_shift_traps_three_engines(self) -> None:
        cases = [
            ("u32_add_overflow", "let x: u32 = 4294967295; let y: u32 = x + 1;", "u32 overflow in `+`"),
            ("u32_sub_underflow", "let x: u32 = 5; let y: u32 = x - 6;", "u32 overflow in `-`"),
            ("u32_mul_overflow", "let x: u32 = 70000; let y: u32 = x * x;", "u32 overflow in `*`"),
            ("u32_div_zero", "let x: u32 = 10; let z: u32 = 0; let y: u32 = x / z;", "u32 division by zero"),
            ("u32_rem_zero", "let x: u32 = 10; let z: u32 = 0; let y: u32 = x % z;", "u32 division by zero"),
            ("u32_shl_oob", "let x: u32 = 1; let s: u32 = 32; let y: u32 = x << s;", "u32 shift count out of range [0, 31]"),
            ("i32_shl_neg", "let x: i32 = 1; let s: i32 = -1; let y: i32 = x << s;", "i32 shift count out of range [0, 31]"),
            ("i32_shr_oob", "let x: i32 = 1; let s: i32 = 32; let y: i32 = x >> s;", "i32 shift count out of range [0, 31]"),
            ("i64_shl_oob", "let x: i64 = 1; let s: i64 = 64; let y: i64 = x << s;", "i64 shift count out of range [0, 63]"),
            ("i64_shr_neg", "let x: i64 = 1; let s: i64 = -1; let y: i64 = x >> s;", "i64 shift count out of range [0, 63]"),
        ]
        for name, body, expected_msg in cases:
            with self.subTest(case=name):
                src = f"module trap;\nfn main() -> i32 {{\n    {body}\n    return 0;\n}}\n"
                ast, mir, nat = self._run_all_engines(src)
                for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                    self.assertNotEqual(res.returncode, 0, f"{label} did not trap for {name}")
                    self.assertIn(expected_msg, res.stderr, f"{label} stderr mismatch for {name}: {res.stderr}")

    def test_bitwise_rejects_float_and_unit_quantities(self) -> None:
        bad_programs = [
            ("float_and", "module m;\nfn main() -> i32 { let a = 1.0 & 2.0; return 0; }\n", "E_TYPE"),
            ("float_not", "module m;\nfn main() -> i32 { let a = ~1.5; return 0; }\n", "E_TYPE"),
            ("unit_xor", "module m;\nfn main() -> i32 { let a: i32[mg] = 4[mg]; let b: i32[mg] = a ^ a; return 0; }\n", "E_UNIT"),
            ("mixed_u32_i32", "module m;\nfn main() -> i32 { let a: u32 = 1; let b: i32 = 2; let c: u32 = a + b; return 0; }\n", "E_TYPE"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for name, src, code in bad_programs:
                with self.subTest(case=name):
                    p = Path(tmp) / f"{name}.sal"
                    p.write_text(src, encoding="utf-8")
                    chk = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True)
                    self.assertEqual(chk.returncode, 1)
                    self.assertIn(code, chk.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
