"""Stage 7A tests for scalar primitives: i8, i16, usize, and UTF-8 scalar char."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv
ENGINES = ("ast", "mir", "native")


class Stage7PrimitivesTests(unittest.TestCase):
    def run_salus(self, *args, cwd=None, input_text=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd,
            input=input_text,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(code, encoding="utf-8")
        return path

    def assert_three_engines(self, path: Path, expected_out: str):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out, f"{engine}: {res.stdout!r}")

    def test_arithmetic_bitwise_unary_and_utf8_char_three_engines(self):
        code = (
            "module demo.primitives;\n"
            "fn main() {\n"
            "    let a8: i8 = -128;\n"
            "    let b8: i8 = 127;\n"
            "    let c8: i8 = (a8 + 100) * -1;\n"
            "    let r8: i8 = (-24 / 5) + (-24 % 5) + ((b8 & 15) | 16) ^ 3;\n"
            "    let s8: i8 = (~(0 as i8) << 2) >> 1;\n"
            "\n"
            "    let a16: i16 = -32768;\n"
            "    let b16: i16 = 32767;\n"
            "    let c16: i16 = (a16 + 32700) * 2;\n"
            "    let s16: i16 = ((b16 & 255) >> 4) | (-16 << 1);\n"
            "\n"
            "    let u0: usize = 0;\n"
            "    let umax: usize = 18446744073709551615;\n"
            "    let ures: usize = ((umax - 25) / 2) + (u0 ^ 10) + ((1 as usize) << 63);\n"
            "\n"
            "    let ch_ascii: char = 'A';\n"
            "    let ch_nl: char = '\\n';\n"
            "    let ch_esc: char = '\\'';\n"
            "    let ch_kr: char = '한';\n"
            "    let ch_emoji: char = '\\u{1F3E5}';\n"
            "\n"
            "    io::println(c8);\n"
            "    io::println(r8);\n"
            "    io::println(s8);\n"
            "    io::println(c16);\n"
            "    io::println(s16);\n"
            "    io::println(ures);\n"
            "    io::println(ch_ascii);\n"
            "    io::println(ch_kr);\n"
            "    io::println(ch_emoji);\n"
            "    io::println(ch_ascii < ch_kr && ch_kr < ch_emoji && ch_esc == '\\'');\n"
            "    io::println(f\"{c8}:{c16}:{ch_ascii}{ch_nl}{ch_emoji}\");\n"
            "}\n"
        )
        expected = (
            "28\n"
            "20\n"
            "-2\n"
            "-136\n"
            "-17\n"
            "18446744073709551613\n"
            "A\n"
            "한\n"
            "🏥\n"
            "true\n"
            "28:-136:A\n🏥\n"
        )
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "prim.sal", code)
            self.assert_three_engines(src, expected)

    def test_runtime_overflow_div_zero_and_shift_panics_three_engines(self):
        cases = [
            ("i8_add_overflow", "fn main() { let x: i8 = 127; let y: i8 = 1; io::println(x + y); }", "i8 overflow"),
            ("i8_neg_min", "fn main() { let x: i8 = -128; io::println(-x); }", "i8 overflow"),
            ("i8_div_min", "fn main() { let x: i8 = -128; let y: i8 = -1; io::println(x / y); }", "i8 overflow"),
            ("i8_div_zero", "fn main() { let x: i8 = 5; let y: i8 = 0; io::println(x / y); }", "i8 division by zero"),
            ("i8_shift_oob", "fn main() { let x: i8 = 1; let s: i8 = 8; io::println(x << s); }", "i8 shift count out of range"),
            ("i16_overflow", "fn main() { let x: i16 = 32767; let y: i16 = 1; io::println(x + y); }", "i16 overflow"),
            ("i16_neg_min", "fn main() { let x: i16 = -32768; io::println(-x); }", "i16 overflow"),
            ("i16_shift_oob", "fn main() { let x: i16 = 1; let s: i16 = 16; io::println(x >> s); }", "i16 shift count out of range"),
            ("usize_underflow", "fn main() { let x: usize = 0; let y: usize = 1; io::println(x - y); }", "usize overflow"),
            ("usize_overflow", "fn main() { let x: usize = 18446744073709551615; let y: usize = 1; io::println(x + y); }", "usize overflow"),
            ("usize_div_zero", "fn main() { let x: usize = 7; let y: usize = 0; io::println(x % y); }", "usize division by zero"),
            ("usize_shift_oob", "fn main() { let x: usize = 1; let s: usize = 64; io::println(x << s); }", "usize shift count out of range"),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for label, body, needle in cases:
                src = self.write_case(tmp, f"{label}.sal", f"module m;\n{body}\n")
                for engine in ENGINES:
                    with self.subTest(case=label, engine=engine):
                        res = self.run_salus("run", "--engine", engine, str(src))
                        self.assertNotEqual(res.returncode, 0, f"{label}/{engine} unexpectedly succeeded")
                        self.assertIn(needle, res.stderr, f"{label}/{engine}: {res.stderr}")

    def test_lossless_casts_and_rejections(self):
        ok_code = (
            "module demo.casts;\n"
            "fn main() {\n"
            "    let x8: i8 = -42;\n"
            "    let x16: i16 = x8 as i16;\n"
            "    let x32: i32 = x16 as i32;\n"
            "    let x64: i64 = x8 as i64;\n"
            "    let w16_64: i64 = (-32768 as i16) as i64;\n"
            "    assert(x64 == -42 && w16_64 == -32768);\n"
            "    let xf32: f32 = x8 as f32;\n"
            "    let xf64: f64 = x16 as f64;\n"
            "    let u: u8 = 65;\n"
            "    let u_to_i16: i16 = u as i16;\n"
            "    let u_to_us: usize = u as usize;\n"
            "    let u16_v: u16 = 1000;\n"
            "    let u32_v: u32 = 70000;\n"
            "    let us: usize = (u16_v as usize) + (u32_v as usize) + u_to_us;\n"
            "    let us_to_u64: u64 = us as u64;\n"
            "    let c: char = u as char;\n"
            "    let cu32: u32 = c as u32;\n"
            "    let cu64: u64 = '🏥' as u64;\n"
            "    let cus: usize = '🏥' as usize;\n"
            "    io::println(f\"{x32}:{x64}:{xf32 as f64}:{xf64}:{u_to_i16}:{us_to_u64}:{c}:{cu32}:{cu64}:{cus}\");\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "casts_ok.sal", ok_code)
            self.assert_three_engines(src, "-42:-42:-42:-42:65:71065:A:65:127973:127973\n")

            bad_cases = [
                ("u16_to_char", "fn main() { let x: u16 = 65; let _c: char = x as char; }"),
                ("u32_to_char", "fn main() { let x: u32 = 65; let _c: char = x as char; }"),
                ("i32_to_char", "fn main() { let x: i32 = 65; let _c: char = x as char; }"),
                ("i8_to_u8", "fn main() { let x: i8 = 1; let _y: u8 = x as u8; }"),
                ("i16_to_i8", "fn main() { let x: i16 = 1; let _y: i8 = x as i8; }"),
                ("usize_to_i64", "fn main() { let x: usize = 1; let _y: i64 = x as i64; }"),
                ("u64_to_usize", "fn main() { let x: u64 = 1; let _y: usize = x as usize; }"),
                ("usize_to_f64", "fn main() { let x: usize = 1; let _y: f64 = x as f64; }"),
                ("char_to_i32", "fn main() { let c: char = 'A'; let _x: i32 = c as i32; }"),
                ("neg_char", "fn main() { let c: char = 'A'; let _x = -c; }"),
                ("add_chars", "fn main() { let _x = 'a' + 'b'; }"),
                ("bit_chars", "fn main() { let _x = 'a' & 'b'; }"),
            ]
            for label, body in bad_cases:
                bad = self.write_case(tmp, f"{label}.sal", f"module m;\n{body}\n")
                r = self.run_salus("check", str(bad))
                self.assertNotEqual(r.returncode, 0, f"{label} unexpectedly passed check")

    def test_const_constexpr_ranges_match_and_ucum_regression(self):
        code = (
            "module demo.const_match;\n"
            "type SmallBand = i8 in -10..=10;\n"
            "type WideBand = i16 in -100..=100;\n"
            "const C8: i8 = -100 + 25;\n"
            "const C16: i16 = -300 * 2;\n"
            "const CUS: usize = (100 as usize) + 23;\n"
            "const CCH: char = '한';\n"
            "\n"
            "constexpr fn add_i8(a: i8, b: i8) -> i8 { a + b }\n"
            "constexpr fn codepoint(c: char) -> u32 { c as u32 }\n"
            "const CFOLD: i8 = add_i8(C8, 5);\n"
            "const CP_VAL: u32 = codepoint(CCH);\n"
            "\n"
            "fn classify_char(c: char) -> i32 {\n"
            "    match c {\n"
            "        'a'..='z' => 1,\n"
            "        '\\u{0}'..='\\u{D7FF}' => 2,\n"
            "        '\\u{E000}'..='\\u{10FFFF}' => 3,\n"
            "    }\n"
            "}\n"
            "\n"
            "fn classify_opt_char(opt: Option<char>) -> i32 {\n"
            "    match opt {\n"
            "        Some('a'..='z') => 10,\n"
            "        Some('\\u{0}'..='\\u{D7FF}') => 20,\n"
            "        Some('\\u{E000}'..='\\u{10FFFF}') => 30,\n"
            "        None => 0,\n"
            "    }\n"
            "}\n"
            "\n"
            "fn main() {\n"
            "    const B8: i8 = C8 + 1;\n"
            "    const BU: usize = CUS * 2;\n"
            "    const BCH: char = CCH;\n"
            "    let sb = SmallBand::of(-5);\n"
            "    let wb = WideBand::from_str(\"-42\");\n"
            "    let wb_oob = WideBand::from_str(\"150\");\n"
            "    let dose: f64[[hnsf'U]] = 40.0[[hnsf'U]];\n"
            "    let u: char = 'U';\n"
            "    let m8 = match B8 { -128..=-1 => -1, 0 => 0, 1..=127 => 1 };\n"
            "    let ok_wb = match wb { Ok(v) => v, Err(_) => WideBand::of(0) };\n"
            "    let oob_tag = match wb_oob { Ok(_) => 0, Err(ParseError::InvalidScalar) => 1, Err(ParseError::OutOfRange) => 2 };\n"
            "    io::println(f\"{CFOLD}:{B8}:{C16}:{BU}:{BCH}:{CP_VAL}\");\n"
            "    io::println(f\"{sb}:{ok_wb}:{oob_tag}:{m8}\");\n"
            "    io::println(f\"{classify_char('m')}:{classify_char('한')}:{classify_opt_char(Some('🏥'))}:{classify_opt_char(None)}\");\n"
            "    io::println(f\"{dose}:{u}\");\n"
            "}\n"
        )
        expected = (
            "-70:-74:-600:246:한:54620\n"
            "-5:-42:2:-1\n"
            "1:2:30:0\n"
            "40 HU:U\n"
        )
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "const_match.sal", code)
            self.assert_three_engines(src, expected)

            # Non-exhaustive char match must report formatted char witnesses
            bad_match = self.write_case(
                tmp,
                "bad_char_match.sal",
                "module m;\nfn f(c: char) -> i32 { match c { 'a'..='z' => 1 } }\nfn main() {}\n",
            )
            rm = self.run_salus("check", str(bad_match))
            self.assertNotEqual(rm.returncode, 0)
            self.assertIn("non-exhaustive match", rm.stderr)
            self.assertIn("'\\u{0}'", rm.stderr)

            bad_match_zero = self.write_case(
                tmp,
                "bad_char_zero.sal",
                "module m;\nfn f(c: char) -> i32 { match c { '\\u{1}'..='\\u{10FFFF}' => 1 } }\nfn main() {}\n",
            )
            rm0 = self.run_salus("check", str(bad_match_zero))
            self.assertNotEqual(rm0.returncode, 0)
            self.assertIn("'\\u{0}'", rm0.stderr)

            bad_match_gap = self.write_case(
                tmp,
                "bad_char_gap.sal",
                "module m;\nfn f(c: char) -> i32 { match c { '\\u{0}'..='\\u{D7FF}' | '\\u{E001}'..='\\u{10FFFF}' => 1 } }\nfn main() {}\n",
            )
            rmg = self.run_salus("check", str(bad_match_gap))
            self.assertNotEqual(rmg.returncode, 0)
            self.assertIn("'\\u{E000}'", rmg.stderr)

            # Disallowed range base types
            for base in ("usize", "char"):
                bad_rng = self.write_case(tmp, f"bad_rng_{base}.sal", f"module m;\ntype R = {base} in 0..=1;\nfn main() {{}}\n")
                rr = self.run_salus("check", str(bad_rng))
                self.assertNotEqual(rr.returncode, 0, f"{base} range should fail")

    def test_containers_repr_c_and_live_c_abi_ffi(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            containers = self.write_case(
                tmp,
                "containers.sal",
                "module demo.containers;\n"
                "struct Frame { tag: i8; code: i16; len: usize; ch: char; }\n"
                "fn main() {\n"
                "    var v8: Vec<i8> = Vec::<i8>::new();\n"
                "    v8.push(-12); v8.push(34);\n"
                "    var v16: Vec<i16> = Vec::<i16>::new();\n"
                "    v16.push(-300);\n"
                "    var vu: Vec<usize> = Vec::<usize>::new();\n"
                "    vu.push(1024);\n"
                "    var vc: Vec<char> = Vec::<char>::new();\n"
                "    vc.push('a'); vc.push('🏥');\n"
                "    let f = Frame { tag: -3, code: 1024, len: 64, ch: '한' };\n"
                "    io::println(f\"{v8.len()}:{v8[0]}:{v16[0]}:{vu[0]}:{vc[1]}:{f.tag}:{f.code}:{f.len}:{f.ch}\");\n"
                "}\n",
            )
            self.assert_three_engines(containers, "2:-12:-300:1024:🏥:-3:1024:64:한\n")

            # Reject char in #[repr(C)] and extern "C"
            for label, code_str in [
                ("repr_char", "#[repr(C)]\nstruct S { c: char; }\nfn main() {}"),
                ("repr_ptr_char", "#[repr(C)]\nstruct S { p: *const char; }\nfn main() {}"),
                ("extern_char_arg", 'extern "C" { fn take(c: char); }\nfn main() {}'),
                ("extern_char_ret", 'extern "C" { fn make() -> char; }\nfn main() {}'),
            ]:
                bad = self.write_case(tmp, f"{label}.sal", f"module m;\n{code_str}\n")
                r = self.run_salus("check", str(bad))
                self.assertNotEqual(r.returncode, 0, f"{label} should fail")
                self.assertIn("char", r.stderr)

            # Live native build & execute against C ABI with int8_t, int16_t, size_t
            cc = shutil.which("clang") or shutil.which("cc")
            if cc:
                c_src = tmp / "shim.c"
                c_obj = tmp / "shim.o"
                c_src.write_text(
                    "#include <stdint.h>\n"
                    "#include <stddef.h>\n"
                    "typedef struct Header { int8_t tag; int16_t delta; size_t len; } Header;\n"
                    "int8_t c_neg8(int8_t x) { return (int8_t)(-x); }\n"
                    "int16_t c_add16(int16_t a, int16_t b) { return (int16_t)(a + b); }\n"
                    "size_t c_bump_hdr(Header* h, size_t extra) {\n"
                    "    h->tag = (int8_t)(h->tag - 1);\n"
                    "    h->delta = (int16_t)(h->delta + 10);\n"
                    "    h->len += extra;\n"
                    "    return h->len;\n"
                    "}\n",
                    encoding="utf-8",
                )
                rc = subprocess.run([cc, "-c", "-std=c99", str(c_src), "-o", str(c_obj)], capture_output=True, text=True)
                self.assertEqual(rc.returncode, 0, rc.stderr)
                sal_ffi = self.write_case(
                    tmp,
                    "ffi.sal",
                    "module demo.ffi;\n"
                    "#[repr(C)]\n"
                    "struct Header { tag: i8; delta: i16; len: usize; }\n"
                    "extern \"C\" {\n"
                    "    fn c_neg8(x: i8) -> i8;\n"
                    "    fn c_add16(a: i16, b: i16) -> i16;\n"
                    "    fn c_bump_hdr(h: &mut Header, extra: usize) -> usize;\n"
                    "}\n"
                    "fn main() {\n"
                    "    var h = Header { tag: -5, delta: -300, len: 100 };\n"
                    "    let r = #[safety(\"test\")] unsafe {\n"
                    "        let n8 = c_neg8(-42);\n"
                    "        let s16 = c_add16(-500, 125);\n"
                    "        let total = c_bump_hdr(&mut h, 23);\n"
                    "        io::println(f\"{n8}:{s16}:{total}:{h.tag}:{h.delta}:{h.len}\");\n"
                    "        0\n"
                    "    };\n"
                    "    if r != 0 { io::println(\"err\"); }\n"
                    "}\n",
                )
                exe = tmp / "ffi_bin"
                rb = self.run_salus("build", "--link-arg", str(c_obj), "-o", str(exe), str(sal_ffi))
                self.assertEqual(rb.returncode, 0, rb.stderr)
                rexe = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
                self.assertEqual(rexe.returncode, 0, rexe.stderr)
                self.assertEqual(rexe.stdout, "42:-375:123:-6:-290:123\n")

    def test_fmt_repl_safety_class_and_lsp(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(
                tmp,
                "class_c.sal",
                "#![safety_class(C)]\n"
                "module demo.cls_c;\n"
                "fn check_scalar(x: i8, y: i16, z: usize, c: char) -> i32 {\n"
                "    let m: i32 = match c {\n"
                "        'a'..='z' => 1,\n"
                "        _ => 0,\n"
                "    };\n"
                "    let ubit: i32 = if (z & (7 as usize)) > (0 as usize) { 1 } else { 0 };\n"
                "    (x as i32) + (y as i32) + ubit + m\n"
                "}\n"
                "fn main() {\n"
                "    let d: f64[[hnsf'U]] = 10.0[[hnsf'U]];\n"
                "    io::println(check_scalar(-5, 300, 9, 'k'));\n"
                "    io::println(d);\n"
                "}\n",
            )
            self.assert_three_engines(src, "297\n10 HU\n")

            rf_out = self.run_salus("fmt", str(src))
            self.assertEqual(rf_out.returncode, 0, rf_out.stderr)
            self.assertIn("'k'", rf_out.stdout)
            self.assertIn("[[hnsf'U]]", rf_out.stdout)
            formatted = self.write_case(tmp, "class_c_fmt.sal", rf_out.stdout)
            rf = self.run_salus("fmt", "--check", str(formatted))
            self.assertEqual(rf.returncode, 0, rf.stderr)

            # Invalid char / literal bounds
            for bad_src in [
                "module m;\nfn main() { let _c: char = ''; }\n",
                "module m;\nfn main() { let _c: char = 'ab'; }\n",
                "module m;\nfn main() { let _c: char = '\\u{D800}'; }\n",
                "module m;\nfn main() { let _c: char = '\\u{DFFF}'; }\n",
                "module m;\nfn main() { let _c: char = '\\u{110000}'; }\n",
                "module m;\nfn main() { let _x: i8 = -129; }\n",
                "module m;\nfn main() { let _x: i8 = 128; }\n",
                "module m;\nfn main() { let _x: i16 = 32768; }\n",
                "module m;\nstruct usize { x: i32; }\nfn main() {}\n",
                "module m;\nstruct char { x: i32; }\nfn main() {}\n",
            ]:
                bf = self.write_case(tmp, "bad.sal", bad_src)
                rb = self.run_salus("check", str(bf))
                self.assertNotEqual(rb.returncode, 0, bad_src)

            # Empty char literal recovery must preserve subsequent diagnostics on the same line
            rec = self.write_case(
                tmp,
                "empty_char_recover.sal",
                "module m;\nfn main() { let a = ''; let b = ; }\nfn other() { let c = ; }\n",
            )
            r_rec = self.run_salus("check", "--max-errors", "8", str(rec))
            self.assertEqual(r_rec.returncode, 1, r_rec.stderr)
            self.assertIn("empty character literal", r_rec.stderr)
            self.assertIn(":2:21:", r_rec.stderr)
            self.assertIn(":2:33:", r_rec.stderr)
            self.assertIn(":3:22:", r_rec.stderr)

            # Byte-level malformed UTF-8 sequences inside character literals
            for bad_name, seq in [
                ("overlong2", b"\xC0\xAF"),
                ("overlong3", b"\xE0\x80\xAF"),
                ("surr_hi", b"\xED\xA0\x80"),
                ("surr_lo", b"\xED\xBF\xBF"),
                ("above_max", b"\xF4\x90\x80\x80"),
                ("truncated", b"\xE2\x82"),
            ]:
                bp = tmp / f"utf8_{bad_name}.sal"
                bp.write_bytes(b"module m;\nfn main() { let _c: char = '" + seq + b"'; }\n")
                r_u8 = self.run_salus("check", str(bp))
                self.assertEqual(r_u8.returncode, 1, f"{bad_name}: {r_u8.stderr}")
                self.assertIn("[E_SYNTAX]", r_u8.stderr, f"{bad_name}: {r_u8.stderr}")

            # AST REPL round-trip (escaped char inspection for control chars and scalar literal rendering)
            repl_in = (
                "let x: i8 = -7\n"
                "let c: char = '한'\n"
                "let c_nl: char = '\\n'\n"
                "let c_nul: char = '\\0'\n"
                "let u: usize = 42\n"
                "x\nc\nc_nl\nc_nul\nu\n:quit\n"
            )
            rr = self.run_salus("repl", input_text=repl_in)
            self.assertEqual(rr.returncode, 0, rr.stderr)
            self.assertIn("x : i8", rr.stdout)
            self.assertIn("-7", rr.stdout)
            self.assertIn("'한'", rr.stdout)
            self.assertIn("'\\n'", rr.stdout)
            self.assertIn("'\\0'", rr.stdout)
            self.assertIn("42", rr.stdout)

            # Debugger local variable inspection escapes control characters
            dbg_src = self.write_case(
                tmp,
                "dbg_char.sal",
                "module m;\nfn main() {\n    let nl: char = '\\n';\n    let ko: char = '한';\n    io::println(ko);\n}\n",
            )
            dbg = self.run_salus("debug", str(dbg_src), input_text="b 5\nc\nlocals\nc\n")
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertEqual(dbg.stdout, "한\n")
            self.assertIn("nl: char = '\\n'", dbg.stderr)
            self.assertIn("ko: char = '한'", dbg.stderr)

            # LSP completions include i8, i16, usize, char
            uri = "file://" + str(src)
            init_msg = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}})
            open_msg = json.dumps({
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": "module m;\nfn f(x: \n"}},
            })
            comp_msg = json.dumps({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/completion",
                "params": {"textDocument": {"uri": uri}, "position": {"line": 1, "character": 8}},
            })
            shut_msg = json.dumps({"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None})
            exit_msg = json.dumps({"jsonrpc": "2.0", "method": "exit"})
            payload = "".join(f"Content-Length: {len(m.encode('utf-8'))}\r\n\r\n{m}" for m in (init_msg, open_msg, comp_msg, shut_msg, exit_msg))
            lsp = self.run_salus("lsp", "--stdio", input_text=payload)
            self.assertEqual(lsp.returncode, 0, lsp.stderr)
            for kw in ('"i8"', '"i16"', '"usize"', '"char"'):
                self.assertIn(kw, lsp.stdout)

    def test_cross_target_c_abi_nested_ffi_and_typeck_fixes(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)

            # 1. Cross-target C ABI signext/zeroext attributes & Clang -O3 compilation
            abi_src = self.write_case(
                tmp,
                "abi.sal",
                "module demo.abi;\n"
                "extern \"C\" {\n"
                "    fn pass_i8(x: i8) -> i8;\n"
                "    fn pass_u8(x: u8) -> u8;\n"
                "    fn pass_i16(x: i16) -> i16;\n"
                "    fn pass_u16(x: u16) -> u16;\n"
                "    fn pass_bool(x: bool) -> bool;\n"
                "}\n"
                "fn main() {\n"
                "    let r = #[safety(\"test\")] unsafe {\n"
                "        (pass_i8(-1) as i32) + (pass_u8(255) as i32) + (pass_i16(-2) as i32) + (pass_u16(65535) as i32) +\n"
                "            (if pass_bool(true) { 1 } else { 0 })\n"
                "    };\n"
                "    io::println(r);\n"
                "}\n",
            )
            darwin_ir = self.run_salus("emit-llvm", "--target", "aarch64-apple-darwin", str(abi_src))
            self.assertEqual(darwin_ir.returncode, 0, darwin_ir.stderr)
            self.assertIn("declare signext i8 @pass_i8(i8 signext)", darwin_ir.stdout)
            self.assertIn("declare zeroext i8 @pass_u8(i8 zeroext)", darwin_ir.stdout)
            self.assertIn("declare signext i16 @pass_i16(i16 signext)", darwin_ir.stdout)
            self.assertIn("declare zeroext i16 @pass_u16(i16 zeroext)", darwin_ir.stdout)
            self.assertIn("declare zeroext i1 @pass_bool(i1 zeroext)", darwin_ir.stdout)
            self.assertIn("call signext i8 @pass_i8(i8 signext ", darwin_ir.stdout)
            self.assertIn("call zeroext i1 @pass_bool(i1 zeroext ", darwin_ir.stdout)

            x86_ir = self.run_salus("emit-llvm", "--target", "x86_64-unknown-linux-gnu", str(abi_src))
            self.assertEqual(x86_ir.returncode, 0, x86_ir.stderr)
            self.assertIn("declare signext i8 @pass_i8(i8 signext)", x86_ir.stdout)

            linux_arm_ir = self.run_salus("emit-llvm", "--target", "aarch64-unknown-linux-gnu", str(abi_src))
            self.assertEqual(linux_arm_ir.returncode, 0, linux_arm_ir.stderr)
            self.assertNotIn("signext", linux_arm_ir.stdout)
            self.assertNotIn("zeroext", linux_arm_ir.stdout)
            self.assertIn("declare i8 @pass_i8(i8)", linux_arm_ir.stdout)
            self.assertIn("declare i1 @pass_bool(i1)", linux_arm_ir.stdout)

            clang = shutil.which("clang")
            if clang:
                for triple, ir_text in (
                    ("aarch64-apple-darwin", darwin_ir.stdout),
                    ("x86_64-unknown-linux-gnu", x86_ir.stdout),
                    ("aarch64-unknown-linux-gnu", linux_arm_ir.stdout),
                ):
                    asm = subprocess.run(
                        [clang, "-target", triple, "-O3", "-S", "-x", "ir", "-", "-o", "-"],
                        input=ir_text,
                        capture_output=True,
                        text=True,
                        timeout=30,
                    )
                    self.assertEqual(asm.returncode, 0, f"{triple}: {asm.stderr}")
                    if triple == "aarch64-unknown-linux-gnu":
                        self.assertIn("sxtb", asm.stdout)
                        self.assertIn("#0xff", asm.stdout)
                        self.assertIn("sxth", asm.stdout)
                        self.assertIn("uxth", asm.stdout)
                        self.assertIn("#0x1", asm.stdout)

                # Native -O3 shim + --release ABI round-trip for negative/high-bit values
                c_src = tmp / "abi_shim.c"
                c_obj = tmp / "abi_shim.o"
                c_src.write_text(
                    "#include <stdint.h>\n"
                    "#include <stdbool.h>\n"
                    "int8_t pass_i8(int8_t x) { return x; }\n"
                    "uint8_t pass_u8(uint8_t x) { return x; }\n"
                    "int16_t pass_i16(int16_t x) { return x; }\n"
                    "uint16_t pass_u16(uint16_t x) { return x; }\n"
                    "bool pass_bool(bool x) { return x; }\n",
                    encoding="utf-8",
                )
                rc = subprocess.run([clang, "-O3", "-c", str(c_src), "-o", str(c_obj)], capture_output=True, text=True)
                self.assertEqual(rc.returncode, 0, rc.stderr)
                abi_exe = tmp / "abi_bin"
                rb = self.run_salus("build", "--release", "--link-arg", str(c_obj), "-o", str(abi_exe), str(abi_src))
                self.assertEqual(rb.returncode, 0, rb.stderr)
                ra = subprocess.run([str(abi_exe)], capture_output=True, text=True, timeout=30)
                self.assertEqual(ra.returncode, 0, ra.stderr)
                self.assertEqual(ra.stdout, "65788\n")

            # 2. Nested FFI & #[repr(C)] container/enum rejections + positive controls
            for label, code_str, expect_msg in [
                ("ffi_cell_char", 'extern "C" { fn f() -> Cell<char>; }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_channel_char", 'extern "C" { fn f(c: Channel<char>); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_ptr_arc_char", 'extern "C" { fn f(a: *const Arc<char>); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_ptr_opt_char", 'extern "C" { fn f() -> *const Option<char>; }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_ptr_vec_char", 'extern "C" { fn f(v: *const Vec<char>); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_ptr_cell_char", 'extern "C" { fn f(p: *const Cell<char>); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_enum_char", 'enum E { C(char), N }\nextern "C" { fn f(p: *const E); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_rec_node_char", 'struct Node { next: *const Node; ch: char; }\nextern "C" { fn f(p: *const Node); }\nfn main() {}', "Unicode scalar type `char`"),
                ("ffi_cell_range", 'type B = i8 in -1..=1;\nextern "C" { fn f() -> Cell<B>; }\nfn main() {}', "range-constrained type"),
                ("repr_enum_char", 'enum E { C(char), N }\n#[repr(C)]\nstruct S { p: *const E; }\nfn main() {}', "Unicode scalar type `char`"),
                ("repr_vec_char", '#[repr(C)]\nstruct S { p: *const Vec<char>; }\nfn main() {}', "Unicode scalar type `char`"),
                ("repr_cell_char", '#[repr(C)]\nstruct S { p: *const Cell<char>; }\nfn main() {}', "Unicode scalar type `char`"),
            ]:
                bf = self.write_case(tmp, f"{label}.sal", f"module m;\n{code_str}\n")
                rb = self.run_salus("check", str(bf))
                self.assertNotEqual(rb.returncode, 0, f"{label} should fail")
                self.assertIn(expect_msg, rb.stderr, f"{label}: {rb.stderr}")

            for label, code_str in [
                ("ffi_ptr_arc_i8", 'extern "C" { fn f(a: *const Arc<i8>); }\nfn main() {}'),
                ("ffi_ptr_opt_i8", 'extern "C" { fn f() -> *const Option<i8>; }\nfn main() {}'),
                ("ffi_ptr_vec_i8", 'extern "C" { fn f(v: *const Vec<i8>); }\nfn main() {}'),
                ("ffi_rec_node_i8", 'struct OkNode { next: *const OkNode; v: i8; }\nextern "C" { fn f(p: *const OkNode); }\nfn main() {}'),
                ("repr_ptr_vec_i8", '#[repr(C)]\nstruct R { p: *const Vec<i8>; }\nfn main() {}'),
            ]:
                pf = self.write_case(tmp, f"{label}.sal", f"module m;\n{code_str}\n")
                rp = self.run_salus("check", str(pf))
                self.assertEqual(rp.returncode, 0, f"{label} should pass: {rp.stderr}")

            # 3. Generic parameter shadowing (top-level, struct, local fn, generic impl) & char literal
            for tp in ("i8", "i16", "usize", "char"):
                gf = self.write_case(tmp, f"shadow_fn_{tp}.sal", f"module m;\nfn id<{tp}>(x: {tp}) -> {tp} {{ x }}\nfn main() {{}}\n")
                rg = self.run_salus("check", str(gf))
                self.assertNotEqual(rg.returncode, 0, f"fn id<{tp}> should fail")
                self.assertIn("choose a function type parameter", rg.stderr)

                lf = self.write_case(tmp, f"shadow_local_fn_{tp}.sal", f"module m;\nfn main() {{ fn f<{tp}>(x: {tp}) -> {tp} {{ x }} }}\n")
                rlf = self.run_salus("check", str(lf))
                self.assertNotEqual(rlf.returncode, 0, f"local fn f<{tp}> should fail")
                self.assertIn("choose a function type parameter", rlf.stderr)

                imf = self.write_case(
                    tmp,
                    f"shadow_impl_{tp}.sal",
                    f"module m;\nconcept Marker {{}}\nstruct Box<T> {{ x: T; }}\nimpl<{tp}> Marker for Box<{tp}> {{ fn m(&self) {{}} }}\nfn main() {{}}\n",
                )
                rim = self.run_salus("check", str(imf))
                self.assertNotEqual(rim.returncode, 0, f"impl<{tp}> should fail")
                self.assertIn("choose an impl type parameter", rim.stderr)

            sf = self.write_case(tmp, "shadow_struct_char.sal", "module m;\nstruct S<char> { v: i32; }\nfn main() {}\n")
            self.assertNotEqual(self.run_salus("check", str(sf)).returncode, 0)

            lit_t = self.write_case(
                tmp,
                "generic_char_T.sal",
                "module m;\nfn id<T>(x: T) -> T { let bad: i32 = 'T'; x }\nfn main() {}\n",
            )
            rlt = self.run_salus("check", str(lit_t))
            self.assertNotEqual(rlt.returncode, 0)
            self.assertIn("[E_TYPE]", rlt.stderr)

            # 4. Transparent type aliases in const / constexpr, symmetric literal inference, widening & match
            alias_sym = self.write_case(
                tmp,
                "alias_sym.sal",
                "module demo.alias_sym;\n"
                "type Small16 = i16;\n"
                "type UniCh = char;\n"
                "type A = i16;\n"
                "const X8: i8 = -2;\n"
                "const Y16: Small16 = X8 as Small16;\n"
                "const MCH: UniCh = (65 as u8) as UniCh;\n"
                "constexpr fn to_s16(v: i8) -> Small16 { v as Small16 }\n"
                "constexpr fn widen(v: i8) -> i16 { v as A }\n"
                "constexpr fn div_cast() -> i32 { (return 42) as f64 }\n"
                "constexpr fn div_bin(s: i8) -> i32 { (s + (return 42)) as f64 }\n"
                "constexpr fn div_short() -> bool { false && (return true) }\n"
                "const Z16: Small16 = to_s16(-5);\n"
                "const DC: i32 = div_cast();\n"
                "const DB: i32 = div_bin(5);\n"
                "const DS: bool = div_short();\n"
                "fn main() {\n"
                "    type A = bool;\n"
                "    const V: i16 = widen(-1);\n"
                "    const V2: i16 = widen_after(-3);\n"
                "    let x8: i8 = 2;\n"
                "    let s: i8 = 5;\n"
                "    let s8: i8 = 1;\n"
                "    let u8v: u8 = 6;\n"
                "    let x16: i16 = 3;\n"
                "    let us: usize = 3;\n"
                "    let su: usize = 5;\n"
                "    let n32: i32 = 5;\n"
                "    let a = 4 & x8;\n"
                "    let b = (4 | x8) + (5 ^ x8) + (1 << s8) + (8 >> s8) + (7 % x8) + ((-7) % x8) + ((~0) & x8) + ((1 + 2) & x8);\n"
                "    let c = (4 & x16) + (7 % x16);\n"
                "    let d = (4 & us) + (1 << us);\n"
                "    let blk = 1 << { 3 };\n"
                "    let blk_stmt = 1 << { let k = 1.0; 3 };\n"
                "    let cond = 7 % (if true { 3 } else { 4 });\n"
                "    let cond_mix: i8 = 7 % (if true { 3 } else { s });\n"
                "    let cond_unann = 7 % (if true { 3 } else { s });\n"
                "    let into_bit: i64 = 4 & n32.into();\n"
                "    let lp1: i32 = 1 << loop { break 3; };\n"
                "    let lp2: i8 = 7 % loop { break 3; };\n"
                "    let m3a = ((7 % loop { break s; }) as i16) as i32;\n"
                "    let m3b = (1 + loop { break s; }) as i64;\n"
                "    let m1a = (if true { 1 } else { n32 }) as f64;\n"
                "    let m2a = 4 & (if true { 4294967300 } else { su });\n"
                "    let m2b = 4 & (if false { 1 } else if true { 4294967300 } else { su });\n"
                "    let mexpr = 7 % (match true { true => 3, false => 4 });\n"
                "    let w1: i32 = (4 & u8v) as i32;\n"
                "    let w2: i32 = ((4 & x8) as i32) + ((x8 & 4) as i32) + ((7 % x8) as i32) + ((1 << s8) as i32);\n"
                "    let w3: i16 = (4 & x8) as i16;\n"
                "    let w4: i64 = (4 & x8) as i64;\n"
                "    let w5: u64 = (4 & us) as u64;\n"
                "    let aw1: i32 = ((1 + x8) as i32) + ((x8 + 1) as i32) + (((1 + 2) + x8) as i32) +\n"
                "                   ((1 + (if true { 3 } else { x8 })) as i32) + ((1 + loop { break x8; }) as i32);\n"
                "    let aw2: i16 = (1 + x8) as i16;\n"
                "    let aw3: i64 = (1 + x8) as i64;\n"
                "    let aw4: f32 = (1 + x8) as f32;\n"
                "    let msubj: i32 = match (4 & x8) { 0 => 42, _ => 99 };\n"
                "    io::println(f\"{Y16}:{MCH}:{Z16}:{DC}:{DB}:{DS}:{V}:{V2}:{a}:{b}:{c}:{d}:{blk}:{blk_stmt}:{cond}:{cond_mix}:{cond_unann}:{into_bit}:{lp1}:{lp2}:{m3a}:{m3b}:{m1a}:{m2a}:{m2b}:{mexpr}:{w1}:{w2}:{w3}:{w4}:{w5}:{aw1}:{aw2}:{aw3}:{aw4}:{msubj}\");\n"
                "}\n"
                "constexpr fn widen_after(v: i8) -> i16 { v as A }\n",
            )
            self.assert_three_engines(alias_sym, "-2:A:-5:42:42:false:-1:-3:0:23:1:8:8:8:1:1:1:4:8:1:2:6:1:4:4:1:4:3:0:0:0:18:3:3:3:42\n")

            bad_sym = self.write_case(tmp, "bad_sym_narrow.sal", "module m;\nfn main() { let s: i8 = 2; let bad: i32 = 4 & s; }\n")
            rb_sym = self.run_salus("check", str(bad_sym))
            self.assertNotEqual(rb_sym.returncode, 0)
            self.assertIn("[E_TYPE]", rb_sym.stderr)

            bad_arith = self.write_case(tmp, "bad_arith_narrow.sal", "module m;\nfn main() { let s: i8 = 2; let bad: i32 = 1 + s; }\n")
            rba = self.run_salus("check", str(bad_arith))
            self.assertNotEqual(rba.returncode, 0)
            self.assertIn("[E_TYPE]", rba.stderr)

            # 5. Bindgen unnamed/qualified C scalar/pointer/struct parameters & collision safety
            hdr = tmp / "unnamed_scalars.h"
            hdr.write_text(
                "struct Handle;\n"
                "int8_t f_unnamed(signed char, int8_t, unsigned char, short int, unsigned short int, size_t, const uint8_t*, struct Handle*);\n"
                "void f_named(struct Handle* h, signed char x);\n"
                "void f_qual(signed char const, const int8_t, uint8_t const*, const uint8_t* const, struct Handle const*);\n"
                "void f_qnamed(signed char const x, const uint8_t* const buf);\n"
                "void f_collide(int8_t arg1, signed char);\n"
                "void f_perm(short unsigned, char signed, char unsigned, long long unsigned, short unsigned int x);\n",
                encoding="utf-8",
            )
            rbg = self.run_salus("bindgen", str(hdr))
            self.assertEqual(rbg.returncode, 0, rbg.stderr)
            self.assertIn(
                "fn f_unnamed(arg0: i8, arg1: i8, arg2: u8, arg3: i16, arg4: u16, arg5: usize, arg6: *const u8, arg7: *mut Handle) -> i8;",
                rbg.stdout,
            )
            self.assertIn("fn f_named(h: *mut Handle, x: i8);", rbg.stdout)
            self.assertIn(
                "fn f_qual(arg0: i8, arg1: i8, arg2: *const u8, arg3: *const u8, arg4: *const Handle);",
                rbg.stdout,
            )
            self.assertIn("fn f_qnamed(x: i8, buf: *const u8);", rbg.stdout)
            self.assertIn("fn f_collide(arg1: i8, arg2: i8);", rbg.stdout)
            self.assertIn("fn f_perm(arg0: u16, arg1: i8, arg2: u8, arg3: u64, x: u16);", rbg.stdout)
            gen_chk = tmp / "generated_bindgen.sal"
            gen_chk.write_text(rbg.stdout, encoding="utf-8")
            rgc = self.run_salus("check", "--library", str(gen_chk))
            self.assertEqual(rgc.returncode, 0, rgc.stderr)

            for bname, htxt, msg in [
                ("unnamed_plain_char.h", "int f_bad(char);\n", "plain C 'char' by value"),
                ("unnamed_const_char.h", "int f_bad(const char);\n", "plain C 'char' by value"),
                ("unnamed_char_const.h", "int f_bad(char const);\n", "plain C 'char' by value"),
                ("unnamed_byval_struct.h", "struct Handle;\nvoid f_bad(struct Handle);\n", "by value is not representable"),
                ("named_byval_struct.h", "struct Handle;\nvoid f_bad(struct Handle h);\n", "by value is not representable"),
                ("bad_spec_combo1.h", "void f_bad(short long);\n", "unsupported"),
                ("bad_spec_combo2.h", "void f_bad(signed unsigned int);\n", "unsupported"),
            ]:
                bh = tmp / bname
                bh.write_text(htxt, encoding="utf-8")
                rbh = self.run_salus("bindgen", str(bh))
                self.assertNotEqual(rbh.returncode, 0, f"{bname} should fail")
                self.assertIn(msg, rbh.stderr, f"{bname}: {rbh.stderr}")

            # 6. LSP cross-file rename with char literals, format interpolation, UCUM, UTF-16 & type/scalar renames
            lsp_dir = (tmp / "lsp_rename_ws").resolve()
            lsp_dir.mkdir(exist_ok=True)
            h_path = lsp_dir / "h.sal"
            app_path = lsp_dir / "app.sal"
            h_src = "module h;\nexport fn x() -> i32 { 7 }\nexport fn abc() -> i32 { 3 }\nexport fn U() -> i32 { 4 }\n"
            line6 = "    let e: char = '🏥'; io::println(x());"
            line7 = "    io::println(f\"{'\"'} x\");"
            line8 = "    io::println(f\"nested={x()} x\");"
            line9 = "    io::println(x());"
            line10 = "    io::println(f\"\\u{abc} {abc()}\");"
            line11 = "    io::println(f\"{1.0[[hnsf'U]]} {U()}\");"
            line12 = "    let arr = [1, 2]; io::println(arr[U() - 3]);"
            app_src = (
                "module app;\n"
                "import h.{x, abc, U};\n"
                "fn main() {\n"
                "    let hu: f64[[hnsf'U]] = 10.0[[hnsf'U]];\n"
                "    let c: char = 'x';\n"
                "    let q: char = '\"';\n"
                f"{line6}\n"
                f"{line7}\n"
                f"{line8}\n"
                f"{line9}\n"
                f"{line10}\n"
                f"{line11}\n"
                f"{line12}\n"
                "}\n"
            )
            h_path.write_text(h_src, encoding="utf-8")
            app_path.write_text(app_src, encoding="utf-8")
            h_uri = h_path.as_uri()
            app_uri = app_path.as_uri()

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body
                    for body in (json.dumps(m).encode("utf-8") for m in msgs)
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            x_col6 = len(line6[:line6.index("x()")].encode("utf-16-le")) // 2
            x_col8 = len(line8[:line8.index("x()")].encode("utf-16-le")) // 2
            x_col9 = len(line9[:line9.index("x()")].encode("utf-16-le")) // 2
            abc_col10 = len(line10[:line10.index("{abc()}") + 1].encode("utf-16-le")) // 2
            u_col11 = len(line11[:line11.index("U()")].encode("utf-16-le")) // 2
            u_col12 = len(line12[:line12.index("U()")].encode("utf-16-le")) // 2
            x_msgs = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": lsp_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_uri, "languageId": "salus", "version": 1, "text": h_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_uri, "languageId": "salus", "version": 1, "text": app_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_uri}, "position": {"line": 1, "character": 10}, "newName": "val"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_uri}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_uri}, "position": {"line": 2, "character": 10}, "newName": "test_fn"}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_uri}, "position": {"line": 3, "character": 10}, "newName": "new_u"}},
                {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            app_edits = x_msgs[2]["result"]["changes"][app_uri]
            app_lines_edited = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in app_edits)
            self.assertEqual(
                app_lines_edited,
                [
                    (1, 10, 11),
                    (6, x_col6, x_col6 + 1),
                    (8, x_col8, x_col8 + 1),
                    (9, x_col9, x_col9 + 1),
                ],
                app_edits,
            )
            self.assertIn("error", x_msgs[3])
            self.assertEqual(x_msgs[3]["error"]["code"], -32602)

            abc_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in x_msgs[4]["result"]["changes"][app_uri])
            self.assertEqual(abc_edits, [(1, 13, 16), (10, abc_col10, abc_col10 + 3)], x_msgs[4])

            u_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in x_msgs[5]["result"]["changes"][app_uri])
            self.assertEqual(u_edits, [(1, 18, 19), (11, u_col11, u_col11 + 1), (12, u_col12, u_col12 + 1)], x_msgs[5])

            fruit_p = lsp_dir / "fruit.sal"
            fruit_src = "module fruit;\nexport struct Fruit { x: i32; }\nfn main() { let f = Fruit { x: 1 }; }\n"
            fruit_p.write_text(fruit_src, encoding="utf-8")
            fruit_uri = fruit_p.as_uri()
            shadow_p = lsp_dir / "shadow.sal"
            shadow_src = "module shadow;\nimport fruit.{Fruit};\nfn f(Fruit: i32) -> i32 { Fruit }\n"
            shadow_p.write_text(shadow_src, encoding="utf-8")
            shadow_uri = shadow_p.as_uri()
            box_p = lsp_dir / "box_gen.sal"
            box_src = "module box_gen;\nexport struct Box<T> { x: T; }\nfn main() {}\n"
            box_p.write_text(box_src, encoding="utf-8")
            box_uri = box_p.as_uri()
            fruit_reqs = [
                {"jsonrpc": "2.0", "id": 30, "method": "initialize", "params": {"rootUri": lsp_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": fruit_uri, "languageId": "salus", "version": 1, "text": fruit_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": shadow_uri, "languageId": "salus", "version": 1, "text": shadow_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": box_uri, "languageId": "salus", "version": 1, "text": box_src}}},
            ]
            for rid, new_id in enumerate(("i8", "i16", "usize", "char", "i32", "Option", "Vec", "Berry"), start=31):
                fruit_reqs.append({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "method": "textDocument/rename",
                    "params": {"textDocument": {"uri": fruit_uri}, "position": {"line": 1, "character": 15}, "newName": new_id},
                })
            # Local param `Fruit` shadowing imported `Fruit`
            fruit_reqs.append({"jsonrpc": "2.0", "id": 50, "method": "textDocument/rename", "params": {"textDocument": {"uri": shadow_uri}, "position": {"line": 2, "character": 5}, "newName": "i8"}})
            fruit_reqs.append({"jsonrpc": "2.0", "id": 51, "method": "textDocument/rename", "params": {"textDocument": {"uri": shadow_uri}, "position": {"line": 2, "character": 5}, "newName": "Pear"}})
            # Generic struct `Box<T>` and type param `T` rules
            fruit_reqs.append({"jsonrpc": "2.0", "id": 52, "method": "textDocument/rename", "params": {"textDocument": {"uri": box_uri}, "position": {"line": 1, "character": 15}, "newName": "Option"}})
            fruit_reqs.append({"jsonrpc": "2.0", "id": 53, "method": "textDocument/rename", "params": {"textDocument": {"uri": box_uri}, "position": {"line": 1, "character": 18}, "newName": "_"}})
            fruit_reqs.append({"jsonrpc": "2.0", "id": 54, "method": "textDocument/rename", "params": {"textDocument": {"uri": box_uri}, "position": {"line": 1, "character": 18}, "newName": "Option"}})
            fruit_reqs.append({"jsonrpc": "2.0", "id": 55, "method": "textDocument/rename", "params": {"textDocument": {"uri": box_uri}, "position": {"line": 1, "character": 18}, "newName": "i8"}})
            fruit_reqs.append({"jsonrpc": "2.0", "id": 56, "method": "textDocument/rename", "params": {"textDocument": {"uri": box_uri}, "position": {"line": 1, "character": 18}, "newName": "U"}})
            fruit_reqs.extend([
                {"jsonrpc": "2.0", "id": 60, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            fruit_res = run_lsp_msgs(fruit_reqs)
            for rid in (31, 32, 33, 34, 35):
                self.assertIn("error", fruit_res[rid], f"struct rename id={rid}: {fruit_res[rid]}")
                self.assertEqual(fruit_res[rid]["error"]["code"], -32602)
            for rid, name in ((36, "Option"), (37, "Vec")):
                self.assertIn("result", fruit_res[rid], f"non-generic struct -> {name}: {fruit_res[rid]}")
            berry_edits = fruit_res[38]["result"]["changes"][fruit_uri]
            self.assertEqual(
                sorted((ed["range"]["start"]["line"], ed["range"]["start"]["character"], ed["range"]["end"]["character"]) for ed in berry_edits),
                [(1, 14, 19), (2, 20, 25)],
                berry_edits,
            )
            self.assertTrue(all(ed["newText"] == "Berry" for ed in berry_edits))
            shadow_berry_edits = fruit_res[38]["result"]["changes"].get(shadow_uri, [])
            self.assertEqual(
                [(ed["range"]["start"]["line"], ed["range"]["start"]["character"], ed["range"]["end"]["character"]) for ed in shadow_berry_edits],
                [(1, 14, 19)],
                shadow_berry_edits,
            )
            for rid in (50, 51):
                changes = fruit_res[rid]["result"]["changes"]
                self.assertEqual(set(changes.keys()), {shadow_uri}, fruit_res[rid])
                self.assertEqual(len(changes[shadow_uri]), 2, fruit_res[rid])
            for rid in (52, 53, 54, 55):
                self.assertIn("error", fruit_res[rid], f"generic rename id={rid}: {fruit_res[rid]}")
                self.assertEqual(fruit_res[rid]["error"]["code"], -32602)
            self.assertIn("result", fruit_res[56])

            local_r = lsp_dir / "local_r.sal"
            local_src = "module local_r;\nfn main() {\n    let old_name: i32 = 1;\n    io::println(old_name);\n}\n"
            local_r.write_text(local_src, encoding="utf-8")
            local_uri = local_r.as_uri()
            local_reqs = [
                {"jsonrpc": "2.0", "id": 10, "method": "initialize", "params": {"rootUri": lsp_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": local_uri, "languageId": "salus", "version": 1, "text": local_src}}},
            ]
            for rid, new_id in enumerate(("i8", "i16", "usize", "char", "i128"), start=11):
                local_reqs.append({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "method": "textDocument/rename",
                    "params": {"textDocument": {"uri": local_uri}, "position": {"line": 2, "character": 8}, "newName": new_id},
                })
            local_reqs.extend([
                {"jsonrpc": "2.0", "id": 20, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            local_res = run_lsp_msgs(local_reqs)
            for rid, new_id in ((11, "i8"), (12, "i16"), (13, "usize"), (14, "char")):
                self.assertIn("result", local_res[rid], f"rename to {new_id}: {local_res[rid]}")
                edits = local_res[rid]["result"]["changes"][local_uri]
                self.assertTrue(len(edits) >= 2 and all(ed["newText"] == new_id for ed in edits))
            self.assertIn("error", local_res[15])
            self.assertEqual(local_res[15]["error"]["code"], -32602)

    def test_stage7a_r6_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. Contextual aggregate & unit arithmetic casts + nested/mixed widening (M1, M2, m1)
            cast_src = (
                "module r6_casts;\n"
                "fn make_ok() -> Result<i32> {\n"
                "    (Ok(()) as Result<void>)?;\n"
                "    Ok(1)\n"
                "}\n"
                "fn main() {\n"
                "    let okv = make_ok();\n"
                "    match okv {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(_) => io::println(0),\n"
                "    }\n"
                "    let opt = Some([10, 20]) as Option<[i32; 2]>;\n"
                "    match opt {\n"
                "        Some(a) => io::println(a[0] + a[1]),\n"
                "        None => io::println(0),\n"
                "    }\n"
                "    let nonev = None as Option<i32>;\n"
                "    io::println(nonev.is_none());\n"
                "    let tup = (4, 5) as (i32, i32);\n"
                "    io::println(tup.0 + tup.1);\n"
                "    let ms_val: i32[ms] = (1[s] + 2[s]) as i32[ms];\n"
                "    io::println(ms_val == 3000[ms]);\n"
                "    let f32_u: f32[mg] = (1.5[mg] + 2.0[mg]) as f32[mg];\n"
                "    io::println(f32_u == 3.5[mg]);\n"
                "    let n: i32 = 12;\n"
                "    let w64: i64 = (4 & n.into()) as i64;\n"
                "    io::println(w64);\n"
                "    let f: f32 = 2.5;\n"
                "    let c32: f32 = (if true { 1 } else { f }) as f32;\n"
                "    io::println(c32 == 1.0);\n"
                "    let c64: f64 = ((1 + 2) + f) as f64;\n"
                "    io::println(c64 == 5.5);\n"
                "    let s: i8 = 3;\n"
                "    let i_a: i16 = (if true { 1 } else { s }) as i16;\n"
                "    let i_b: i16 = (if false { s } else { 4 }) as i16;\n"
                "    let i_c: i32 = (if true { s } else { 5 }) as i32;\n"
                "    let l_a: i16 = (7 % loop { break s; }) as i16;\n"
                "    let l_b: i64 = (1 + loop { break s; }) as i64;\n"
                "    let l_c: f64 = (1 + loop { break s; }) as f64;\n"
                "    let m_a: i16 = (match true { true => 1, false => s }) as i16;\n"
                "    io::println(i_a + i_b + l_a);\n"
                "    io::println(i_c);\n"
                "    io::println(l_b);\n"
                "    io::println(l_c == 4.0);\n"
                "    io::println(m_a);\n"
                "}\n"
            )
            cast_file = self.write_case(root, "r6_casts.sal", cast_src)
            self.assert_three_engines(
                cast_file,
                "1\n30\ntrue\n9\ntrue\ntrue\n4\ntrue\ntrue\n6\n3\n4\ntrue\n1\n",
            )

            # Consolidated struct/impl type-parameter validation error ordering (N1)
            for name, code, msg in (
                ("bad_struct_tp.sal", "module bad_struct_tp;\nstruct S<Option> { x: Option; }\nfn main() {}\n",
                 "choose a struct type parameter distinct from built-in types"),
                ("bad_struct_prim.sal", "module bad_struct_prim;\nstruct S<i32> { x: i32; }\nfn main() {}\n",
                 "conflicts with a built-in type"),
                ("bad_impl_tp.sal", "module bad_impl_tp;\nconcept C { fn g(self); }\nstruct S { x: i32; }\nimpl<Option> C for S { fn g(self) {} }\nfn main() {}\n",
                 "choose an impl type parameter distinct from built-in types"),
            ):
                p = self.write_case(root, name, code)
                r = self.run_salus("check", str(p))
                self.assertNotEqual(r.returncode, 0, name)
                self.assertIn(msg, r.stderr, name)

            # 2. LSP parser-derived masking, shadowing, export refs, explicit alias, fn<T> binders (M3, m2-m7)
            lsp_dir = root / "lsp_r6"
            lsp_dir.mkdir()

            def utf16_col(line_text: str, marker: str, occurrence: int = 0) -> int:
                idx = -1
                start = 0
                for _ in range(occurrence + 1):
                    idx = line_text.index(marker, start)
                    start = idx + 1
                return len(line_text[:idx].encode("utf-16-le")) // 2

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # M3 + m2 + m7
            mod_m = lsp_dir / "m.sal"
            mod_m_src = (
                "module m;\n"
                "export fn mg() -> i32 { 1 }\n"
                "export fn U() -> i32 { 2 }\n"
                "export fn abc() -> i32 { 3 }\n"
            )
            mod_m.write_text(mod_m_src, encoding="utf-8")
            mod_m_uri = mod_m.as_uri()

            app_m = lsp_dir / "app_m.sal"
            app_m_src = (
                "module app_m;\n"
                "import m.{mg, U, abc};\n"
                "type Dose = f64[mg];\n"
                "fn main() {\n"
                "    let n: Dose = 10.0 [mg];\n"
                "    let f64 = [10, 20, 30];\n"
                "    io::println(mg());\n"
                "    io::println(f\"1[{U()}] {U()}\");\n"
                "    io::println(f64[U()-3]);\n"
                "    let ch: char = 'U';\n"
                "    let unit_uc = 1.0 [[hnsf'U]];\n"
                "    let esc = \"\\u{abc}\";\n"
                "    io::println(n);\n"
                "    io::println(ch);\n"
                "    io::println(unit_uc);\n"
                "    io::println(esc);\n"
                "    io::println(abc());\n"
                "}\n"
            )
            app_m.write_text(app_m_src, encoding="utf-8")
            app_m_uri = app_m.as_uri()
            app_lines = app_m_src.splitlines()

            res_m = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": lsp_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": mod_m_uri, "languageId": "salus", "version": 1, "text": mod_m_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_m_uri, "languageId": "salus", "version": 1, "text": app_m_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": mod_m_uri}, "position": {"line": 1, "character": 10}, "newName": "g"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": mod_m_uri}, "position": {"line": 2, "character": 10}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": app_m_uri}, "position": {"line": 9, "character": utf16_col(app_lines[9], "U'")}, "newName": "W"}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": app_m_uri}, "position": {"line": 10, "character": utf16_col(app_lines[10], "U]]")}, "newName": "W"}},
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": app_m_uri}, "position": {"line": 11, "character": utf16_col(app_lines[11], "abc}")}, "newName": "xyz"}},
                {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])

            mg_app_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in res_m[2]["result"]["changes"][app_m_uri])
            self.assertEqual(
                mg_app_edits,
                [(1, 10, 12), (6, utf16_col(app_lines[6], "mg()"), utf16_col(app_lines[6], "mg()") + 2)],
                mg_app_edits,
            )
            u_app_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in res_m[3]["result"]["changes"][app_m_uri])
            u_l7_a = utf16_col(app_lines[7], "U()", 0)
            u_l7_b = utf16_col(app_lines[7], "U()", 1)
            u_l8 = utf16_col(app_lines[8], "U()-3")
            self.assertEqual(
                u_app_edits,
                [(1, 14, 15), (7, u_l7_a, u_l7_a + 1), (7, u_l7_b, u_l7_b + 1), (8, u_l8, u_l8 + 1)],
                u_app_edits,
            )
            for rid in (4, 5, 6):
                self.assertIsNone(res_m[rid]["result"], f"cursor inside literal/unit/escape id={rid}: {res_m[rid]}")

            # m3 wildcard shadowing + unshadowed call in same file
            wild_dir = root / "lsp_wild"
            wild_dir.mkdir()
            w_exp = wild_dir / "fruit_w.sal"
            w_exp_src = "module fruit_w;\nexport fn Fruit() -> i32 { 7 }\n"
            w_exp.write_text(w_exp_src, encoding="utf-8")
            w_exp_uri = w_exp.as_uri()
            w_imp = wild_dir / "app_w.sal"
            w_imp_src = (
                "module app_w;\n"
                "import fruit_w.*;\n"
                "fn f(Fruit: i32) -> i32 { Fruit }\n"
                "fn g() -> i32 { Fruit() }\n"
            )
            w_imp.write_text(w_imp_src, encoding="utf-8")
            w_imp_uri = w_imp.as_uri()
            res_w = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": wild_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_exp_uri, "languageId": "salus", "version": 1, "text": w_exp_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_imp_uri, "languageId": "salus", "version": 1, "text": w_imp_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": w_exp_uri}, "position": {"line": 1, "character": 10}, "newName": "Berry"}},
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            w_imp_edits = [(e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in res_w[2]["result"]["changes"][w_imp_uri]]
            self.assertEqual(w_imp_edits, [(3, 16, 21)], w_imp_edits)

            # m4 same-module export ref rename + m5 `import h.{foo as foo};` + m6 `fn id<T>` with `import h.{T};`
            rel_dir = root / "lsp_rel"
            rel_dir.mkdir()
            h_rel = rel_dir / "h.sal"
            h_rel_src = (
                "module h;\n"
                "export fn U() -> i32 { 1 }\n"
                "fn helper() -> i32 { U() }\n"
                "export fn foo() -> i32 { 2 }\n"
                "export struct T { v: i32; }\n"
            )
            h_rel.write_text(h_rel_src, encoding="utf-8")
            h_rel_uri = h_rel.as_uri()
            imp_w = rel_dir / "imp_w.sal"
            imp_w_src = "module imp_w;\nimport h.*;\nfn main() { io::println(U()); }\n"
            imp_w.write_text(imp_w_src, encoding="utf-8")
            imp_w_uri = imp_w.as_uri()
            res_rel1 = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": rel_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_rel_uri, "languageId": "salus", "version": 1, "text": h_rel_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": imp_w_uri, "languageId": "salus", "version": 1, "text": imp_w_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_rel_uri}, "position": {"line": 2, "character": 21}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_rel_uri}, "position": {"line": 2, "character": 21}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertIn("error", res_rel1[2], res_rel1[2])
            self.assertEqual(res_rel1[2]["error"]["code"], -32602)
            self.assertIn(imp_w_uri, res_rel1[3]["result"]["changes"], res_rel1[3])

            # Replace imp_w with `foo as foo` and `fn id<T>` files for clean isolated checks (m5, m6)
            imp_w.unlink()
            al_p = rel_dir / "aliased.sal"
            al_src = (
                "module aliased;\n"
                "import h.{foo as foo, T};\n"
                "fn id<T>(x: T) -> T { x }\n"
                "fn main() { io::println(foo()); }\n"
            )
            al_p.write_text(al_src, encoding="utf-8")
            al_uri = al_p.as_uri()
            res_rel2 = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": rel_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_rel_uri, "languageId": "salus", "version": 1, "text": h_rel_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": al_uri, "languageId": "salus", "version": 1, "text": al_src}}},
                # m5: rename foo -> baz, foo -> i8 (legal since alias is preserved)
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_rel_uri}, "position": {"line": 3, "character": 10}, "newName": "baz"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_rel_uri}, "position": {"line": 3, "character": 10}, "newName": "i8"}},
                # m5 cursor on `as foo` and `foo()` in body
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": al_uri}, "position": {"line": 1, "character": 17}, "newName": "qux"}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": al_uri}, "position": {"line": 3, "character": 25}, "newName": "qux"}},
                # m6: rename fn id<T> binder `T` -> Option (reject) and `T` -> `U` (local fn only, not h.sal)
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": al_uri}, "position": {"line": 2, "character": 6}, "newName": "Option"}},
                {"jsonrpc": "2.0", "id": 7, "method": "textDocument/rename", "params": {"textDocument": {"uri": al_uri}, "position": {"line": 2, "character": 6}, "newName": "U"}},
                {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            al_baz_edits = [(e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in res_rel2[2]["result"]["changes"][al_uri]]
            self.assertEqual(al_baz_edits, [(1, 10, 13)], al_baz_edits)
            self.assertIn("result", res_rel2[3], res_rel2[3])
            self.assertEqual(res_rel2[3]["result"]["changes"][al_uri][0]["newText"], "i8")
            self.assertIsNone(res_rel2[4]["result"], res_rel2[4])
            self.assertIsNone(res_rel2[5]["result"], res_rel2[5])
            self.assertIn("error", res_rel2[6], res_rel2[6])
            self.assertEqual(res_rel2[6]["error"]["code"], -32602)
            self.assertEqual(set(res_rel2[7]["result"]["changes"].keys()), {al_uri}, res_rel2[7])
            fn_t_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in res_rel2[7]["result"]["changes"][al_uri])
            self.assertEqual(fn_t_edits, [(2, 6, 7), (2, 12, 13), (2, 18, 19)], fn_t_edits)

            # 3. bindgen m8, m9, m10
            bg_ok = root / "ok.h"
            bg_ok.write_text("void f(int size_t);\nvoid g(int *int32_t);\n", encoding="utf-8")
            r_bg_ok = self.run_salus("bindgen", str(bg_ok))
            self.assertEqual(r_bg_ok.returncode, 0, r_bg_ok.stderr)
            self.assertIn("fn f(size_t: i32);", r_bg_ok.stdout)
            self.assertIn("fn g(int32_t: *mut i32);", r_bg_ok.stdout)

            for bad_h_name, bad_h_text in (
                ("arr.h", "void f(short unsigned xs[4]);\n"),
                ("void2.h", "void f(int x, void);\n"),
                ("void_param.h", "void f(void x);\n"),
            ):
                bp = root / bad_h_name
                bp.write_text(bad_h_text, encoding="utf-8")
                rb = self.run_salus("bindgen", str(bp))
                self.assertNotEqual(rb.returncode, 0, f"{bad_h_name} unexpectedly succeeded:\n{rb.stdout}")
                self.assertIn("E_SYNTAX", rb.stderr, bad_h_name)

    def test_stage7a_r7_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. M1, m1, m2, m3 inference fixes across AST/MIR/Native
            r7_src = (
                "module r7_infer;\n"
                "fn main() {\n"
                "    let n: i32 = 3;\n"
                "    let a: i64 = (n + 1) as i64;\n"
                "    let b: i64 = (1 + n) as i64;\n"
                "    let c: i64 = (n % 2) as i64;\n"
                "    let d: i64 = (n & 1) as i64;\n"
                "    let e: i64 = ((n + 1) + 2) as i64;\n"
                "    io::println(a);\n"
                "    io::println(b);\n"
                "    io::println(c);\n"
                "    io::println(d);\n"
                "    io::println(e);\n"
                "    let s: i8 = 3;\n"
                "    let m1_a: i16 = (loop { if false { break 1; } break s; }) as i16;\n"
                "    let m1_b: i16 = (loop { if false { break s; } break 1; }) as i16;\n"
                "    let f: f32 = 2.5;\n"
                "    let m1_c: f64 = (loop { if false { break 1.5; } break f; }) as f64;\n"
                "    io::println(m1_a);\n"
                "    io::println(m1_b);\n"
                "    io::println(m1_c == 2.5);\n"
                "    io::println((3 & 7) == s);\n"
                "    io::println((7 % 4) == s);\n"
                "    io::println((~0) < s);\n"
                "    let u: u8 = 255;\n"
                "    io::println((~0) == u);\n"
                "    let m3_a: f64 = ((1.5 + 2.5) + f) as f64;\n"
                "    let m3_b: f64 = (if true { 1.5 + 2.5 } else { f }) as f64;\n"
                "    let m3_c: f64 = (match true { true => 1.5 + 2.5, false => f }) as f64;\n"
                "    io::println(m3_a == 6.5);\n"
                "    io::println(m3_b == 4.0);\n"
                "    io::println(m3_c == 4.0);\n"
                "}\n"
            )
            r7_file = self.write_case(root, "r7_infer.sal", r7_src)
            self.assert_three_engines(
                r7_file,
                "4\n4\n1\n1\n6\n3\n1\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n",
            )

            bad_loop = self.write_case(
                root,
                "bad_loop_r7.sal",
                "module bad_loop_r7;\nfn main() {\n    let s: i8 = 3;\n    let x: i16 = (loop { if false { break 1000; } break s; }) as i16;\n}\n",
            )
            r_bad_loop = self.run_salus("check", str(bad_loop))
            self.assertNotEqual(r_bad_loop.returncode, 0)
            self.assertIn("E_TYPE", r_bad_loop.stderr)

            def utf16_col(line_text: str, marker: str, occurrence: int = 0) -> int:
                idx = -1
                start = 0
                for _ in range(occurrence + 1):
                    idx = line_text.index(marker, start)
                    start = idx + 1
                return len(line_text[:idx].encode("utf-16-le")) // 2

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # 2. M2, M4, m4: `'U'` + `export fn U` on same line + bidirectional exporter helper + reference dedup
            m2_dir = root / "lsp_m2"
            m2_dir.mkdir()
            h_lit = m2_dir / "h_lit.sal"
            h_lit_src = (
                "module h_lit;\n"
                "fn c() -> char { 'U' } export fn U() -> i32 { 1 }\n"
                "fn helper() -> i32 { U() }\n"
            )
            h_lit.write_text(h_lit_src, encoding="utf-8")
            h_lit_uri = h_lit.as_uri()
            h_lines = h_lit_src.splitlines()

            imp_lit = m2_dir / "imp_lit.sal"
            imp_lit_src = (
                "module imp_lit;\n"
                "import h_lit.{U};\n"
                "fn main() { io::println(U()); }\n"
            )
            imp_lit.write_text(imp_lit_src, encoding="utf-8")
            imp_lit_uri = imp_lit.as_uri()
            imp_lines = imp_lit_src.splitlines()

            m2_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m2_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_lit_uri, "languageId": "salus", "version": 1, "text": h_lit_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": imp_lit_uri, "languageId": "salus", "version": 1, "text": imp_lit_src}}},
                # Cursor on `'U'` -> must not rename
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_lit_uri}, "position": {"line": 1, "character": utf16_col(h_lines[1], "U'")}, "newName": "V"}},
                # Rename from helper -> i8 must reject; rename to V must target export U (not 'U')
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_lit_uri}, "position": {"line": 2, "character": utf16_col(h_lines[2], "U()")}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_lit_uri}, "position": {"line": 2, "character": utf16_col(h_lines[2], "U()")}, "newName": "V"}},
                # Importer-initiated rename must update exporter decl + helper()
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": imp_lit_uri}, "position": {"line": 2, "character": utf16_col(imp_lines[2], "U()")}, "newName": "V"}},
                # Helper-initiated references with includeDeclaration=True must have 4 unique locs (no dup decl)
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/references", "params": {"textDocument": {"uri": h_lit_uri}, "position": {"line": 2, "character": utf16_col(h_lines[2], "U()")}, "context": {"includeDeclaration": True}}},
                # Importer-initiated references (True and False) must include helper() in h_lit.sal
                {"jsonrpc": "2.0", "id": 7, "method": "textDocument/references", "params": {"textDocument": {"uri": imp_lit_uri}, "position": {"line": 2, "character": utf16_col(imp_lines[2], "U()")}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 8, "method": "textDocument/references", "params": {"textDocument": {"uri": imp_lit_uri}, "position": {"line": 2, "character": utf16_col(imp_lines[2], "U()")}, "context": {"includeDeclaration": False}}},
                {"jsonrpc": "2.0", "id": 9, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            u_decl_col = utf16_col(h_lines[1], "U()")
            u_helper_col = utf16_col(h_lines[2], "U()")
            expected_h_edits = [(1, u_decl_col, u_decl_col + 1), (2, u_helper_col, u_helper_col + 1)]
            self.assertIsNone(m2_res[2]["result"], m2_res[2])
            self.assertIn("error", m2_res[3], m2_res[3])
            self.assertEqual(m2_res[3]["error"]["code"], -32602)
            for rid in (4, 5):
                h_ed = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"], e["range"]["end"]["character"]) for e in m2_res[rid]["result"]["changes"][h_lit_uri])
                self.assertEqual(h_ed, expected_h_edits, f"rid={rid}: {m2_res[rid]}")
                self.assertEqual(len(m2_res[rid]["result"]["changes"][imp_lit_uri]), 2, m2_res[rid])
            refs_helper = m2_res[6]["result"]
            self.assertEqual(len(refs_helper), 4, refs_helper)
            refs_imp_true = m2_res[7]["result"]
            self.assertEqual(len(refs_imp_true), 4, refs_imp_true)
            refs_imp_false = m2_res[8]["result"]
            h_false = [(r["range"]["start"]["line"], r["range"]["start"]["character"]) for r in refs_imp_false if r["uri"] == h_lit_uri]
            self.assertEqual(h_false, [(2, u_helper_col)], refs_imp_false)

            # 3. M3 multi-module aliased same orig_name + m5 whitespace/multiline + m6 dotted single-member & re-export
            m3_dir = root / "lsp_m3"
            (m3_dir / "ward").mkdir(parents=True)
            (m3_dir / "lib").mkdir(parents=True)
            w_left = m3_dir / "ward" / "left.sal"
            w_right = m3_dir / "ward" / "right.sal"
            w_app = m3_dir / "app_ward.sal"
            w_left_src = "module ward.left;\nexport fn dose(x: i32) -> i32 { x + 1 }\n"
            w_right_src = "module ward.right;\nexport fn dose(x: i32) -> i32 { x + 2 }\n"
            w_app_src = (
                "module app_ward;\n"
                "import ward.left.{dose as one};\n"
                "import ward.right.{dose as two};\n"
                "fn f() -> i32 { one(1) + two(2) }\n"
            )
            w_left.write_text(w_left_src, encoding="utf-8")
            w_right.write_text(w_right_src, encoding="utf-8")
            w_app.write_text(w_app_src, encoding="utf-8")
            w_left_uri, w_right_uri, w_app_uri = w_left.as_uri(), w_right.as_uri(), w_app.as_uri()
            w_app_lines = w_app_src.splitlines()

            m5_a = m3_dir / "m5_space.sal"
            m5_a_src = "module m5_space;\nimport ward.right. {dose};\nfn g() -> i32 { dose(3) }\n"
            m5_b = m3_dir / "m5_multi.sal"
            m5_b_src = "module m5_multi;\nimport ward.right.{dose as\n                   dose};\nfn g() -> i32 { dose(4) }\n"
            m5_a.write_text(m5_a_src, encoding="utf-8")
            m5_b.write_text(m5_b_src, encoding="utf-8")
            m5_a_uri, m5_b_uri = m5_a.as_uri(), m5_b.as_uri()

            lib_now = m3_dir / "lib" / "now.sal"
            lib_now_src = "module lib.now;\nexport fn seven() -> i32 { 7 }\nexport fn pub_fn() -> i32 { 1 }\n"
            lib_now.write_text(lib_now_src, encoding="utf-8")
            lib_now_uri = lib_now.as_uri()

            dot_imp = m3_dir / "dot_imp.sal"
            dot_imp_src = "module dot_imp;\nimport lib.now.seven;\nfn main() { io::println(seven()); }\n"
            dot_imp.write_text(dot_imp_src, encoding="utf-8")
            dot_imp_uri = dot_imp.as_uri()

            reex_p = m3_dir / "reex.sal"
            reex_src = "module reex;\nexport import lib.now.{pub_fn};\nfn main() {}\n"
            reex_p.write_text(reex_src, encoding="utf-8")
            reex_uri = reex_p.as_uri()

            m3_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_app_uri, "languageId": "salus", "version": 1, "text": w_app_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_right_uri, "languageId": "salus", "version": 1, "text": w_right_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": lib_now_uri, "languageId": "salus", "version": 1, "text": lib_now_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": dot_imp_uri, "languageId": "salus", "version": 1, "text": dot_imp_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": reex_uri, "languageId": "salus", "version": 1, "text": reex_src}}},
                # M3 + m5: rename `dose` inside second import `ward.right.{dose as two}`
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": w_app_uri}, "position": {"line": 2, "character": utf16_col(w_app_lines[2], "dose")}, "newName": "calc"}},
                # m6: dotted `import lib.now.seven;` rejects rename to `i8`, allows rename to `eight`
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": lib_now_uri}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": lib_now_uri}, "position": {"line": 1, "character": 10}, "newName": "eight"}},
                # m6: re-export `export import lib.now.{pub_fn};` exempt from reserved-selection error
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": lib_now_uri}, "position": {"line": 2, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            changes_m3 = m3_res[2]["result"]["changes"]
            self.assertNotIn(w_left_uri, changes_m3, changes_m3)
            self.assertIn(w_right_uri, changes_m3, changes_m3)
            self.assertEqual([(e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in changes_m3[w_app_uri]], [(2, 19)], changes_m3)
            self.assertEqual(sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in changes_m3[m5_a_uri]), [(1, 20), (2, 16)], changes_m3)
            self.assertEqual([(e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in changes_m3[m5_b_uri]], [(1, 19)], changes_m3)

            self.assertIn("error", m3_res[3], m3_res[3])
            self.assertEqual(m3_res[3]["error"]["code"], -32602)
            dot_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in m3_res[4]["result"]["changes"][dot_imp_uri])
            self.assertEqual(dot_edits, [(1, 15), (2, 24)], m3_res[4])
            self.assertIn("result", m3_res[5], m3_res[5])
            self.assertEqual([(e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in m3_res[5]["result"]["changes"][reex_uri]], [(1, utf16_col(reex_src.splitlines()[1], "pub_fn"))], m3_res[5])

            # 4. m7: bindgen keyword sanitization + identifier checks
            bg_kw = root / "kw.h"
            bg_kw.write_text("void f(short in, int8_t type);\nvoid g(short in, short in_);\n", encoding="utf-8")
            r_kw = self.run_salus("bindgen", str(bg_kw))
            self.assertEqual(r_kw.returncode, 0, r_kw.stderr)
            self.assertIn("fn f(in_: i16, type_: i8);", r_kw.stdout)
            self.assertIn("fn g(in_1: i16, in_: i16);", r_kw.stdout)
            gen_sal = self.write_case(root, "gen_kw.sal", r_kw.stdout)
            r_chk = self.run_salus("check", "--library", str(gen_sal))
            self.assertEqual(r_chk.returncode, 0, r_chk.stderr)

            for bad_name, bad_text in (
                ("bad_fn.h", "short 2bad(void);\n"),
                ("bad_tag.h", "void f(struct 123 *v);\n"),
                ("bad_opaque.h", "struct 123;\n"),
            ):
                p = self.write_case(root, bad_name, bad_text)
                rb = self.run_salus("bindgen", str(p))
                self.assertNotEqual(rb.returncode, 0, f"{bad_name} succeeded:\n{rb.stdout}")
                self.assertIn("E_SYNTAX", rb.stderr, bad_name)

    def test_stage7a_r8_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. m2 (literal-only block break), m3 (literal-valued loop ordering), m4 (quantity if asymmetry)
            r8_src = (
                "module r8_infer;\n"
                "fn main() {\n"
                "    let s: i8 = 3;\n"
                "    let m2_a: i16 = (loop { if false { break { 1 }; } break s; }) as i16;\n"
                "    let f: f32 = 2.5;\n"
                "    let m2_b: f64 = (loop { if false { break { 1.5 }; } break f; }) as f64;\n"
                "    let q: i32[mg] = 3[mg];\n"
                "    let m2_c: i32[mg] = loop { if false { break { 1[mg] }; } break q; };\n"
                "    let m2_d: f64[mg] = (loop { if false { break { 1[mg] }; } break q; }) as f64[mg];\n"
                "    let n: i32 = 4;\n"
                "    let m3_a: i64 = ((loop { break 1; }) + n) as i64;\n"
                "    let m3_b: i64 = (n + (loop { break 1; })) as i64;\n"
                "    let m3_c: f64 = ((loop { break 1.5; }) + f) as f64;\n"
                "    let m3_d: bool = (loop { break 1; }) < n;\n"
                "    let m3_e: bool = (loop { break 1[mg]; }) < q;\n"
                "    let m4_a: f64[mg] = (if true { 1[mg] } else { q }) as f64[mg];\n"
                "    let n64: i64[mg] = 4[mg];\n"
                "    let m4_b = if true { 2[mg] } else { n64 };\n"
                "    let m4_c = if false { 2[mg] } else { n64 };\n"
                "    io::println(m2_a);\n"
                "    io::println(m2_b == 2.5);\n"
                "    io::println(m2_c == 3[mg]);\n"
                "    io::println(m2_d == 3[mg]);\n"
                "    io::println(m3_a);\n"
                "    io::println(m3_b);\n"
                "    io::println(m3_c == 4.0);\n"
                "    io::println(m3_d);\n"
                "    io::println(m3_e);\n"
                "    io::println(m4_a == 1[mg]);\n"
                "    io::println(m4_b == 2[mg]);\n"
                "    io::println(m4_c == 4[mg]);\n"
                "}\n"
            )
            r8_file = self.write_case(root, "r8_infer.sal", r8_src)
            self.assert_three_engines(
                r8_file,
                "3\ntrue\ntrue\ntrue\n5\n5\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n",
            )

            bad_block_loop = self.write_case(
                root,
                "bad_block_loop_r8.sal",
                "module bad_block_loop_r8;\nfn main() {\n    let s: i8 = 3;\n    let x: i16 = (loop { if false { break { 1000 }; } break s; }) as i16;\n}\n",
            )
            r_bad = self.run_salus("check", str(bad_block_loop))
            self.assertNotEqual(r_bad.returncode, 0)
            self.assertIn("E_TYPE", r_bad.stderr)

            def utf16_col(line_text: str, marker: str, occurrence: int = 0) -> int:
                idx = -1
                start = 0
                for _ in range(occurrence + 1):
                    idx = line_text.index(marker, start)
                    start = idx + 1
                return len(line_text[:idx].encode("utf-16-le")) // 2

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # 2. M1: independent subprojects sharing module names under one workspace root
            m1_dir = root / "lsp_m1"
            pa, pb = m1_dir / "proj_a", m1_dir / "proj_b"
            (pa / "lib").mkdir(parents=True)
            (pb / "lib").mkdir(parents=True)

            pa_left = pa / "left.sal"
            pa_caller = pa / "caller.sal"
            pb_left = pb / "left.sal"
            pb_caller = pb / "caller.sal"
            pa_left_src = "module left;\nexport fn U() -> i32 { 1 }\n"
            pa_caller_src = "module caller;\nimport left.U;\nfn main() { io::println(U()); }\n"
            pb_left_src = "module left;\nexport fn U() -> i32 { 2 }\n"
            pb_caller_src = "module caller;\nimport left.U;\nfn main() { io::println(U()); }\n"
            pa_left.write_text(pa_left_src, encoding="utf-8")
            pa_caller.write_text(pa_caller_src, encoding="utf-8")
            pb_left.write_text(pb_left_src, encoding="utf-8")
            pb_caller.write_text(pb_caller_src, encoding="utf-8")

            pa_h = pa / "lib" / "h.sal"
            pa_repo = pa / "lib" / "repo.sal"
            pa_end = pa / "end.sal"
            pb_h = pb / "lib" / "h.sal"
            pb_repo = pb / "lib" / "repo.sal"
            pb_end = pb / "end.sal"
            for h_p, val in ((pa_h, 10), (pb_h, 20)):
                h_p.write_text(f"module lib.h;\nexport fn K() -> i32 {{ {val} }}\n", encoding="utf-8")
            for repo_p in (pa_repo, pb_repo):
                repo_p.write_text("module lib.repo;\nexport import lib.h.{K};\n", encoding="utf-8")
            for end_p in (pa_end, pb_end):
                end_p.write_text("module end;\nimport lib.repo.{K};\nfn g() -> i32 { K() }\n", encoding="utf-8")

            m1_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m1_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pa_left.as_uri(), "languageId": "salus", "version": 1, "text": pa_left_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pa_caller.as_uri(), "languageId": "salus", "version": 1, "text": pa_caller_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pb_left.as_uri(), "languageId": "salus", "version": 1, "text": pb_left_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pb_caller.as_uri(), "languageId": "salus", "version": 1, "text": pb_caller_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pa_h.as_uri(), "languageId": "salus", "version": 1, "text": pa_h.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pa_repo.as_uri(), "languageId": "salus", "version": 1, "text": pa_repo.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pa_end.as_uri(), "languageId": "salus", "version": 1, "text": pa_end.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pb_h.as_uri(), "languageId": "salus", "version": 1, "text": pb_h.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pb_repo.as_uri(), "languageId": "salus", "version": 1, "text": pb_repo.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": pb_end.as_uri(), "languageId": "salus", "version": 1, "text": pb_end.read_text()}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": pa_left.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": pa_repo.as_uri()}, "position": {"line": 1, "character": utf16_col("export import lib.h.{K};", "K")}, "newName": "K2"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            ch_m1 = m1_res[2]["result"]["changes"]
            self.assertEqual(set(ch_m1.keys()), {pa_left.as_uri(), pa_caller.as_uri()}, ch_m1)
            self.assertEqual(len(ch_m1[pa_caller.as_uri()]), 2, ch_m1)
            ch_dotted = m1_res[3]["result"]["changes"]
            self.assertEqual(set(ch_dotted.keys()), {pa_h.as_uri(), pa_repo.as_uri(), pa_end.as_uri()}, ch_dotted)

            # Separate workspace check for reserved-name isolation across subprojects
            iso_dir = root / "lsp_m1_iso"
            ia, ib = iso_dir / "iso_a", iso_dir / "iso_b"
            ia.mkdir(parents=True)
            ib.mkdir(parents=True)
            ia_left = ia / "left.sal"
            ia_q = ia / "qcaller.sal"
            ib_left = ib / "left.sal"
            ib_s = ib / "scaller.sal"
            ia_left.write_text("module left;\nexport fn U() -> i32 { 1 }\n", encoding="utf-8")
            ia_q.write_text("module qcaller;\nimport left;\nfn main() { io::println(left::U()); }\n", encoding="utf-8")
            ib_left.write_text("module left;\nexport fn U() -> i32 { 2 }\n", encoding="utf-8")
            ib_s.write_text("module scaller;\nimport left.U;\nfn main() { io::println(U()); }\n", encoding="utf-8")
            iso_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": iso_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ia_left.as_uri(), "languageId": "salus", "version": 1, "text": ia_left.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ia_q.as_uri(), "languageId": "salus", "version": 1, "text": ia_q.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ib_left.as_uri(), "languageId": "salus", "version": 1, "text": ib_left.read_text()}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ib_s.as_uri(), "languageId": "salus", "version": 1, "text": ib_s.read_text()}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": ia_left.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertIn("result", iso_res[2], iso_res[2])
            self.assertEqual(set(iso_res[2]["result"]["changes"].keys()), {ia_left.as_uri(), ia_q.as_uri()}, iso_res[2])

            # 3. M2: unaliased re-export chains + explicit alias preservation + downstream i8 guard
            m2_dir = root / "lsp_m2_reex"
            m2_dir.mkdir()
            h_f = m2_dir / "h.sal"
            repo_f = m2_dir / "repo.sal"
            end_f = m2_dir / "end.sal"
            repo_al_f = m2_dir / "repo_alias.sal"
            end_al_f = m2_dir / "end_alias.sal"
            h_src = "module h;\nexport fn U() -> i32 { 1 }\n"
            repo_src = "module repo;\nexport import h.{U};\n"
            end_src = "module end;\nimport repo.{U};\nfn main() { io::println(U()); }\n"
            repo_al_src = "module repo_alias;\nexport import h.{U as U};\nexport import h.{U as W};\n"
            end_al_src = "module end_alias;\nimport repo_alias.{U};\nimport repo_alias.{W};\nfn main() { io::println(U() + W()); }\n"
            for fp, txt in ((h_f, h_src), (repo_f, repo_src), (end_f, end_src), (repo_al_f, repo_al_src), (end_al_f, end_al_src)):
                fp.write_text(txt, encoding="utf-8")

            m2_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m2_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_f.as_uri(), "languageId": "salus", "version": 1, "text": h_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": repo_f.as_uri(), "languageId": "salus", "version": 1, "text": repo_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": end_f.as_uri(), "languageId": "salus", "version": 1, "text": end_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": repo_al_f.as_uri(), "languageId": "salus", "version": 1, "text": repo_al_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": end_al_f.as_uri(), "languageId": "salus", "version": 1, "text": end_al_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_f.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_f.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/references", "params": {"textDocument": {"uri": end_f.as_uri()}, "position": {"line": 2, "character": utf16_col(end_src.splitlines()[2], "U()")}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": end_f.as_uri()}, "position": {"line": 2, "character": utf16_col(end_src.splitlines()[2], "U()")}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            for rid in (2, 5):
                ch2 = m2_res[rid]["result"]["changes"]
                self.assertEqual(set(ch2.keys()), {h_f.as_uri(), repo_f.as_uri(), end_f.as_uri(), repo_al_f.as_uri()}, f"rid={rid}: {ch2}")
                self.assertNotIn(end_al_f.as_uri(), ch2, ch2)
                self.assertEqual(sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in ch2[repo_al_f.as_uri()]), [(1, 17), (2, 17)], ch2)
                self.assertEqual(len(ch2[end_f.as_uri()]), 2, ch2)
            self.assertEqual(m2_res[3]["error"]["code"], -32602, m2_res[3])
            refs_end = m2_res[4]["result"]
            self.assertEqual({r["uri"] for r in refs_end}, {h_f.as_uri(), repo_f.as_uri(), end_f.as_uri(), repo_al_f.as_uri()}, refs_end)

            # 4. M3 (module header exclusion) & m1 (important/module_ver keyword boundaries)
            m3_dir = root / "lsp_m3_m1"
            m3_dir.mkdir()
            left_m3 = m3_dir / "left.sal"
            umod_m3 = m3_dir / "u_mod.sal"
            h_imp = m3_dir / "h.sal"
            app_imp = m3_dir / "app.sal"
            left_m3_src = "module left;\nexport fn U() -> i32 { 1 }\n"
            umod_m3_src = "module U;\nimport left.U;\nexport fn g() -> i32 { U() }\n"
            h_imp_src = "module h;\nexport fn important() -> i32 { 1 }\n"
            app_imp_src = "module app;\nimport h.{important};\nfn main() { io::println(important()); }\n"
            for fp, txt in ((left_m3, left_m3_src), (umod_m3, umod_m3_src), (h_imp, h_imp_src), (app_imp, app_imp_src)):
                fp.write_text(txt, encoding="utf-8")

            m3_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_dir.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": left_m3.as_uri(), "languageId": "salus", "version": 1, "text": left_m3_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": umod_m3.as_uri(), "languageId": "salus", "version": 1, "text": umod_m3_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_imp.as_uri(), "languageId": "salus", "version": 1, "text": h_imp_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_imp.as_uri(), "languageId": "salus", "version": 1, "text": app_imp_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": left_m3.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": umod_m3.as_uri()}, "position": {"line": 0, "character": 7}, "newName": "V"}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/references", "params": {"textDocument": {"uri": app_imp.as_uri()}, "position": {"line": 2, "character": utf16_col(app_imp_src.splitlines()[2], "important()")}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": app_imp.as_uri()}, "position": {"line": 2, "character": utf16_col(app_imp_src.splitlines()[2], "important()")}, "newName": "imp2"}},
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_imp.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "imp2"}},
                {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            umod_edits = sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in m3_res[2]["result"]["changes"][umod_m3.as_uri()])
            self.assertEqual(umod_edits, [(1, 12), (2, 23)], m3_res[2])
            self.assertIsNone(m3_res[3]["result"], m3_res[3])
            self.assertEqual(len(m3_res[4]["result"]), 3, m3_res[4])
            for rid in (5, 6):
                ch_imp = m3_res[rid]["result"]["changes"]
                self.assertEqual(len(ch_imp[h_imp.as_uri()]), 1, ch_imp)
                self.assertEqual(len(ch_imp[app_imp.as_uri()]), 2, ch_imp)

            # 5. m5 (opaque struct pointer emission) & m6 (builtin type name rejection on C functions)
            bg_h = root / "handles.h"
            bg_h.write_text(
                "struct Foo const *get_handle(void);\n"
                "void take_handle(struct Bar const *p, struct Baz *);\n",
                encoding="utf-8",
            )
            rb_sal = self.run_salus("bindgen", str(bg_h))
            self.assertEqual(rb_sal.returncode, 0, rb_sal.stderr)
            for tag in ("struct Foo;", "struct Bar;", "struct Baz;"):
                self.assertIn(tag, rb_sal.stdout)
            rb_json = self.run_salus("bindgen", "--json", str(bg_h))
            self.assertEqual(rb_json.returncode, 0, rb_json.stderr)
            self.assertEqual(json.loads(rb_json.stdout)["opaque_structs"], ["Bar", "Baz", "Foo"])
            gen_h = self.write_case(root, "gen_handles.sal", rb_sal.stdout)
            r_chk_h = self.run_salus("check", "--library", str(gen_h))
            self.assertEqual(r_chk_h.returncode, 0, r_chk_h.stderr)

            for bad_fn_name, bad_fn_src in (
                ("bi_i8.h", "short i8(void);\n"),
                ("bi_usize.h", "short usize(void);\n"),
                ("bi_str.h", "void String(void);\n"),
            ):
                p = self.write_case(root, bad_fn_name, bad_fn_src)
                rb = self.run_salus("bindgen", str(p))
                self.assertNotEqual(rb.returncode, 0, f"{bad_fn_name} succeeded:\n{rb.stdout}")
                self.assertIn("E_SYNTAX", rb.stderr, bad_fn_name)

    def test_stage7a_r9_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. C1 (effect/assert preservation), M2 (Result usage preservation), m1 (retypable loop in branch)
            for bad_name, bad_src, expected_sub in (
                (
                    "c1_phi_if.sal",
                    "module c1_phi_if;\n"
                    "fn main() {\n"
                    "    let _ = if true {\n"
                    "        let p: Phi<i32> = Phi::new(4);\n"
                    "        let _ = p.map(|v| {\n"
                    "            fn step(n: i32) -> i32 {\n"
                    "                io::println(n);\n"
                    "                n\n"
                    "            }\n"
                    "            step(v)\n"
                    "        });\n"
                    "        1\n"
                    "    } else { 5 % 2 };\n"
                    "}\n",
                    "Phi.map closure calls `step`, which can write output",
                ),
                (
                    "c1_phi_loop.sal",
                    "module c1_phi_loop;\n"
                    "fn main() {\n"
                    "    let _ = if true {\n"
                    "        loop {\n"
                    "            let p: Phi<i32> = Phi::new(4);\n"
                    "            let _ = p.map(|v| {\n"
                    "                fn step(n: i32) -> i32 {\n"
                    "                    io::println(n);\n"
                    "                    n\n"
                    "                }\n"
                    "                step(v)\n"
                    "            });\n"
                    "            break 1;\n"
                    "        }\n"
                    "    } else { 5 % 2 };\n"
                    "}\n",
                    "Phi.map closure calls `step`, which can write output",
                ),
                (
                    "c1_phi_match.sal",
                    "module c1_phi_match;\n"
                    "fn main() {\n"
                    "    let _ = match true {\n"
                    "        true => {\n"
                    "            let p: Phi<i32> = Phi::new(4);\n"
                    "            let _ = p.map(|v| {\n"
                    "                fn step(n: i32) -> i32 {\n"
                    "                    io::println(n);\n"
                    "                    n\n"
                    "                }\n"
                    "                step(v)\n"
                    "            });\n"
                    "            1\n"
                    "        },\n"
                    "        false => 5 % 2\n"
                    "    };\n"
                    "}\n",
                    "Phi.map closure calls `step`, which can write output",
                ),
                (
                    "c1_phi_binary.sal",
                    "module c1_phi_binary;\n"
                    "fn main() {\n"
                    "    let _ = ({\n"
                    "        let p: Phi<i32> = Phi::new(4);\n"
                    "        let _ = p.map(|v| {\n"
                    "            fn step(n: i32) -> i32 {\n"
                    "                io::println(n);\n"
                    "                n\n"
                    "            }\n"
                    "            step(v)\n"
                    "        });\n"
                    "        1\n"
                    "    }) + (5 % 2);\n"
                    "}\n",
                    "Phi.map closure calls `step`, which can write output",
                ),
                (
                    "c1_assert_if.sal",
                    "module c1_assert_if;\n"
                    "fn main() {\n"
                    "    let _ = if true {\n"
                    "        fn noisy() -> bool {\n"
                    "            io::println(1);\n"
                    "            true\n"
                    "        }\n"
                    "        assert(noisy());\n"
                    "        1\n"
                    "    } else { 5 % 2 };\n"
                    "}\n",
                    "contract predicate calls `noisy`, which can write output",
                ),
                (
                    "c1_assert_match.sal",
                    "module c1_assert_match;\n"
                    "fn main() {\n"
                    "    let _ = match true {\n"
                    "        true => {\n"
                    "            fn noisy() -> bool {\n"
                    "                io::println(1);\n"
                    "                true\n"
                    "            }\n"
                    "            assert(noisy());\n"
                    "            1\n"
                    "        },\n"
                    "        false => 5 % 2\n"
                    "    };\n"
                    "}\n",
                    "contract predicate calls `noisy`, which can write output",
                ),
                (
                    "c1_assert_binary.sal",
                    "module c1_assert_binary;\n"
                    "fn main() {\n"
                    "    let _ = ({\n"
                    "        fn noisy() -> bool {\n"
                    "            io::println(1);\n"
                    "            true\n"
                    "        }\n"
                    "        assert(noisy());\n"
                    "        1\n"
                    "    }) + (5 % 2);\n"
                    "}\n",
                    "contract predicate calls `noisy`, which can write output",
                ),
                (
                    "m2_result_overwrite.sal",
                    "module m2_result_overwrite;\n"
                    "fn main() {\n"
                    "    let _ = if true {\n"
                    "        {\n"
                    "            var r = u8::try_from(256);\n"
                    "            r = u8::try_from(2);\n"
                    "            let _ = r;\n"
                    "        }\n"
                    "        1\n"
                    "    } else { 5 % 2 };\n"
                    "}\n",
                    "unused Result",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, f"{bad_name} unexpectedly passed")
                self.assertIn(expected_sub, rb.stderr, bad_name)

            r9_ok_src = (
                "module r9_ok;\n"
                "fn main() {\n"
                "    let ok_res = if true {\n"
                "        let r = u8::try_from(1);\n"
                "        let _ = r;\n"
                "        1\n"
                "    } else { 5 % 2 };\n"
                "    let lp_rem = if true { loop { break 1; } } else { 5 % 2 };\n"
                "    let lp_shl = if true { loop { break 1; } } else { 1 << 1 };\n"
                "    let lp_not = if true { loop { break 1; } } else { ~1 };\n"
                "    let lp_m = match true { true => loop { break 1; }, false => 5 % 2 };\n"
                "    io::println(ok_res);\n"
                "    io::println(lp_rem);\n"
                "    io::println(lp_shl);\n"
                "    io::println(lp_not);\n"
                "    io::println(lp_m);\n"
                "}\n"
            )
            r9_file = self.write_case(root, "r9_ok.sal", r9_ok_src)
            self.assert_three_engines(r9_file, "1\n1\n1\n1\n1\n")

            def utf16_col(line_text: str, marker: str, occurrence: int = 0) -> int:
                idx = -1
                start = 0
                for _ in range(occurrence + 1):
                    idx = line_text.index(marker, start)
                    start = idx + 1
                return len(line_text[:idx].encode("utf-16-le")) // 2

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # 2. M1 closed dotted-module isolation (CL-41 & recording layouts)
            cl_ws = root / "lsp_r9_cl41"
            (cl_ws / "accept-public" / "ward").mkdir(parents=True)
            (cl_ws / "ward").mkdir(parents=True)
            ap_bed = cl_ws / "accept-public" / "ward" / "bed.sal"
            ap_api = cl_ws / "accept-public" / "ward" / "api.sal"  # stays closed
            root_bed = cl_ws / "ward" / "bed.sal"
            ap_bed_src = "module ward.bed;\nexport struct Slot { export n: i32; }\n"
            ap_api.write_text("module ward.api;\nexport import ward.bed.{Slot};\n", encoding="utf-8")
            ap_bed.write_text(ap_bed_src, encoding="utf-8")
            root_bed_src = "module ward.bed;\nexport struct Slot { export n: i32; }\n"
            root_bed.write_text(root_bed_src, encoding="utf-8")

            cl_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": cl_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ap_bed.as_uri(), "languageId": "salus", "version": 1, "text": ap_bed_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": root_bed.as_uri(), "languageId": "salus", "version": 1, "text": root_bed_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": ap_bed.as_uri()}, "position": {"line": 1, "character": 14}, "newName": "BedSlot"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": root_bed.as_uri()}, "position": {"line": 1, "character": 14}, "newName": "RootSlot"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertEqual(set(cl_res[2]["result"]["changes"].keys()), {ap_bed.as_uri(), ap_api.as_uri()}, cl_res[2])
            self.assertEqual(set(cl_res[3]["result"]["changes"].keys()), {root_bed.as_uri()}, cl_res[3])

            rec_ws = root / "lsp_r9_recording"
            (rec_ws / "linked" / "ward").mkdir(parents=True)
            (rec_ws / "linked" / "ward" / "base.sal").write_text("module ward.base;\nexport fn scale(x: i32) -> i32 { x }\n", encoding="utf-8")
            (rec_ws / "linked" / "ward" / "left.sal").write_text("module ward.left;\nimport ward.base;\nexport fn dose(n: i32) -> i32 { base::scale(n) }\n", encoding="utf-8")
            (rec_ws / "linked" / "ward" / "right.sal").write_text("module ward.right;\nimport ward.base;\nexport fn dose(n: i32) -> i32 { base::scale(n) }\n", encoding="utf-8")
            root_ward = rec_ws / "ward.sal"
            root_ward_src = "module ward;\nexport fn base() -> i32 { 1 }\n"
            root_ward.write_text(root_ward_src, encoding="utf-8")

            rec_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": rec_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": root_ward.as_uri(), "languageId": "salus", "version": 1, "text": root_ward_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/references", "params": {"textDocument": {"uri": root_ward.as_uri()}, "position": {"line": 1, "character": 10}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": root_ward.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertEqual([r["uri"] for r in rec_res[2]["result"]], [root_ward.as_uri()], rec_res[2])
            self.assertEqual(set(rec_res[3]["result"]["changes"].keys()), {root_ward.as_uri()}, rec_res[3])

            # 3. M3 (`other:: U()` spacing + `repo::U::A` enum variant) & m2 (equivalent open URIs)
            m3_ws = root / "lsp_r9_m3_m2"
            m3_ws.mkdir()
            h_f = m3_ws / "h.sal"
            repo_f = m3_ws / "repo.sal"
            other_f = m3_ws / "other.sal"
            end_f = m3_ws / "end.sal"
            eh_f = m3_ws / "eh.sal"
            erepo_f = m3_ws / "erepo.sal"
            h_src = "module h;\nexport fn U() -> i32 { 1 }\n"
            repo_src = "module repo;\nexport import h.{U};\n"
            other_src = "module other;\nexport fn U() -> i32 { 2 }\n"
            eh_src = "module eh;\nexport enum U { A, B }\n"
            erepo_src = "module erepo;\nexport import eh.{U};\n"
            end_src = (
                "module end;\n"
                "import repo.{U};\n"
                "import other;\n"
                "import erepo;\n"
                "fn main() {\n"
                "    let e: erepo::U = erepo::U::A;\n"
                "    io::println(other:: U() + U());\n"
                "}\n"
            )
            for fp, txt in ((h_f, h_src), (repo_f, repo_src), (other_f, other_src), (end_f, end_src), (eh_f, eh_src), (erepo_f, erepo_src)):
                fp.write_text(txt, encoding="utf-8")

            end_dot_uri = m3_ws.as_uri() + "/./end.sal"
            end_pct_uri = m3_ws.as_uri() + "/%65nd.sal"
            end_lines = end_src.splitlines()
            m3_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_f.as_uri(), "languageId": "salus", "version": 1, "text": h_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": other_f.as_uri(), "languageId": "salus", "version": 1, "text": other_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": end_dot_uri, "languageId": "salus", "version": 1, "text": end_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": end_pct_uri, "languageId": "salus", "version": 2, "text": end_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": eh_f.as_uri(), "languageId": "salus", "version": 1, "text": eh_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": erepo_f.as_uri(), "languageId": "salus", "version": 1, "text": erepo_src}}},
                # Rename h::U from exporter -> single canonical end.sal URI, leaves `other:: U()` alone
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": h_f.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "V"}},
                # References on h::U -> 4 locs total (h.sal, closed repo.sal, 2 in 1 canonical end.sal)
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/references", "params": {"textDocument": {"uri": h_f.as_uri()}, "position": {"line": 1, "character": 10}, "context": {"includeDeclaration": True}}},
                # Cursor on `other:: U()` resolves to `other.sal` (not `h.sal`)
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": end_pct_uri}, "position": {"line": 6, "character": utf16_col(end_lines[6], "U() +")}, "newName": "W"}},
                # Cursor on `U` in `erepo::U::A` renames enum across eh, erepo, and both U positions on line 5
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": end_pct_uri}, "position": {"line": 5, "character": utf16_col(end_lines[5], "U::A")}, "newName": "E2"}},
                # Cursor on variant `A` in `erepo::U::A` returns null
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": end_pct_uri}, "position": {"line": 5, "character": utf16_col(end_lines[5], "A;")}, "newName": "X"}},
                {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            ch_h = m3_res[2]["result"]["changes"]
            self.assertEqual(len(ch_h), 3, ch_h)
            self.assertIn(h_f.as_uri(), ch_h)
            self.assertIn(repo_f.as_uri(), ch_h)
            end_keys = [k for k in ch_h if k not in (h_f.as_uri(), repo_f.as_uri())]
            self.assertEqual(len(end_keys), 1, ch_h)
            self.assertEqual(sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in ch_h[end_keys[0]]),
                             [(1, utf16_col(end_lines[1], "U};")), (6, utf16_col(end_lines[6], "U());"))], ch_h)
            self.assertEqual(len(m3_res[3]["result"]), 4, m3_res[3])
            ch_other = m3_res[4]["result"]["changes"]
            self.assertEqual(set(ch_other.keys()), {other_f.as_uri(), end_pct_uri}, ch_other)
            self.assertEqual([(e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in ch_other[end_pct_uri]],
                             [(6, utf16_col(end_lines[6], "U() +"))], ch_other)
            ch_enum = m3_res[5]["result"]["changes"]
            self.assertEqual(set(ch_enum.keys()), {eh_f.as_uri(), erepo_f.as_uri(), end_pct_uri}, ch_enum)
            self.assertEqual(sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in ch_enum[end_pct_uri]),
                             [(5, utf16_col(end_lines[5], "U =")), (5, utf16_col(end_lines[5], "U::A"))], ch_enum)
            self.assertIsNone(m3_res[6]["result"], m3_res[6])

            # 4. m3 repeated compatible C prototypes deduplicated; conflicting redeclaration rejected
            dup_h = root / "dup.h"
            dup_h.write_text(
                "struct Handle;\n"
                "struct Handle *open_handle(void);\n"
                "struct Handle *open_handle(void);\n"
                "int sum(int, int);\n"
                "int sum(int a, int b);\n",
                encoding="utf-8",
            )
            r_dup = self.run_salus("bindgen", str(dup_h))
            self.assertEqual(r_dup.returncode, 0, r_dup.stderr)
            self.assertEqual(r_dup.stdout.count("fn open_handle("), 1, r_dup.stdout)
            self.assertEqual(r_dup.stdout.count("fn sum("), 1, r_dup.stdout)
            r_dup_json = self.run_salus("bindgen", "--json", str(dup_h))
            self.assertEqual(r_dup_json.returncode, 0, r_dup_json.stderr)
            self.assertEqual([f["name"] for f in json.loads(r_dup_json.stdout)["functions"]], ["open_handle", "sum"])
            gen_dup = self.write_case(root, "gen_dup.sal", r_dup.stdout)
            r_chk_dup = self.run_salus("check", "--library", str(gen_dup))
            self.assertEqual(r_chk_dup.returncode, 0, r_chk_dup.stderr)

            bad_dup = root / "bad_dup.h"
            bad_dup.write_text("int f(int x);\nint f(double x);\n", encoding="utf-8")
            r_bad_dup = self.run_salus("bindgen", str(bad_dup))
            self.assertNotEqual(r_bad_dup.returncode, 0)
            self.assertIn("E_SYNTAX", r_bad_dup.stderr)

    def test_stage7a_r10_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. C1 (lexical match scope on recheck), M1 (diverging sibling + loop), m1 (compound break deferral)
            r10_src = (
                "module r10_infer;\n"
                "enum E { A, B }\n"
                "fn check_never_num() -> f64 {\n"
                "    if false { return 0.0; } else { loop { break 1; } }\n"
                "}\n"
                "fn check_never_bool() -> bool {\n"
                "    if false { return false; } else { loop { break true; } }\n"
                "}\n"
                "fn check_never_i8(s: i8) -> i8 {\n"
                "    if false { return 0; } else { loop { break s; } }\n"
                "}\n"
                "fn check_never_res() {\n"
                "    if false { return; }\n"
                "    let r = if false { return; } else { loop { break u8::try_from(1); } };\n"
                "    let _ = r;\n"
                "}\n"
                "fn main() {\n"
                "    var xs: Vec<E> = Vec::<E>::new();\n"
                "    xs.push(E::A);\n"
                "    for v in &xs {\n"
                "        let val = match true {\n"
                "            true => { let v = true; match v { _ => 1 } },\n"
                "            false => 5 % 2\n"
                "        };\n"
                "        io::println(val);\n"
                "    }\n"
                "    io::println(check_never_num() == 1.0);\n"
                "    io::println(check_never_bool());\n"
                "    io::println(check_never_i8(7));\n"
                "    check_never_res();\n"
                "    let v: i8 = 3;\n"
                "    let m1_a: i16 = (loop { if false { break if true { 1 } else { 2 }; } break v; }) as i16;\n"
                "    let m1_b: i16 = (loop { if false { break loop { break 1; }; } break v; }) as i16;\n"
                "    let m1_c: i16 = (loop { if false { break { let y = 1; 2 }; } break v; }) as i16;\n"
                "    io::println(m1_a);\n"
                "    io::println(m1_b);\n"
                "    io::println(m1_c);\n"
                "}\n"
            )
            r10_file = self.write_case(root, "r10_infer.sal", r10_src)
            self.assert_three_engines(r10_file, "1\ntrue\ntrue\n7\n3\n3\n3\n")

            bad_cmp_break = self.write_case(
                root,
                "bad_cmp_break.sal",
                "module bad_cmp_break;\n"
                "fn main() {\n"
                "    let v: i8 = 3;\n"
                "    let x: i16 = (loop {\n"
                "        if false { break if true { 1000 } else { 2 }; }\n"
                "        break v;\n"
                "    }) as i16;\n"
                "}\n",
            )
            r_bad_cmp = self.run_salus("check", str(bad_cmp_break))
            self.assertNotEqual(r_bad_cmp.returncode, 0)
            self.assertIn("E_TYPE", r_bad_cmp.stderr)

            def utf16_col(line_text: str, marker: str, occurrence: int = 0) -> int:
                idx = -1
                start = 0
                for _ in range(occurrence + 1):
                    idx = line_text.index(marker, start)
                    start = idx + 1
                return len(line_text[:idx].encode("utf-16-le")) // 2

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # 2. M2 (subproject-first import over workspace fallback)
            m2_ws = root / "lsp_r10_m2"
            (m2_ws / "accept-public" / "ward").mkdir(parents=True)
            (m2_ws / "ward" / "bed").mkdir(parents=True)
            ap_bed = m2_ws / "accept-public" / "ward" / "bed.sal"
            ap_main = m2_ws / "accept-public" / "main.sal"
            ws_trap = m2_ws / "ward" / "bed" / "make.sal"
            ap_bed_src = "module ward.bed;\nexport fn make() -> i32 { 1 }\n"
            ap_main_src = "module main;\nimport ward.bed.make;\nfn main() { io::println(make()); }\n"
            ws_trap_src = "module ward.bed.make;\nexport fn trap() -> i32 { 2 }\n"
            ap_bed.write_text(ap_bed_src, encoding="utf-8")
            ap_main.write_text(ap_main_src, encoding="utf-8")
            ws_trap.write_text(ws_trap_src, encoding="utf-8")

            m2_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m2_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ap_bed.as_uri(), "languageId": "salus", "version": 1, "text": ap_bed_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ap_main.as_uri(), "languageId": "salus", "version": 1, "text": ap_main_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": ws_trap.as_uri(), "languageId": "salus", "version": 1, "text": ws_trap_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": ap_bed.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "make2"}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": ap_bed.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "i8"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            ch_m2 = m2_res[2]["result"]["changes"]
            self.assertEqual(set(ch_m2.keys()), {ap_bed.as_uri(), ap_main.as_uri()}, ch_m2)
            self.assertEqual(len(ch_m2[ap_main.as_uri()]), 2, ch_m2)
            self.assertEqual(m2_res[3]["error"]["code"], -32602, m2_res[3])

            # 3. M3 (exclusive range `..`), M4 (multiline named arg label), m2 (\f/\v), m3 (didChange equivalent URIs)
            m3_ws = root / "lsp_r10_syntax"
            m3_ws.mkdir()
            h_f = m3_ws / "h.sal"
            repo_f = m3_ws / "repo.sal"
            other_f = m3_ws / "other.sal"
            use_f = m3_ws / "use.sal"
            h_src = "module h;\nexport const N: i32 = 3;\nexport fn f() -> i32 { 1 }\n"
            repo_src = "module repo;\nexport import h.{N, f};\n"
            other_src = "module other;\nexport fn f() -> i32 { 2 }\n"
            use_src = (
                "module use_m;\n"
                "import h;\n"
                "import repo.{N, f};\n"
                "import other;\n"
                "fn g(f: i32) -> i32 { f }\n"
                "fn main() {\n"
                "    for n in 0..h::N { io::println(n); }\n"
                "    for n in 0..N { io::println(n); }\n"
                "    for n in 0.. h::f() { io::println(n); }\n"
                "    io::println(g(f\n"
                "        : f()));\n"
                "    io::println(g(f: 1));\n"
                "    io::println(other::\x0cf() + other::\x0bf());\n"
                "}\n"
            )
            for fp, txt in ((h_f, h_src), (repo_f, repo_src), (other_f, other_src), (use_f, use_src)):
                fp.write_text(txt, encoding="utf-8")

            h_dot_uri = m3_ws.as_uri() + "/./h.sal"
            h_pct_uri = m3_ws.as_uri() + "/%68.sal"
            use_lines = use_src.splitlines()
            m3_res = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_dot_uri, "languageId": "salus", "version": 1, "text": h_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": h_pct_uri, "languageId": "salus", "version": 1, "text": h_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": repo_f.as_uri(), "languageId": "salus", "version": 1, "text": repo_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": other_f.as_uri(), "languageId": "salus", "version": 1, "text": other_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": use_f.as_uri(), "languageId": "salus", "version": 1, "text": use_src}}},
                # m3: edit ./h.sal via didChange to push lines down by 2
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": h_dot_uri, "version": 2}, "contentChanges": [{"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}}, "text": "\n\n"}]}},
                # M3 + m3: references & rename of N from importer after didChange on ./h.sal
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/references", "params": {"textDocument": {"uri": use_f.as_uri()}, "position": {"line": 6, "character": utf16_col(use_lines[6], "N {")}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": use_f.as_uri()}, "position": {"line": 6, "character": utf16_col(use_lines[6], "N {")}, "newName": "M"}},
                # M3 + M4 + m2 + m3: rename of `f` initiated from importer `f()` at line 10
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename", "params": {"textDocument": {"uri": use_f.as_uri()}, "position": {"line": 10, "character": utf16_col(use_lines[10], "f())")}, "newName": "val"}},
                # M4: cursor on argument labels `g(f` (line 9) and `g(f: 1)` (line 11) must return null
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": use_f.as_uri()}, "position": {"line": 9, "character": utf16_col(use_lines[9], "f", 0)}, "newName": "val"}},
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": use_f.as_uri()}, "position": {"line": 11, "character": utf16_col(use_lines[11], "f: 1")}, "newName": "val"}},
                {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            refs_n = m3_res[2]["result"]
            self.assertEqual(
                sorted((r["uri"], r["range"]["start"]["line"], r["range"]["start"]["character"]) for r in refs_n),
                sorted([
                    (h_dot_uri, 3, 13),
                    (repo_f.as_uri(), 1, 17),
                    (use_f.as_uri(), 2, utf16_col(use_lines[2], "N,")),
                    (use_f.as_uri(), 6, utf16_col(use_lines[6], "N {")),
                    (use_f.as_uri(), 7, utf16_col(use_lines[7], "N {")),
                ]),
                refs_n,
            )
            ch_n = m3_res[3]["result"]["changes"]
            self.assertEqual(set(ch_n.keys()), {h_dot_uri, repo_f.as_uri(), use_f.as_uri()}, ch_n)
            self.assertEqual(ch_n[h_dot_uri][0]["range"]["start"]["line"], 3, ch_n)
            ch_f = m3_res[4]["result"]["changes"]
            self.assertEqual(set(ch_f.keys()), {h_dot_uri, repo_f.as_uri(), use_f.as_uri()}, ch_f)
            self.assertEqual(ch_f[h_dot_uri][0]["range"]["start"]["line"], 4, ch_f)
            self.assertEqual(
                sorted((e["range"]["start"]["line"], e["range"]["start"]["character"]) for e in ch_f[use_f.as_uri()]),
                [
                    (2, utf16_col(use_lines[2], "f};")),
                    (8, utf16_col(use_lines[8], "f()")),
                    (10, utf16_col(use_lines[10], "f())")),
                ],
                ch_f,
            )
            self.assertIsNone(m3_res[5]["result"], m3_res[5])
            self.assertIsNone(m3_res[6]["result"], m3_res[6])

            # 4. m4: C prototype compatibility in bindgen
            compat_h = root / "compat_c.h"
            compat_h.write_text(
                "size_t get_len(void);\n"
                "unsigned long get_len(void);\n"
                "int take_const(const int x);\n"
                "int take_const(int y);\n"
                "int take_ptr(int * const p);\n"
                "int take_ptr(int *q);\n",
                encoding="utf-8",
            )
            rc_compat = self.run_salus("bindgen", str(compat_h))
            self.assertEqual(rc_compat.returncode, 0, rc_compat.stderr)
            self.assertEqual(rc_compat.stdout.count("fn get_len("), 1, rc_compat.stdout)
            self.assertEqual(rc_compat.stdout.count("fn take_const("), 1, rc_compat.stdout)
            self.assertEqual(rc_compat.stdout.count("fn take_ptr("), 1, rc_compat.stdout)
            gen_compat = self.write_case(root, "gen_compat.sal", rc_compat.stdout)
            self.assertEqual(self.run_salus("check", "--library", str(gen_compat)).returncode, 0)

            for idx, conflict_src in enumerate((
                "int f(void *);\nint f(unsigned char *);\n",
                "long f(void);\nlong long f(void);\n",
                "int f(volatile int *);\nint f(int *);\n",
                "int f(char *);\nint f(unsigned char *);\n",
            )):
                cp = self.write_case(root, f"conflict_{idx}.h", conflict_src)
                rc_bad = self.run_salus("bindgen", str(cp))
                self.assertNotEqual(rc_bad.returncode, 0, conflict_src)
                self.assertIn("E_SYNTAX", rc_bad.stderr, conflict_src)

    def test_stage7a_r11_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. Compound break wide-literal deferral (positive across check, ast, mir, native, llvm)
            r11_src = (
                "module r11_break_defer;\n"
                "enum E { A, B }\n"
                "enum MyErr { Bad }\n"
                "fn fallible() -> Result<i32, MyErr> { Ok(1) }\n"
                "fn main() {\n"
                "    let a = loop { break if true { 4294967296 % 3 } else { 1 }; } as usize;\n"
                "    let b = loop { break { let k = 1; 4294967296 % 3 }; } as usize;\n"
                "    let c = loop { break match true { true => 4294967296 % 3, false => 1 }; } as usize;\n"
                "    let d = loop { break loop { break if true { 4294967296 % 3 } else { 1 }; }; } as usize;\n"
                "    let e = loop { break ({ let k = 1; 4294967296 } % 3); } as usize;\n"
                "    let u: usize = 0;\n"
                "    let f = loop { if true { break if true { 4294967296 % 3 } else { 1 }; } break u; };\n"
                "    let g = loop { if false { break { return; 4294967296 % 3 }; } break 4294967296 % 3; } as usize;\n"
                "    var xs: Vec<E> = Vec::<E>::new();\n"
                "    xs.push(E::A);\n"
                "    var h: usize = 0;\n"
                "    for v in &xs {\n"
                "        h = loop {\n"
                "            break match true {\n"
                "                true => { let v = true; match v { _ => 4294967296 % 3 } },\n"
                "                false => 1\n"
                "            };\n"
                "        } as usize;\n"
                "    }\n"
                "    let s64 = loop { break if true { -4294967296 % 3 } else { 1 }; } as i64;\n"
                "    let u64v = loop { break if true { 1 << 40 } else { 1 }; } as u64;\n"
                "    let r_ok = (loop { break { let r = fallible(); let _ = r; 4294967296 % 3 }; }) as usize;\n"
                "    io::println(f\"{a}:{b}:{c}:{d}:{e}:{f}:{g}:{h}:{s64}:{u64v}:{r_ok}\");\n"
                "}\n"
            )
            r11_file = self.write_case(root, "r11_break_defer.sal", r11_src)
            self.assert_three_engines(r11_file, "1:1:1:1:1:1:1:1:-1:1099511627776:1\n")
            ll_res = self.run_salus("emit-llvm", str(r11_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

            # Negative compound break cases (out-of-range, unused Result, Phi.map effect)
            for bad_name, bad_src, expected_sub in (
                (
                    "bad_unannot.sal",
                    "module m;\nfn main() { let x = loop { break if true { 4294967296 % 3 } else { 1 }; }; io::println(x); }\n",
                    "[E_TYPE] i32 literal is out of range",
                ),
                (
                    "bad_i8.sal",
                    "module m;\nfn main() { let x = loop { break if true { 4294967296 % 3 } else { 1 }; } as i8; io::println(x); }\n",
                    "[E_TYPE] i8 literal is out of range",
                ),
                (
                    "bad_f64.sal",
                    "module m;\nfn main() { let x = loop { break if true { 4294967296 % 3 } else { 1 }; } as f64; io::println(x); }\n",
                    "[E_TYPE] i32 literal is out of range",
                ),
                (
                    "bad_result.sal",
                    "module m;\nenum MyErr { Bad }\nfn fallible() -> Result<i32, MyErr> { Ok(1) }\n"
                    "fn main() { let x = (loop { break { let r = fallible(); 4294967296 % 3 }; }) as usize; io::println(x); }\n",
                    "unused Result",
                ),
                (
                    "bad_phi.sal",
                    "module m;\n"
                    "fn noisy() -> i32 { io::println(1); 1 }\n"
                    "fn main() {\n"
                    "    let p: Phi<usize> = Phi::new(4);\n"
                    "    let _ = p.map(|v| ((loop { break { let _ = noisy(); 4294967296 % 3 }; }) as usize) + v);\n"
                    "}\n",
                    "Phi.map closure calls `noisy`, which can write output",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, bad_name)
                self.assertIn(expected_sub, rb.stderr, bad_name)

            # 2. LSP rename & references from older equivalent URI (importer & declaration file)
            def apply_edits(doc_text: str, edits: list[dict]) -> str:
                lines = doc_text.splitlines(keepends=True)
                offsets = [0]
                for ln in lines:
                    offsets.append(offsets[-1] + len(ln))
                spans = []
                for e in edits:
                    s = e["range"]["start"]
                    en = e["range"]["end"]
                    s_off = offsets[s["line"]] + s["character"]
                    e_off = offsets[en["line"]] + en["character"]
                    spans.append((s_off, e_off, e["newText"]))
                out = doc_text
                for s_off, e_off, rep in sorted(spans, reverse=True):
                    out = out[:s_off] + rep + out[e_off:]
                return out

            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            # Case A: duplicated importer URI
            imp_ws = root / "lsp_r11_old_imp"
            imp_ws.mkdir()
            helper_a = imp_ws / "helper.sal"
            main_a = imp_ws / "main.sal"
            helper_a_src = "module helper;\nexport fn f() -> i32 { 1 }\n"
            main_old_src = (
                "module main;\n"
                "import helper;\n"
                "fn run_it() -> i32 { helper::f() }\n"
                "fn keep() -> i32 { 99 }\n"
            )
            main_new_src = (
                "module main;\n"
                "import helper;\n"
                "// shift line numbers down\n"
                "// shift line numbers down\n"
                "fn run_it() -> i32 { helper::f() }\n"
            )
            helper_a.write_text(helper_a_src, encoding="utf-8")
            main_a.write_text(main_new_src, encoding="utf-8")
            main_old_uri = imp_ws.as_uri() + "/./main.sal"
            main_new_uri = main_a.as_uri()

            res_a = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": imp_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_a.as_uri(), "languageId": "salus", "version": 1, "text": helper_a_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": main_old_uri, "languageId": "salus", "version": 1, "text": main_old_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": main_new_uri, "languageId": "salus", "version": 2, "text": main_new_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/references", "params": {"textDocument": {"uri": main_old_uri}, "position": {"line": 2, "character": 29}, "context": {"includeDeclaration": True}}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": main_old_uri}, "position": {"line": 2, "character": 29}, "newName": "g"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            refs_a = res_a[2]["result"]
            self.assertEqual(
                sorted((r["uri"], r["range"]["start"]["line"]) for r in refs_a),
                sorted([(helper_a.as_uri(), 1), (main_old_uri, 2)]),
                refs_a,
            )
            ch_a = res_a[3]["result"]["changes"]
            self.assertEqual(set(ch_a.keys()), {helper_a.as_uri(), main_old_uri}, ch_a)
            self.assertEqual(
                apply_edits(main_old_src, ch_a[main_old_uri]),
                main_old_src.replace("helper::f()", "helper::g()"),
                ch_a,
            )

            # Case B: duplicated declaration URI
            decl_ws = root / "lsp_r11_old_decl"
            decl_ws.mkdir()
            helper_b = decl_ws / "helper.sal"
            main_b = decl_ws / "main.sal"
            helper_old_src = (
                "module helper;\n"
                "export fn f() -> i32 { 1 }\n"
                "\n"
                "fn stay() -> i32 { 7 }\n"
            )
            helper_new_src = (
                "module helper;\n"
                "// shifted declaration line\n"
                "export fn f() -> i32 { 1 }\n"
                "fn call_it() -> i32 { f() }\n"
            )
            main_b_src = "module main;\nimport helper;\nfn use_it() -> i32 { helper::f() }\n"
            helper_b.write_text(helper_new_src, encoding="utf-8")
            main_b.write_text(main_b_src, encoding="utf-8")
            helper_old_uri = decl_ws.as_uri() + "/./helper.sal"
            helper_new_uri = helper_b.as_uri()

            res_b = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": decl_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_old_uri, "languageId": "salus", "version": 1, "text": helper_old_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_new_uri, "languageId": "salus", "version": 2, "text": helper_new_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": main_b.as_uri(), "languageId": "salus", "version": 1, "text": main_b_src}}},
                # Rename initiated from older declaration buffer
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": helper_old_uri}, "position": {"line": 1, "character": 10}, "newName": "g"}},
                # Rename initiated from importer buffer must still select highest-rev helper_new_uri
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": main_b.as_uri()}, "position": {"line": 2, "character": 29}, "newName": "h"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            ch_b_old = res_b[2]["result"]["changes"]
            self.assertEqual(set(ch_b_old.keys()), {helper_old_uri, main_b.as_uri()}, ch_b_old)
            self.assertEqual(
                apply_edits(helper_old_src, ch_b_old[helper_old_uri]),
                helper_old_src.replace("export fn f()", "export fn g()"),
                ch_b_old,
            )
            self.assertIn("fn stay() -> i32 { 7 }", apply_edits(helper_old_src, ch_b_old[helper_old_uri]))
            ch_b_main = res_b[3]["result"]["changes"]
            self.assertEqual(set(ch_b_main.keys()), {helper_new_uri, main_b.as_uri()}, ch_b_main)
            self.assertEqual(
                apply_edits(helper_new_src, ch_b_main[helper_new_uri]),
                helper_new_src.replace("export fn f()", "export fn h()").replace("f()", "h()"),
                ch_b_main,
            )

            # 3. Bindgen Clang-matching return qualifiers, restrict placement, struct qualifiers, duplicate param names
            for idx, bad_hdr in enumerate((
                "const int f(void);\nint f(void);\n",
                "volatile int f(void);\nint f(void);\n",
                "int * const f(void);\nint * f(void);\n",
                "int * volatile f(void);\nint * f(void);\n",
                "int * restrict f(void);\nint * f(void);\n",
                "const void f(void);\nvoid f(void);\n",
                "int f(restrict int x);\n",
                "int f(restrict int *p);\n",
                "restrict int f(void);\n",
                "restrict int *f(void);\n",
                "int f(struct const Foo *p);\n",
                "int f(int a, int a);\n",
                "int f(int type, int type);\n",
            )):
                hp = self.write_case(root, f"bg_bad_{idx}.h", bad_hdr)
                rb = self.run_salus("bindgen", str(hp))
                self.assertNotEqual(rb.returncode, 0, bad_hdr)
                self.assertIn("E_SYNTAX", rb.stderr, bad_hdr)

            for idx, (ok_hdr, expected_decl) in enumerate((
                ("const int f(void);\nconst int f(void);\n", "fn f() -> i32;"),
                ("int * const f(void);\nint * const f(void);\n", "fn f() -> *mut i32;"),
                ("struct S;\nint f(struct S * restrict p);\nint f(struct S * p);\n", "fn f(p: *mut S) -> i32;"),
                ("int f(void * restrict p);\nint f(void * p);\n", "fn f(p: *mut u8) -> i32;"),
                ("int f(int * const p);\nint f(int * p);\n", "fn f(p: *mut i32) -> i32;"),
                ("int f(const int x);\nint f(int x);\n", "fn f(x: i32) -> i32;"),
            )):
                hp = self.write_case(root, f"bg_ok_{idx}.h", ok_hdr)
                ro = self.run_salus("bindgen", str(hp))
                self.assertEqual(ro.returncode, 0, f"{ok_hdr}\n{ro.stderr}")
                self.assertEqual(ro.stdout.count("fn f("), 1, ro.stdout)
                self.assertIn(expected_decl, ro.stdout, ok_hdr)
                gs = self.write_case(root, f"bg_ok_{idx}.sal", ro.stdout)
                rc = self.run_salus("check", "--library", str(gs))
                self.assertEqual(rc.returncode, 0, f"{ok_hdr}\n{rc.stderr}")

    def test_stage7a_r12_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. M1 (diverging arm + integer/float literal binary & match inference),
            #    m1 (compound break peer inference under outer `as f64`),
            #    m2 (compound break deferral with genuinely diverging return/assert arms)
            r12_src = (
                "module r12_regressions;\n"
                "enum E { A, B }\n"
                "fn sample_i8(b: bool, v: i8) -> i8 {\n"
                "    let x = (if b { 1 } else { return v; }) + v;\n"
                "    x\n"
                "}\n"
                "fn sample_i8_rev(b: bool, v: i8) -> i8 {\n"
                "    let x = (if b { return v; } else { 1 }) + v;\n"
                "    x\n"
                "}\n"
                "fn sample_match(b: bool, v: i8) -> i8 {\n"
                "    let x = (match b { true => 1, false => return v }) + v;\n"
                "    x\n"
                "}\n"
                "fn sample_assert(b: bool, v: i8) -> i8 {\n"
                "    let x = (if b { 1 } else { assert(false) }) + v;\n"
                "    x\n"
                "}\n"
                "fn sample_f32(b: bool, v: f32) -> f32 {\n"
                "    let x = (if b { 1.5 } else { return v; }) + v;\n"
                "    x\n"
                "}\n"
                "fn sample_match_assert(b: bool, v: i8) -> i8 {\n"
                "    match b { true => if b { 1 } else { assert(false) }, false => v }\n"
                "}\n"
                "fn m1_fwd(a: bool, b: bool) -> f64 {\n"
                "    loop { if a { break if b { 5 % 2 } else { 4 }; } break 1; } as f64\n"
                "}\n"
                "fn m1_rev(a: bool, b: bool) -> f64 {\n"
                "    loop { if a { break 1; } break if b { 5 % 2 } else { 4 }; } as f64\n"
                "}\n"
                "fn m2_if(a: bool, b: bool, u: usize) -> usize {\n"
                "    loop { if a { break if b { 4294967296 % 3 } else { return u; }; } break u; }\n"
                "}\n"
                "fn m2_match(a: bool, b: bool, u: usize) -> usize {\n"
                "    loop { if a { break match b { true => 4294967296 % 3, false => return u }; } break u; }\n"
                "}\n"
                "fn main() {\n"
                "    var xs: Vec<E> = Vec::<E>::new();\n"
                "    xs.push(E::A);\n"
                "    var shadowed_i8: i8 = 0;\n"
                "    for v in &xs {\n"
                "        shadowed_i8 = (if true { let v = true; match v { _ => 1 } } else { return; }) + (2 as i8);\n"
                "    }\n"
                "    io::println(sample_i8(true, 3));\n"
                "    io::println(sample_i8_rev(false, 4));\n"
                "    io::println(sample_match(true, 5));\n"
                "    io::println(sample_assert(true, 6));\n"
                "    io::println(sample_f32(true, 2.0));\n"
                "    io::println(sample_match_assert(true, 7));\n"
                "    io::println(m1_fwd(true, true));\n"
                "    io::println(m1_rev(false, false));\n"
                "    io::println(m2_if(true, true, 9));\n"
                "    io::println(m2_match(true, true, 11));\n"
                "    io::println(shadowed_i8);\n"
                "}\n"
            )
            r12_file = self.write_case(root, "r12_regressions.sal", r12_src)
            self.assert_three_engines(r12_file, "4\n5\n6\n7\n3.5\n1\n1\n4\n1\n1\n3\n")
            ll_res = self.run_salus("emit-llvm", str(r12_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

            # Negative M1/m1/m2 checks
            for bad_name, bad_src, expected_sub in (
                (
                    "m1_hard_f64_reject.sal",
                    "module m;\nfn main() { let x: f64 = loop { if true { break if true { 5 % 2 } else { 4 }; } break 1; }; io::println(x); }\n",
                    "[E_TYPE] `break` value",
                ),
                (
                    "m1_mixed_float_reject.sal",
                    "module m;\nfn main() { let x = loop { if true { break 5 % 2; } break 1.5; } as f64; io::println(x); }\n",
                    "[E_TYPE] `break` value",
                ),
                (
                    "m2_wrong_ret_reject.sal",
                    "module m;\nfn f(a: bool, b: bool, u: usize) -> usize { loop { if a { break if b { 4294967296 % 3 } else { return false; }; } break u; } }\nfn main() { io::println(f(true, true, 1)); }\n",
                    "[E_TYPE] return value",
                ),
                (
                    "m2_no_usize_peer_reject.sal",
                    "module m;\nfn f(a: bool, b: bool) -> i32 { loop { if a { break if b { 4294967296 % 3 } else { return 0; }; } break 1; } }\nfn main() { io::println(f(true, true)); }\n",
                    "[E_TYPE] i32 literal is out of range",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, bad_name)
                self.assertIn(expected_sub, rb.stderr, bad_name)

            # 2. m3: Existing-but-unparseable dotted submodule must not fall back to parent-member import
            def run_lsp_msgs(msgs):
                frames = b"".join(
                    f"Content-Length: {len(body := json.dumps(m).encode('utf-8'))}\r\n\r\n".encode("ascii") + body
                    for m in msgs
                )
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=frames, capture_output=True, timeout=15)
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
                out = proc.stdout
                parsed = []
                idx = 0
                while idx < len(out):
                    sep = out.find(b"\r\n\r\n", idx)
                    if sep == -1:
                        break
                    hdr_bytes = out[idx:sep].decode("ascii")
                    clen = 0
                    for hline in hdr_bytes.split("\r\n"):
                        if hline.lower().startswith("content-length:"):
                            clen = int(hline.split(":", 1)[1].strip())
                    start = sep + 4
                    parsed.append(json.loads(out[start:start + clen].decode("utf-8")))
                    idx = start + clen
                return {m["id"]: m for m in parsed if "id" in m}

            m3_ws = root / "lsp_r12_m3"
            (m3_ws / "ward" / "bed").mkdir(parents=True)
            w_bed = m3_ws / "ward" / "bed.sal"
            w_sub = m3_ws / "ward" / "bed" / "make.sal"
            w_main = m3_ws / "main.sal"
            w_bed_src = "module ward.bed;\nexport fn make() -> i32 { 1 }\n"
            w_sub_bad = "module ward.bed.make;\nexport fn triage(\n"
            w_sub_ok = "module ward.bed.make;\nexport fn triage() -> i32 { 2 }\n"
            w_main_src = "module main;\nimport ward.bed.make;\nfn main() { io::println(make::triage()); }\n"
            w_bed.write_text(w_bed_src, encoding="utf-8")
            w_sub.write_text(w_sub_bad, encoding="utf-8")
            w_main.write_text(w_main_src, encoding="utf-8")

            res_bad = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_bed.as_uri(), "languageId": "salus", "version": 1, "text": w_bed_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_sub.as_uri(), "languageId": "salus", "version": 1, "text": w_sub_bad}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_main.as_uri(), "languageId": "salus", "version": 1, "text": w_main_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": w_bed.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "create"}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": w_sub.as_uri(), "version": 2}, "contentChanges": [{"text": w_sub_ok}]}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": w_bed.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "create"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertEqual(set(res_bad[2]["result"]["changes"].keys()), {w_bed.as_uri()}, res_bad[2])
            self.assertEqual(set(res_bad[3]["result"]["changes"].keys()), {w_bed.as_uri()}, res_bad[3])

            # Confirm deleting the submodule restores parent-member resolution to ward.bed
            w_sub.unlink()
            w_main_member_src = "module main;\nimport ward.bed.make;\nfn main() { io::println(make()); }\n"
            w_main.write_text(w_main_member_src, encoding="utf-8")
            res_absent = run_lsp_msgs([
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": m3_ws.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_bed.as_uri(), "languageId": "salus", "version": 1, "text": w_bed_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": w_main.as_uri(), "languageId": "salus", "version": 1, "text": w_main_member_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": w_bed.as_uri()}, "position": {"line": 1, "character": 10}, "newName": "create"}},
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            self.assertEqual(set(res_absent[2]["result"]["changes"].keys()), {w_bed.as_uri(), w_main.as_uri()}, res_absent[2])

            # 3. m4: C11 prototype-scope vs file-scope struct tag rules in bindgen
            for idx, bad_hdr in enumerate((
                "int f(struct S * restrict p);\nint f(struct S * p);\n",
                "int f(struct S * p);\nint f(struct S * p);\n",
                "int f(struct S * p);\nstruct S;\nint f(struct S * p);\n",
            )):
                hp = self.write_case(root, f"bg_r12_bad_{idx}.h", bad_hdr)
                rb = self.run_salus("bindgen", str(hp))
                self.assertNotEqual(rb.returncode, 0, bad_hdr)
                self.assertIn("E_SYNTAX", rb.stderr, bad_hdr)

            for idx, (ok_hdr, expected_decl) in enumerate((
                ("struct S;\nint f(struct S * restrict p);\nint f(struct S * p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct S *f(void);\nstruct S *f(void);\n", "fn f() -> *mut S;"),
                ("struct S *g(void);\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct S *f(struct S *p);\nstruct S *f(struct S *p);\n", "fn f(p: *mut S) -> *mut S;"),
                ("struct S { int x; };\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
            )):
                hp = self.write_case(root, f"bg_r12_ok_{idx}.h", ok_hdr)
                ro = self.run_salus("bindgen", str(hp))
                self.assertEqual(ro.returncode, 0, f"{ok_hdr}\n{ro.stderr}")
                self.assertEqual(ro.stdout.count("fn f("), 1, ro.stdout)
                self.assertIn(expected_decl, ro.stdout, ok_hdr)
                gs = self.write_case(root, f"bg_r12_ok_{idx}.sal", ro.stdout)
                rc = self.run_salus("check", "--library", str(gs))
                self.assertEqual(rc.returncode, 0, f"{ok_hdr}\n{rc.stderr}")

    def test_stage7a_r13_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. M1 (symmetric diverging-call / loop / while-let literal inference)
            #    and m1 (unannotated local compound break deferral with assert(false) / while true {})
            r13_src = (
                "module r13_regressions;\n"
                "fn m1_exact_1(b: bool, c: bool, v: i32) -> i32 {\n"
                "    let x = (if b { 5 % 2 } else { return v; }) + (if c { 1 } else { assert(false) });\n"
                "    x\n"
                "}\n"
                "fn m1_exact_1_rev(b: bool, c: bool, v: i32) -> i32 {\n"
                "    let x = (if c { 1 } else { assert(false) }) + (if b { 5 % 2 } else { return v; });\n"
                "    x\n"
                "}\n"
                "fn m1_i8_assert(b: bool, v: i8) -> i8 {\n"
                "    let x = (if b { 5 % 2 } else { assert(false) }) + v;\n"
                "    x\n"
                "}\n"
                "fn m1_i8_assert_rev(b: bool, v: i8) -> i8 {\n"
                "    let x = v + (if b { 5 % 2 } else { assert(false) });\n"
                "    x\n"
                "}\n"
                "fn m1_usize_while_true(b: bool, v: usize) -> usize {\n"
                "    let x = (if b { 5 % 2 } else { while true {} }) + v;\n"
                "    x\n"
                "}\n"
                "fn m1_match_assert(b: bool, v: i16) -> i16 {\n"
                "    let x = (match b { true => 5 % 2, false => assert(false) }) + v;\n"
                "    x\n"
                "}\n"
                "fn m1_f32_if_arms(b: bool, c: bool, v: f32) -> f32 {\n"
                "    if b { if c { 1.5 } else { assert(false) } } else { v }\n"
                "}\n"
                "fn m1_nonsyn_lhs(b: bool, v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if b { 5 % 2 } else { while let _ = y {} }) + v;\n"
                "    x\n"
                "}\n"
                "fn m1_nonsyn_rhs(b: bool, c: bool, v: i32) -> i32 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if b { 5 % 2 } else { return v; }) + (if c { 1 } else { while let _ = y {} });\n"
                "    x\n"
                "}\n"
                "fn m1_nonsyn_if_branch(b: bool, c: bool, v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    if b { if c { 5 % 2 } else { while let _ = y {} } } else { v }\n"
                "}\n"
                "fn m1_nonsyn_match_arm(b: bool, c: bool, v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    match b { true => if c { 5 % 2 } else { while let _ = y {} }, false => v }\n"
                "}\n"
                "fn r12_m1_if_unannot(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break if b { 4294967296 % 3 } else { assert(false) }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn r12_m1_if_rev(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break u; }\n"
                "        break if b { 4294967296 % 3 } else { assert(false) };\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn r12_m1_match_unannot(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break match b { true => 4294967296 % 3, false => assert(false) }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn r12_m1_block_unannot(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break { let k = 1; if b { 4294967296 % 3 } else { assert(false) } }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn r12_m1_nested_loop_unannot(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break loop { if b { break 4294967296 % 3; } else { break assert(false); } }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn r12_m1_while_true_unannot(a: bool, b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if a { break if b { 4294967296 % 3 } else { while true {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn main() {\n"
                "    io::println(m1_exact_1(true, true, 9));\n"
                "    io::println(m1_exact_1_rev(true, true, 9));\n"
                "    io::println(m1_i8_assert(true, 4));\n"
                "    io::println(m1_i8_assert_rev(true, 5));\n"
                "    io::println(m1_usize_while_true(true, 6));\n"
                "    io::println(m1_match_assert(true, 7));\n"
                "    io::println(m1_f32_if_arms(true, true, 2.0));\n"
                "    io::println(m1_nonsyn_lhs(true, 8));\n"
                "    io::println(m1_nonsyn_rhs(true, true, 9));\n"
                "    io::println(m1_nonsyn_if_branch(true, true, 10));\n"
                "    io::println(m1_nonsyn_match_arm(true, true, 11));\n"
                "    io::println(r12_m1_if_unannot(true, true, 99));\n"
                "    io::println(r12_m1_if_rev(false, true, 99));\n"
                "    io::println(r12_m1_match_unannot(true, true, 99));\n"
                "    io::println(r12_m1_block_unannot(true, true, 99));\n"
                "    io::println(r12_m1_nested_loop_unannot(true, true, 99));\n"
                "    io::println(r12_m1_while_true_unannot(true, true, 99));\n"
                "}\n"
            )
            r13_file = self.write_case(root, "r13_regressions.sal", r13_src)
            self.assert_three_engines(r13_file, "2\n2\n5\n6\n7\n8\n1.5\n9\n2\n1\n1\n1\n1\n1\n1\n1\n1\n")
            ll_res = self.run_salus("emit-llvm", str(r13_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

            for bad_name, bad_src, expected_sub in (
                (
                    "bad_i32_cast_mismatch.sal",
                    "module m;\nfn main() { let v: i8 = 2; let bad: i32 = (if true { 5 % 2 } else { assert(false) }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "bad_unannot_loop_oob.sal",
                    "module m;\nfn f(a: bool, b: bool) -> i32 { let x = loop { if a { break if b { 4294967296 % 3 } else { assert(false) }; } break 1; }; x }\nfn main() { io::println(f(true, true)); }\n",
                    "[E_TYPE] i32 literal is out of range",
                ),
                (
                    "bad_phi_assert_defer.sal",
                    "module m;\nfn main() {\n    let p: Phi<usize> = Phi::new(4);\n    let _ = p.map(|v| (loop { break if v == v { 4294967296 % 3 } else { assert(false) }; }) as usize);\n}\n",
                    "Phi.map closure must be pure and cannot invoke `assert`",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, bad_name)
                self.assertIn(expected_sub, rb.stderr, bad_name)

            # 2. M2, m2, m3: C11 struct-tag scoping, formatting/multiline, and redefinition rejection in bindgen
            for idx, bad_hdr in enumerate((
                "int take(struct S *p);\nstruct S { int x; };\nstruct S *make(void);\n",
                "int take(struct S *p);\nstruct S *make(void);\n",
                "int f1(struct S *p);\nint f2(struct S *p);\n",
                "struct S { int x; };\nstruct S { int y; };\nint f(struct S *p);\n",
                "struct S\n{\n    int x;\n};\nstruct S\n{\n    int y;\n};\nint f(struct S *p);\n",
            )):
                hp = self.write_case(root, f"bg_r13_bad_{idx}.h", bad_hdr)
                rb = self.run_salus("bindgen", str(hp))
                self.assertNotEqual(rb.returncode, 0, bad_hdr)
                self.assertIn("E_SYNTAX", rb.stderr, bad_hdr)

            for idx, (ok_hdr, expected_decl) in enumerate((
                ("struct\tS;\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct S\n{\n    int x;\n};\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct\nS;\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct S;\nstruct S { int x; };\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("struct S { int x; };\nstruct S;\nint f(struct S *p);\nint f(struct S *p);\n", "fn f(p: *mut S) -> i32;"),
                ("int take(struct S *a, struct S *b);\n", "fn take(a: *mut S, b: *mut S) -> i32;"),
            )):
                hp = self.write_case(root, f"bg_r13_ok_{idx}.h", ok_hdr)
                ro = self.run_salus("bindgen", str(hp))
                self.assertEqual(ro.returncode, 0, f"{ok_hdr}\n{ro.stderr}")
                self.assertIn("struct S;", ro.stdout, ok_hdr)
                self.assertIn(expected_decl, ro.stdout, ok_hdr)
                gs = self.write_case(root, f"bg_r13_ok_{idx}.sal", ro.stdout)
                rc = self.run_salus("check", "--library", str(gs))
                self.assertEqual(rc.returncode, 0, f"{ok_hdr}\n{rc.stderr}")

    def test_stage7a_r14_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. C1, M1, M2, m1: condition-level breaks, order-independent binary/if/match inference,
            #    syntactic & non-syntactic WhileLet divergence, Range endpoint divergence
            r14_src = (
                "module r14_regressions;\n"
                "enum Color { A, B }\n"
                "fn c1_while_break() -> i8 {\n"
                "    let x = loop {\n"
                "        break if false { 1 } else { while break {} 7 as i8 };\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn c1_while_cond_branch_break(flag: bool) -> i8 {\n"
                "    let x = loop {\n"
                "        break if false { 1 } else { while if flag { break; } else { true } {} 9 as i8 };\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn c1_while_let_cond_break() -> i8 {\n"
                "    let x = loop {\n"
                "        break if false { 1 } else { while let _ = (break) {} 11 as i8 };\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_bin_i8(v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if true { 5 % 2 } else { while let _ = y {} }) + (if true { v } else { 1 });\n"
                "    x\n"
                "}\n"
                "fn m1_bin_i8_rev(v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if true { v } else { 1 }) + (if true { 5 % 2 } else { while let _ = y {} });\n"
                "    x\n"
                "}\n"
                "fn m1_bin_i16(v: i16) -> i16 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if true { 5 % 2 } else { while let _ = y {} }) + (if true { v } else { 1 });\n"
                "    x\n"
                "}\n"
                "fn m1_bin_i64(v: i64) -> i64 {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if true { 5 % 2 } else { while let _ = y {} }) + (if true { v } else { 1 });\n"
                "    x\n"
                "}\n"
                "fn m1_bin_usize(u: usize) -> usize {\n"
                "    let y: i32 = 1;\n"
                "    let x = (if true { 4294967296 % 3 } else { while let _ = y {} }) + (if true { u } else { 1 });\n"
                "    x\n"
                "}\n"
                "fn m1_bin_nonsyn_usize(b: bool, u: usize) -> usize {\n"
                "    let x = (if true { 4294967296 % 3 } else { while let true | false = b {} }) + (if true { u } else { 1 });\n"
                "    x\n"
                "}\n"
                "fn m1_if_enclosing_i8(c: bool, v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = if c { if true { 5 % 2 } else { while let _ = y {} } } else { if true { v } else { 1 } };\n"
                "    x\n"
                "}\n"
                "fn m1_if_enclosing_usize(c: bool, b: bool, u: usize) -> usize {\n"
                "    let x = if c { if true { 4294967296 % 3 } else { while let true | false = b {} } } else { if true { u } else { 1 } };\n"
                "    x\n"
                "}\n"
                "fn m1_if_enclosing_usize_rev(c: bool, b: bool, u: usize) -> usize {\n"
                "    let x = if c { if true { u } else { 1 } } else { if true { 4294967296 % 3 } else { while let true | false = b {} } };\n"
                "    x\n"
                "}\n"
                "fn m2_match_i8(v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = match y {\n"
                "        1 => if true { 1 } else { while let _ = y {} },\n"
                "        2 => if true { 5 % 2 } else { while let _ = y {} },\n"
                "        _ => v,\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m2_match_i8_rev(v: i8) -> i8 {\n"
                "    let y: i32 = 1;\n"
                "    let x = match y {\n"
                "        1 => v,\n"
                "        2 => if true { 5 % 2 } else { while let _ = y {} },\n"
                "        _ => if true { 1 } else { while let _ = y {} },\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m2_match_i16(v: i16) -> i16 {\n"
                "    let y: i32 = 1;\n"
                "    let x = match y {\n"
                "        1 => if true { 1 } else { while let _ = y {} },\n"
                "        2 => if true { 5 % 2 } else { while let _ = y {} },\n"
                "        _ => v,\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m2_match_i64(v: i64) -> i64 {\n"
                "    let y: i32 = 1;\n"
                "    let x = match y {\n"
                "        1 => if true { 1 } else { while let _ = y {} },\n"
                "        2 => if true { 5 % 2 } else { while let _ = y {} },\n"
                "        _ => v,\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m2_match_usize(b: bool, u: usize) -> usize {\n"
                "    let y: i32 = 1;\n"
                "    let x = match y {\n"
                "        1 => if true { 1 } else { while let true | false = b {} },\n"
                "        2 => if true { 4294967296 % 3 } else { while let _ = y {} },\n"
                "        _ => u,\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_while_let_wild(u: usize) -> usize {\n"
                "    let y: i32 = 1;\n"
                "    let x = loop {\n"
                "        if true { break if true { 4294967296 % 3 } else { while let _ = y {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_while_let_wild_rev(u: usize) -> usize {\n"
                "    let y: i32 = 1;\n"
                "    let x = loop {\n"
                "        if false { break u; }\n"
                "        break if true { 4294967296 % 3 } else { while let _ = y {} };\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_nonsyn_bool(b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if true { break if true { 4294967296 % 3 } else { while let true | false = b {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn mk_color() -> Color { Color::A }\n"
                "fn m1_loop_nonsyn_enum(c: Color, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if true { break match c { Color::A => 4294967296 % 3, Color::B => while let Color::A | Color::B = mk_color() {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_nonsyn_iflet(b: bool, u: usize) -> usize {\n"
                "    let opt: Option<i32> = Some(1);\n"
                "    let x = loop {\n"
                "        if true { break if let Some(_) = opt { 4294967296 % 3 } else { while let true | false = b {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_nonsyn_block(b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if true { break { let k = 1; if true { 4294967296 % 3 } else { while let true | false = b {} } }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_nonsyn_nested(b: bool, u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if true { break loop { if true { break 4294967296 % 3; } else { break while let true | false = b {}; } }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn m1_loop_range_assert(u: usize) -> usize {\n"
                "    let x = loop {\n"
                "        if true { break if true { 4294967296 % 3 } else { for n in 0..assert(false) {} }; }\n"
                "        break u;\n"
                "    };\n"
                "    x\n"
                "}\n"
                "fn main() {\n"
                "    io::println(c1_while_break());\n"
                "    io::println(c1_while_cond_branch_break(true));\n"
                "    io::println(c1_while_let_cond_break());\n"
                "    io::println(m1_bin_i8(3));\n"
                "    io::println(m1_bin_i8_rev(3));\n"
                "    io::println(m1_bin_i16(3));\n"
                "    io::println(m1_bin_i64(3));\n"
                "    io::println(m1_bin_usize(3));\n"
                "    io::println(m1_bin_nonsyn_usize(true, 3));\n"
                "    io::println(m1_if_enclosing_i8(true, 3));\n"
                "    io::println(m1_if_enclosing_usize(true, true, 3));\n"
                "    io::println(m1_if_enclosing_usize_rev(false, true, 3));\n"
                "    io::println(m2_match_i8(3));\n"
                "    io::println(m2_match_i8_rev(3));\n"
                "    io::println(m2_match_i16(3));\n"
                "    io::println(m2_match_i64(3));\n"
                "    io::println(m2_match_usize(true, 3));\n"
                "    io::println(m1_loop_while_let_wild(9));\n"
                "    io::println(m1_loop_while_let_wild_rev(9));\n"
                "    io::println(m1_loop_nonsyn_bool(true, 9));\n"
                "    io::println(m1_loop_nonsyn_enum(Color::A, 9));\n"
                "    io::println(m1_loop_nonsyn_iflet(true, 9));\n"
                "    io::println(m1_loop_nonsyn_block(true, 9));\n"
                "    io::println(m1_loop_nonsyn_nested(true, 9));\n"
                "    io::println(m1_loop_range_assert(9));\n"
                "}\n"
            )
            r14_file = self.write_case(root, "r14_regressions.sal", r14_src)
            self.assert_three_engines(
                r14_file,
                "7\n9\n11\n4\n4\n4\n4\n4\n4\n1\n1\n1\n1\n3\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n1\n",
            )
            ll_res = self.run_salus("emit-llvm", str(r14_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

            for bad_name, bad_src, expected_sub in (
                (
                    "c1_bad_bool.sal",
                    "module m;\nfn main() { let x = loop { break if false { 1 } else { while break {} true }; }; }\n",
                    "[E_TYPE]",
                ),
                (
                    "c1_bad_result.sal",
                    "module m;\nenum MyErr { Bad }\nfn mk() -> Result<i8, MyErr> { Ok(1) }\nfn ok_helper() -> Result<i8, MyErr> { loop { break if false { mk() } else { while (return Ok(7)) {} }; } }\nfn bad_helper() -> Result<i8, MyErr> { let _ = ok_helper(); loop { break if false { mk() } else { while break {} }; } }\nfn main() -> i32 { 0 }\n",
                    "[E_TYPE] `else` branch expects Result<i8, MyErr>",
                ),
                (
                    "c1_bad_phi.sal",
                    "module m;\nfn main() { let x = loop { break if false { 1 } else { while break {} Phi::new(5 as i8) }; }; let _ = x; }\n",
                    "[E_PHI]",
                ),
                (
                    "m1_bad_hard_i32.sal",
                    "module m;\nfn main() { let y: i32 = 1; let v: i8 = 3; let _: i32 = (if true { 5 % 2 } else { while let _ = y {} }) + (if true { v } else { 1 }); }\n",
                    "[E_TYPE]",
                ),
                (
                    "m2_bad_hard_i32.sal",
                    "module m;\nfn main() { let y: i32 = 1; let v: i8 = 3; let _: i32 = match y { 1 => if true { 1 } else { while let _ = y {} }, 2 => if true { 5 % 2 } else { while let _ = y {} }, _ => v }; }\n",
                    "[E_TYPE]",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, bad_name)
                self.assertIn(expected_sub, rb.stderr, bad_name)

            # 2. M3, m2, m3: bindgen comments with braces, EOF brace/semicolon validation,
            #    nested file-scope struct tags, and same-line struct declarations
            for idx, (ok_hdr, expected_decls) in enumerate((
                ("struct S {\n    int x; // {\n};\nint f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("struct S {\n    int x; /* { */\n};\nint f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("struct Outer {\n    struct S { int x; } inner;\n};\nint f(struct S *p);\nint g(struct S *p);\n",
                 ["struct S;", "fn f(p: *mut S) -> i32;", "fn g(p: *mut S) -> i32;"]),
                ("struct Outer { struct Inner *next; };\nint f(struct Inner *p);\nint g(struct Inner *p);\nstruct Inner { int v; };\n",
                 ["struct Inner;", "fn f(p: *mut Inner) -> i32;", "fn g(p: *mut Inner) -> i32;"]),
                ("struct S { struct S *next; };\nint f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("struct S; struct S { int x; };\nint f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("struct S { int x; }; struct S;\nint f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("struct S { int x; }; int f(struct S *p);\n", ["struct S;", "fn f(p: *mut S) -> i32;"]),
                ("/* union ... (* */\nint f(int a /* , ... */);\n", ["fn f(a: i32) -> i32;"]),
                ("struct Outer { struct Inner { int x; } inner; };\n", ["extern \"C\""]),
            )):
                hp = self.write_case(root, f"bg_r14_ok_{idx}.h", ok_hdr)
                ro = self.run_salus("bindgen", str(hp))
                self.assertEqual(ro.returncode, 0, f"{ok_hdr}\n{ro.stderr}")
                for exp in expected_decls:
                    self.assertIn(exp, ro.stdout, ok_hdr)
                if "struct Outer" in ok_hdr and "struct S" in ok_hdr:
                    self.assertNotIn("struct Outer;", ro.stdout, ok_hdr)
                gs = self.write_case(root, f"bg_r14_ok_{idx}.sal", ro.stdout)
                rc = self.run_salus("check", "--library", str(gs))
                self.assertEqual(rc.returncode, 0, f"{ok_hdr}\n{rc.stderr}")

            for idx, bad_hdr in enumerate((
                "struct S { int x; // {\n};\nint f(struct S *p);\nint f(int x);\n",
                "struct S {\n    int x;\n",
                "struct S { int x; }\n",
                "struct S { int x; }; }\n",
                "struct S { /* unterminated\n",
                "struct Outer { struct S { int x; } inner; };\nstruct S { int y; };\nint f(struct S *p);\n",
                "struct Outer { struct S { int x; } a; struct S { int y; } b; };\n",
                "struct S { struct S { int x; } inner; };\n",
                "struct S { int x; }; struct S { int y; };\n",
                "int f(struct S *p);\nstruct Outer { struct S { int x; } inner; };\n",
                "struct S { union { int a; float b; } u; };\n",
            )):
                hp = self.write_case(root, f"bg_r14_bad_{idx}.h", bad_hdr)
                rb = self.run_salus("bindgen", str(hp))
                self.assertNotEqual(rb.returncode, 0, bad_hdr)
                self.assertIn("E_SYNTAX", rb.stderr, bad_hdr)

    def test_stage7a_r15_regressions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()

            # 1. Negative soundness & lifetime regressions caught in R14 audit
            for bad_name, bad_src, expected_sub in (
                (
                    "and_bug.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let x = loop {\n"
                    "        break if false { 1 } else {\n"
                    "            { (if false { assert(false); 1 } else { false }) && (if true { assert(false); 1 } else { assert(false); 1 }) }\n"
                    "        };\n"
                    "    };\n"
                    "    io::println(x);\n"
                    "}\n",
                    "[E_TYPE]",
                ),
                (
                    "or_bug.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let x = loop {\n"
                    "        break if false { 1 } else {\n"
                    "            { (if false { assert(false); 1 } else { true }) || (if true { assert(false); 1 } else { assert(false); 1 }) }\n"
                    "        };\n"
                    "    };\n"
                    "    io::println(x);\n"
                    "}\n",
                    "[E_TYPE]",
                ),
                (
                    "and_no_block_bug.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let x = loop {\n"
                    "        break if false { 1 } else {\n"
                    "            (if false { assert(false); 1 } else { false }) && (if true { assert(false); 1 } else { assert(false); 1 })\n"
                    "        };\n"
                    "    };\n"
                    "    io::println(x);\n"
                    "}\n",
                    "[E_TYPE]",
                ),
                (
                    "life_outer_if.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let r = if true {\n"
                    "        let s = String::from(\"abc\");\n"
                    "        if true { &s } else { return; 1 }\n"
                    "    } else {\n"
                    "        \"ok\"\n"
                    "    };\n"
                    "    io::println(r);\n"
                    "}\n",
                    "[E_LIFETIME]",
                ),
                (
                    "life_match_nested.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let opt: Option<String> = Some(String::from(\"abc\"));\n"
                    "    let r = if true {\n"
                    "        match opt {\n"
                    "            Some(s) => if true { &s } else { assert(false); 1 },\n"
                    "            None => \"ok\",\n"
                    "        }\n"
                    "    } else {\n"
                    "        \"ok\"\n"
                    "    };\n"
                    "    io::println(r);\n"
                    "}\n",
                    "[E_LIFETIME]",
                ),
                (
                    "if_let_nested_escape.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let opt: Option<String> = Some(String::from(\"abc\"));\n"
                    "    let r = if true {\n"
                    "        if let Some(s) = opt { if true { &s } else { assert(false); 1 } } else { \"ok\" }\n"
                    "    } else { \"ok\" };\n"
                    "    io::println(r);\n"
                    "}\n",
                    "[E_LIFETIME]",
                ),
                (
                    "binary_lhs_block_escape.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let b = ({\n"
                    "        let s = String::from(\"abc\");\n"
                    "        if true { &s } else { assert(false); 1 }\n"
                    "    }) == \"ok\";\n"
                    "    io::println(b);\n"
                    "}\n",
                    "[E_LIFETIME]",
                ),
                (
                    "life_loop_local_escape.sal",
                    "module m;\n"
                    "fn main() {\n"
                    "    let r = if true {\n"
                    "        loop {\n"
                    "            let s = String::from(\"abc\");\n"
                    "            break if true { &s } else { assert(false); 1 };\n"
                    "        }\n"
                    "    } else { \"ok\" };\n"
                    "    io::println(r);\n"
                    "}\n",
                    "[E_LIFETIME]",
                ),
            ):
                bp = self.write_case(root, bad_name, bad_src)
                rb = self.run_salus("check", str(bp))
                self.assertNotEqual(rb.returncode, 0, bad_name)
                self.assertIn(expected_sub, rb.stderr, bad_name)

            # 2. Positive valid outer-borrow lifetime & short-circuit bool inference cases across all 3 engines
            r15_src = (
                "module r15_regressions;\n"
                "fn life_loop_nested_outer_valid() -> String {\n"
                "    let outer = String::from(\"abc\");\n"
                "    let r = if true {\n"
                "        loop {\n"
                "            break if true { &outer } else { assert(false); 1 };\n"
                "        }\n"
                "    } else {\n"
                "        \"ok\"\n"
                "    };\n"
                "    String::from(r)\n"
                "}\n"
                "fn outer_borrow_in_inner_block() -> String {\n"
                "    let outer = String::from(\"xyz\");\n"
                "    let r = if true {\n"
                "        let inner = String::from(\"tmp\");\n"
                "        let _ = inner;\n"
                "        if true { &outer } else { assert(false); 1 }\n"
                "    } else {\n"
                "        \"ok\"\n"
                "    };\n"
                "    String::from(r)\n"
                "}\n"
                "fn outer_borrow_in_match() -> String {\n"
                "    let outer = String::from(\"m1\");\n"
                "    let opt: Option<i32> = Some(1);\n"
                "    let r = if true {\n"
                "        match opt {\n"
                "            Some(_) => if true { &outer } else { assert(false); 1 },\n"
                "            None => \"ok\",\n"
                "        }\n"
                "    } else {\n"
                "        \"ok\"\n"
                "    };\n"
                "    String::from(r)\n"
                "}\n"
                "fn main() {\n"
                "    let b_and = loop {\n"
                "        break if false { true } else {\n"
                "            { (if false { assert(false); 1 } else { false }) && (if true { assert(false); 1 } else { assert(false); 1 }) }\n"
                "        };\n"
                "    };\n"
                "    let b_or = loop {\n"
                "        break if false { false } else {\n"
                "            { (if false { assert(false); 1 } else { true }) || (if true { assert(false); 1 } else { assert(false); 1 }) }\n"
                "        };\n"
                "    };\n"
                "    io::println(life_loop_nested_outer_valid());\n"
                "    io::println(outer_borrow_in_inner_block());\n"
                "    io::println(outer_borrow_in_match());\n"
                "    io::println(b_and);\n"
                "    io::println(b_or);\n"
                "}\n"
            )
            r15_file = self.write_case(root, "r15_regressions.sal", r15_src)
            self.assert_three_engines(r15_file, "abc\nxyz\nm1\nfalse\ntrue\n")
            ll_res = self.run_salus("emit-llvm", str(r15_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

    def test_stage7a_r16_regressions(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            c1_ok_src = (
                "module m;\n"
                "enum MyErr { Bad }\n"
                "fn mk() -> Result<i8, MyErr> { Ok(1) }\n"
                "fn ok_helper() -> Result<i8, MyErr> {\n"
                "    loop {\n"
                "        break if false { mk() } else { while (return Ok(7)) {} };\n"
                "    }\n"
                "}\n"
                "fn main() {\n"
                "    match ok_helper() {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(_) => io::println(-1),\n"
                "    }\n"
                "}\n"
            )
            c1_ok_file = self.write_case(root, "c1_ok_control.sal", c1_ok_src)
            self.assert_three_engines(c1_ok_file, "7\n")
            ll_ok = self.run_salus("emit-llvm", str(c1_ok_file))
            self.assertEqual(ll_ok.returncode, 0, ll_ok.stderr)
            self.assertIn("define i32 @main(", ll_ok.stdout)

            m1_pos_src = (
                "module m;\n"
                "enum Single { Unit }\n"
                "fn mk_single() -> Single { Single::Unit }\n"
                "fn opt_i8(c: bool) -> Option<i8> { if c { None } else { Some(2) } }\n"
                "fn arr_i16() -> [i16; 1] { [2] }\n"
                "fn arr_u64() -> [usize; 1] { [2] }\n"
                "fn coal_i64(c: bool) -> i64 { if c { 1 } else { None ?? 2 } }\n"
                "fn if_div_i8(v: i8) -> i8 {\n"
                "    let a = (if true { 1 } else { return 0; }) + v;\n"
                "    let b = v + (if false { return 0; } else { 2 });\n"
                "    let c = v + (if false { None ?? 2 } else { 3 });\n"
                "    a + b + c\n"
                "}\n"
                "fn match_and_iflet_i16(v: i16) -> i16 {\n"
                "    let a = (match true { true => 1, false => return 0 }) + v;\n"
                "    let b = v + (match true { true => 2, false => None ?? 4 });\n"
                "    let o1: Option<i8> = Some(1);\n"
                "    let c = (if let Some(_) = o1 { 3 } else { return 0; }) + v;\n"
                "    let o2: Option<i8> = Some(1);\n"
                "    let d = v + (if let Some(_) = o2 { 4 } else { None ?? 5 });\n"
                "    a + b + c + d\n"
                "}\n"
                "fn loop_and_wl_i64(v: i64) -> i64 {\n"
                "    let a = (loop { if true { break 1; } else { break return 0; } }) + v;\n"
                "    let b = v + (loop { break 4; });\n"
                "    let c = (if true { 2 } else { while let Single::Unit = mk_single() {} }) + v;\n"
                "    let d: i64 = (if false { None ?? 2 } else { 5 }) + v;\n"
                "    a + b + c + d\n"
                "}\n"
                "fn bins_usize(v: usize) -> usize {\n"
                "    let a = (if true { 1 } else { return 0; }) + v;\n"
                "    let b = v + (if false { None ?? 2 } else { 3 });\n"
                "    let c: usize = (match true { true => 2, false => None ?? 4 }) + v;\n"
                "    let o: Option<usize> = Some(9);\n"
                "    let d = (if let Some(_) = o { 4 } else { return 0; }) + v;\n"
                "    let e = (loop { break 5; }) + v;\n"
                "    a + b + c + d + e\n"
                "}\n"
                "fn main() {\n"
                "    io::println(opt_i8(true) ?? 9);\n"
                "    io::println(opt_i8(false) ?? 9);\n"
                "    io::println(arr_i16()[0]);\n"
                "    io::println(arr_u64()[0]);\n"
                "    io::println(coal_i64(true));\n"
                "    io::println(coal_i64(false));\n"
                "    io::println(if_div_i8(2));\n"
                "    io::println(match_and_iflet_i16(3));\n"
                "    io::println(loop_and_wl_i64(5));\n"
                "    io::println(bins_usize(4));\n"
                "}\n"
            )
            m1_pos_file = self.write_case(root, "r16_m1_pos.sal", m1_pos_src)
            self.assert_three_engines(m1_pos_file, "9\n2\n2\n2\n1\n2\n12\n22\n32\n35\n")
            ll_m1 = self.run_salus("emit-llvm", str(m1_pos_file))
            self.assertEqual(ll_m1.returncode, 0, ll_m1.stderr)
            self.assertIn("define i32 @main(", ll_m1.stdout)

            m1_neg_cases = [
                (
                    "m1_neg_if_none.sal",
                    "module m;\nfn main() { let v: i64 = 1; let _ = (if true { 1 } else { None }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "m1_neg_if_some.sal",
                    "module m;\nfn main() { let v: i64 = 1; let _ = (if true { 1 } else { Some(2) }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "m1_neg_if_arr.sal",
                    "module m;\nfn main() { let v: i64 = 1; let _ = (if true { 1 } else { [2] }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "m1_neg_dead_lit_coal.sal",
                    "module m;\nfn f() -> i32 { let v: i64 = 1; let _ = (if false { None ?? 2.0 } else if true { 1 } else { return 0; }) + v; 0 }\nfn main() {}\n",
                    "got f64 and i64",
                ),
                (
                    "m1_neg_match_some.sal",
                    "module m;\nfn main() { let v: i64 = 1; let _ = (match true { true => 1, false => Some(2) }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "m1_neg_iflet_arr.sal",
                    "module m;\nfn main() { let v: i64 = 1; let o: Option<i8> = Some(1); let _ = (if let Some(_) = o { 1 } else { [2] }) + v; }\n",
                    "[E_TYPE]",
                ),
                (
                    "m1_neg_loop_none.sal",
                    "module m;\nfn main() { let v: i64 = 1; let _ = (loop { if true { break 1; } else { break None; } }) + v; }\n",
                    "[E_TYPE]",
                ),
            ]
            for name, src, needle in m1_neg_cases:
                p = self.write_case(root, name, src)
                for eng in ENGINES:
                    with self.subTest(case=name, engine=eng):
                        res = self.run_salus("run", "--engine", eng, str(p))
                        self.assertNotEqual(res.returncode, 0, f"{name}/{eng} unexpectedly succeeded")
                        self.assertIn(needle, res.stderr, f"{name}/{eng}: {res.stderr}")

            # M2: C11 phase-2 backslash-newline splicing and physical --json line numbers.
            m2_h = self.write_case(
                root,
                "m2_spliced.h",
                "// ignored \\\nint poisoned(void);\n#def\\\nine X 1\nconst char *s = \"ab\\\ncd\";\nint a(void); /* c1 \\\nc2 */\nin\\\nt sp\\\nlit_api(int x);\n",
            )
            m2_res = self.run_salus("bindgen", "--json", str(m2_h))
            self.assertEqual(m2_res.returncode, 0, m2_res.stderr)
            m2_json = json.loads(m2_res.stdout)
            self.assertEqual(
                {f["name"]: f["line"] for f in m2_json["functions"]},
                {"a": 7, "split_api": 9},
            )

            # M3: Inline C function definitions before/between/after prototypes + tag registration + strict EOF ';'.
            m3_pos_h = self.write_case(
                root,
                "m3_inline.h",
                "static inline int helper(int x) { if (x) { return 1; } return 0; }\n"
                "int api_mid(int v);\n"
                "struct Point { int x; } make_pt(int x) { struct Point p = {x}; return p; }\n"
                "int api_end(struct Point *p);\n",
            )
            m3_res = self.run_salus("bindgen", "--json", str(m3_pos_h))
            self.assertEqual(m3_res.returncode, 0, m3_res.stderr)
            m3_json = json.loads(m3_res.stdout)
            self.assertEqual(
                {f["name"]: f["line"] for f in m3_json["functions"]},
                {"api_mid": 2, "api_end": 4},
            )

            for bad_name, bad_src, needle in [
                ("m3_eof_missing_semi.h", "void ok_fn(void) {}\nstruct Bad { int x; }\n", "missing ';'"),
                ("m3_dup_struct_fn.h", "struct S { int a; } mk_s(void) { struct S r = {0}; return r; }\nstruct S { int b; };\n", "duplicate C struct definition"),
                ("m1_m2_adjacent_struct.h", "struct S { int a; } struct S { int b; };\n", "[E_SYNTAX]"),
                ("m2_adjacent_typedef_struct.h", "typedef struct A { int a; } struct B { int b; };\n", "[E_SYNTAX]"),
            ]:
                bp = self.write_case(root, bad_name, bad_src)
                bres = self.run_salus("bindgen", str(bp))
                self.assertNotEqual(bres.returncode, 0, f"{bad_name} unexpectedly succeeded")
                self.assertIn(needle, bres.stderr, f"{bad_name}: {bres.stderr}")

            # m1: sizeof(...) inside struct body and array declarator suffix.
            m1_h = self.write_case(
                root,
                "m1_typedef_sizeof.h",
                "struct S;\n"
                "typedef struct Outer {\n"
                "    struct S *p;\n"
                "    int n[sizeof(int)];\n"
                "} Outer;\n"
                "struct Box { int x; } arr[sizeof(int)];\n"
                "int api(struct Outer *o, struct S *s, struct Box *b);\n",
            )
            m1_bres = self.run_salus("bindgen", "--json", str(m1_h))
            self.assertEqual(m1_bres.returncode, 0, m1_bres.stderr)
            m1_bjson = json.loads(m1_bres.stdout)
            self.assertEqual([f["name"] for f in m1_bjson["functions"]], ["api"])

    def test_stage7a_r17_regressions(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)

            # M1: Exact Astra R16 WhileLet + None ?? 2, R15 dead-literal siblings,
            # compound Option/Array wrappers, local let inside deferred blocks, and single-variant WhileLet.
            r17_pos_src = (
                "module m;\n"
                "enum Single { Unit }\n"
                "enum MyErr { Bad }\n"
                "fn mk_single() -> Single { Single::Unit }\n"
                "fn mk_ok() -> Result<i8, MyErr> { Ok(4) }\n"
                "fn match_i8(v: i8) -> i8 {\n"
                "    match true {\n"
                "        false => v,\n"
                "        true => if false { return 0; 1 }\n"
                "                else { while let true = false {}; None ?? 2 },\n"
                "    }\n"
                "}\n"
                "fn if_and_iflet_i16(v: i16) -> i16 {\n"
                "    let o: Option<i8> = None;\n"
                "    let a = if false { v } else {\n"
                "        if false { return 0; 1 } else { while let true = false {}; None ?? 2 }\n"
                "    };\n"
                "    let b = if let Some(_) = o { v } else {\n"
                "        if false { return 0; 1 } else { while let true = false {}; None ?? 3 }\n"
                "    };\n"
                "    a + b\n"
                "}\n"
                "fn loop_and_local_i64(v: i64) -> i64 {\n"
                "    let a = loop {\n"
                "        if false {\n"
                "            break v;\n"
                "        } else {\n"
                "            break if false { return 0; 1 }\n"
                "                  else { while let true = false {}; None ?? 2 };\n"
                "        }\n"
                "    };\n"
                "    let b = match true {\n"
                "        false => v,\n"
                "        true => {\n"
                "            let k: i64 = 10;\n"
                "            while let true = false {};\n"
                "            k + (None ?? 2)\n"
                "        },\n"
                "    };\n"
                "    a + b\n"
                "}\n"
                "fn dead_lit_and_usize(v: usize) -> usize {\n"
                "    let a = (if false { v } else if true { None ?? 2 } else { return 0; 1 }) + v;\n"
                "    let b = match true {\n"
                "        false => v,\n"
                "        true => if false { return 0; 1 } else { while let true = false {}; None ?? 3 },\n"
                "    };\n"
                "    let c = (if true { 2 } else { while let Single::Unit = mk_single() {} }) + v;\n"
                "    a + b + c\n"
                "}\n"
                "fn compound_opt_arr() -> i16 {\n"
                "    let v1: Option<i16> = Some(3);\n"
                "    let o1 = if false { v1 } else if true {\n"
                "        Some({ while let true = false {}; 2 })\n"
                "    } else {\n"
                "        return 0;\n"
                "    };\n"
                "    let v2: Option<i16> = Some(4);\n"
                "    let o2 = if false { v2 } else if true { None } else { return 0; };\n"
                "    let v3: [i16; 1] = [5];\n"
                "    let a3 = if false { v3 } else if true {\n"
                "        [{ while let true = false {}; 6 }]\n"
                "    } else {\n"
                "        return 0;\n"
                "    };\n"
                "    (o1 ?? 0) + (o2 ?? 1) + a3[0]\n"
                "}\n"
                "fn deferred_used_res(v: i8) -> i8 {\n"
                "    match true {\n"
                "        false => v,\n"
                "        true => if false { return 0; 1 } else {\n"
                "            let r = mk_ok();\n"
                "            while let true = false {};\n"
                "            match r { Ok(x) => x, Err(_) => 0 }\n"
                "        },\n"
                "    }\n"
                "}\n"
                "fn main() {\n"
                "    io::println(match_i8(5));\n"
                "    io::println(if_and_iflet_i16(5));\n"
                "    io::println(loop_and_local_i64(4));\n"
                "    io::println(dead_lit_and_usize(3));\n"
                "    io::println(compound_opt_arr());\n"
                "    io::println(deferred_used_res(1));\n"
                "}\n"
            )
            r17_pos_file = self.write_case(root, "r17_pos.sal", r17_pos_src)
            self.assert_three_engines(r17_pos_file, "2\n5\n14\n13\n9\n4\n")
            ll_res = self.run_salus("emit-llvm", str(r17_pos_file))
            self.assertEqual(ll_res.returncode, 0, ll_res.stderr)
            self.assertIn("define i32 @main(", ll_res.stdout)

            # Negative deferred-block diagnostics: unused Result & E_LIFETIME local escape.
            for neg_name, neg_src, needle in [
                (
                    "r17_unused_res.sal",
                    "module m;\nenum MyErr { Bad }\nfn mk_ok() -> Result<i8, MyErr> { Ok(1) }\n"
                    "fn bad(v: i8) -> i8 {\n"
                    "    match true {\n"
                    "        false => v,\n"
                    "        true => if false { return 0; 1 } else {\n"
                    "            let r = mk_ok();\n"
                    "            while let true = false {};\n"
                    "            2\n"
                    "        },\n"
                    "    }\n"
                    "}\nfn main() {}\n",
                    "unused Result bound to `r`",
                ),
                (
                    "r17_escape.sal",
                    "module m;\n"
                    "fn bad(b: &str) -> &str {\n"
                    "    match true {\n"
                    "        false => b,\n"
                    "        true => if false { return b; b } else {\n"
                    "            let s: String = String::from(\"hi\");\n"
                    "            while let true = false {};\n"
                    "            &s\n"
                    "        },\n"
                    "    }\n"
                    "}\nfn main() {}\n",
                    "[E_LIFETIME]",
                ),
            ]:
                np = self.write_case(root, neg_name, neg_src)
                for eng in ENGINES:
                    with self.subTest(case=neg_name, engine=eng):
                        res = self.run_salus("run", "--engine", eng, str(np))
                        self.assertNotEqual(res.returncode, 0, f"{neg_name}/{eng} unexpectedly succeeded")
                        self.assertIn(needle, res.stderr, f"{neg_name}/{eng}: {res.stderr}")

            # M4: Qualified struct object declarations and opaque syntax validation.
            m4_h1 = self.write_case(
                root,
                "m4_extern_ptr.h",
                "extern struct S *p;\nint api(struct S *q);\n",
            )
            r_h1 = self.run_salus("bindgen", "--json", str(m4_h1))
            self.assertEqual(r_h1.returncode, 0, r_h1.stderr)
            self.assertEqual([f["name"] for f in json.loads(r_h1.stdout)["functions"]], ["api"])

            m4_h2 = self.write_case(
                root,
                "m4_static_const_init.h",
                "struct S { int x; };\nstatic const struct S s = {0};\nint api(struct S *q);\n",
            )
            r_h2 = self.run_salus("bindgen", "--json", str(m4_h2))
            self.assertEqual(r_h2.returncode, 0, r_h2.stderr)
            self.assertEqual([f["name"] for f in json.loads(r_h2.stdout)["functions"]], ["api"])

            m4_bad = self.write_case(
                root,
                "m4_bad_struct.h",
                "struct S Bad { int x; };\n",
            )
            r_bad = self.run_salus("bindgen", str(m4_bad))
            self.assertNotEqual(r_bad.returncode, 0)
            self.assertIn("[E_SYNTAX]", r_bad.stderr)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
