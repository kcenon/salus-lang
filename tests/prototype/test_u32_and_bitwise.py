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
    if BIT_I32 != 1870 { return 4; }
    if BIT_I64 != 1099512676352 { return 5; }
    if sum != 4000000000 { return 6; }
    if diff != 2000000000 { return 7; }
    if prod != 3600000000 { return 8; }
    if quot != 360000 { return 9; }
    if rem != 6 { return 10; }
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

    def test_u64_arithmetic_bitwise_casts_vec_and_print_three_engines(self) -> None:
        src = """\
module u64_ops;

const U64_MAX: u64 = ~0;
const U64_HI: u64 = (1 << 63) | (0xFF << 55);
const U64_CONST_MATH: u64 = (10000000000000000000 + 5000000000000000000) / 3;

fn main() -> i32 {
    let a: u64 = 10000000000000000000;
    let b: u64 = 5000000000000000000;
    let sum: u64 = a + b;
    let diff: u64 = a - b;
    let prod: u64 = 4000000000 * 4000000000;
    let quot: u64 = prod / 1000000;
    let rem: u64 = prod % 97;

    var acc: u64 = 1;
    acc <<= 63;
    let is_gt: bool = acc > 1;
    acc >>= 60;
    acc |= 0xF0;
    acc &= 0xF8;
    acc ^= 0x08;
    acc += 100;
    acc -= 40;
    acc *= 2;
    acc /= 3;
    acc %= 100;

    let b8: u8 = 250;
    let b16: u16 = 60000;
    let b32: u32 = 4000000000;
    let w8: u64 = b8 as u64;
    let w16: u64 = b16 as u64;
    let w32: u64 = b32 as u64;
    let w64: u64 = w32 as u64;

    var v = Vec::<u64>::new();
    v.push(U64_MAX);
    v.push(w32);
    let v0: u64 = v[0];
    let v1: u64 = v[1];

    if U64_MAX != 18446744073709551615 { return 1; }
    if U64_CONST_MATH != 5000000000000000000 { return 2; }
    if sum != 15000000000000000000 { return 3; }
    if diff != 5000000000000000000 { return 4; }
    if prod != 16000000000000000000 { return 5; }
    if quot != 16000000000000 { return 6; }
    if rem != 66 { return 7; }
    if !is_gt { return 8; }
    if acc != 0 { return 9; }
    if w8 != 250 || w16 != 60000 || w32 != 4000000000 || w64 != 4000000000 { return 10; }
    if v.len() != 2 || v0 != 18446744073709551615 || v1 != 4000000000 { return 11; }
    if (U64_HI >> 55) != 511 { return 12; }

    io::println(U64_MAX);
    io::println(f"u64={U64_MAX}");
    return 0;
}
"""
        ast, mir, nat = self._run_all_engines(src)
        expected_out = "18446744073709551615\nu64=18446744073709551615\n"
        for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
            self.assertEqual(res.returncode, 0, f"{label} failed: {res.stderr}")
            self.assertEqual(res.stdout, expected_out, f"{label} stdout mismatch: {res.stdout!r}")

    def test_bindgen_maps_uint64_t_to_u64(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            hdr = Path(tmp) / "sample.h"
            hdr.write_text("uint64_t hash64(uint64_t seed, unsigned long len);\n", encoding="utf-8")
            res = subprocess.run([str(SALUS), "bindgen", str(hdr)], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("fn hash64(seed: u64, len: u64) -> u64;", res.stdout)

    def test_u64_traps_and_lossy_casts(self) -> None:
        cases = [
            ("u64_add_overflow", "let x: u64 = 18446744073709551615; let y: u64 = x + 1;", "u64 overflow in `+`"),
            ("u64_sub_underflow", "let x: u64 = 5; let y: u64 = x - 6;", "u64 overflow in `-`"),
            ("u64_mul_overflow", "let x: u64 = 5000000000; let y: u64 = x * x;", "u64 overflow in `*`"),
            ("u64_div_zero", "let x: u64 = 10; let z: u64 = 0; let y: u64 = x / z;", "u64 division by zero"),
            ("u64_rem_zero", "let x: u64 = 10; let z: u64 = 0; let y: u64 = x % z;", "u64 division by zero"),
            ("u64_shl_oob", "let x: u64 = 1; let s: u64 = 64; let y: u64 = x << s;", "u64 shift count out of range [0, 63]"),
            ("u64_shr_oob", "let x: u64 = 1; let s: u64 = 64; let y: u64 = x >> s;", "u64 shift count out of range [0, 63]"),
        ]
        for name, body, expected_msg in cases:
            with self.subTest(case=name):
                src = f"module trap64;\nfn main() -> i32 {{\n    {body}\n    return 0;\n}}\n"
                ast, mir, nat = self._run_all_engines(src)
                for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                    self.assertNotEqual(res.returncode, 0, f"{label} did not trap for {name}")
                    self.assertIn(expected_msg, res.stderr, f"{label} stderr mismatch for {name}: {res.stderr}")

        bad_casts = [
            ("u64_to_i64", "module m;\nfn main() -> i32 { let a: u64 = 1; let b: i64 = a as i64; return 0; }\n"),
            ("u64_to_f64", "module m;\nfn main() -> i32 { let a: u64 = 1; let b: f64 = a as f64; return 0; }\n"),
            ("u64_to_u32", "module m;\nfn main() -> i32 { let a: u64 = 1; let b: u32 = a as u32; return 0; }\n"),
            ("i64_to_u64", "module m;\nfn main() -> i32 { let a: i64 = 1; let b: u64 = a as u64; return 0; }\n"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for name, src in bad_casts:
                with self.subTest(case=name):
                    p = Path(tmp) / f"{name}.sal"
                    p.write_text(src, encoding="utf-8")
                    chk = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True)
                    self.assertEqual(chk.returncode, 1)
                    self.assertIn("E_TYPE", chk.stderr)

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

    def test_u8_u16_bitwise_const_traps_and_u64_reserved_three_engines(self) -> None:
        src = """\
module u8_u16_bit_ops;

const MASK8: u8 = (0x0F | 0x30) & 0x35;
const INV8: u8 = ~0x0F;
const SHIFT16: u16 = ((1 << 12) | 0x00F0) ^ 0x0FF0;
const INV16: u16 = ~0x00FF;

fn main() -> i32 {
    let a: u8 = 0xAA;
    let b: u8 = 0x55;
    let x8: u8 = (a | b) & 0xF0;
    let y8: u8 = (x8 ^ 0x30) >> 2;
    let z8: u8 = (y8 << 1) & 0xFF;
    let n8: u8 = ~0x0F;

    let p16: u16 = 0x1234;
    let q16: u16 = (p16 >> 4) | 0xA000;
    let r16: u16 = (q16 ^ 0x00FF) & 0xFF00;
    let s16: u16 = r16 << 1;
    let n16: u16 = ~0xFF00;

    io::println(f"{MASK8}:{INV8}:{SHIFT16}:{INV16}:{z8}:{n8}:{s16}:{n16}");
    return 0;
}
"""
        ast, mir, nat = self._run_all_engines(src)
        expected = "53:240:7936:65280:96:240:16896:255\n"
        for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
            self.assertEqual(res.returncode, 0, f"{label} failed: {res.stderr}")
            self.assertEqual(res.stdout, expected, f"{label} stdout mismatch: {res.stdout!r}")

        trap_cases = [
            ("u8_shl_oob", "let x: u8 = 1; let s: u8 = 8; let y: u8 = x << s;", "u8 shift count out of range [0, 7]"),
            ("u8_shr_oob", "let x: u8 = 1; let s: u8 = 8; let y: u8 = x >> s;", "u8 shift count out of range [0, 7]"),
            ("u16_shl_oob", "let x: u16 = 1; let s: u16 = 16; let y: u16 = x << s;", "u16 shift count out of range [0, 15]"),
            ("u16_shr_oob", "let x: u16 = 1; let s: u16 = 16; let y: u16 = x >> s;", "u16 shift count out of range [0, 15]"),
        ]
        for name, body, msg in trap_cases:
            with self.subTest(case=name):
                tsrc = f"module t;\nfn main() -> i32 {{\n    {body}\n    return 0;\n}}\n"
                ast, mir, nat = self._run_all_engines(tsrc)
                for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                    self.assertNotEqual(res.returncode, 0, f"{label} did not trap for {name}")
                    self.assertIn(msg, res.stderr, f"{label} stderr: {res.stderr}")

        with tempfile.TemporaryDirectory() as tmp:
            for decl in ("struct u64 { v: i32; }", "enum u64 { A }", "type u64 = i32 in 0..10;"):
                p = Path(tmp) / "bad_u64.sal"
                p.write_text(f"module m;\n{decl}\nfn main() {{}}\n", encoding="utf-8")
                chk = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True)
                self.assertEqual(chk.returncode, 1, decl)
                self.assertIn("[E_SYNTAX]", chk.stderr, decl)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
