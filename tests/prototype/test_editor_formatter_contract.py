"""Tests for #38: multi-file editor inspect/diagnostics file accuracy and formatter idempotence + semantic equivalence."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str, stdin_text: str | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        input=stdin_text,
        text=True,
        capture_output=True,
        check=False,
    )


class TestEditorFormatterContract(unittest.TestCase):
    def test_multifile_inspect_and_diagnostics_point_to_actual_files(self) -> None:
        dose_src = """module dose;

export fn compute_mg(weight_kg: f64[kg]) -> f64[mg] {
    let per_kg = 5.0[mg/kg];
    weight_kg * per_kg
}
"""
        main_src = """module app;
import dose;

fn main() {
    let d = dose::compute_mg(70.0[kg]);
    io::println(f"{d}");
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            dose_f = td / "dose.sal"
            main_f = td / "main.sal"
            proj_f = td / "clinic.salproj"
            dose_f.write_text(dose_src, encoding="utf-8")
            main_f.write_text(main_src, encoding="utf-8")
            proj_f.write_text('entry "main.sal";\n', encoding="utf-8")

            r_ins = run_salus("inspect", "--project", str(proj_f), str(main_f))
            self.assertEqual(r_ins.returncode, 0, r_ins.stderr)
            payload = json.loads(r_ins.stdout)
            text_blob = json.dumps(payload)
            self.assertIn("compute_mg", text_blob)
            self.assertIn("dose.sal", text_blob)

            # Edit dose.sal to introduce a unit mismatch and verify diagnostic points to dose.sal
            broken_dose = dose_src.replace("5.0[mg/kg]", "5.0[s]")
            dose_f.write_text(broken_dose, encoding="utf-8")
            r_chk = run_salus("check", str(main_f))
            self.assertEqual(r_chk.returncode, 1)
            self.assertIn("dose.sal:", r_chk.stderr)
            self.assertIn("[E_UNIT]", r_chk.stderr)

    def test_formatter_idempotence_and_semantic_equivalence(self) -> None:
        unformatted = """module  clinic.fmt_test;
fn   add_dose(a:i32,b:i32)->i32{
let   sum:i32=a+b;
if  sum>10{
return  sum;
}else{
return  sum+1;
}
}
fn main()->i32{
let x=add_dose(4,8);
let y=add_dose(2,3);
io::println(f"{x}:{y}");
0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            orig_f = td / "orig.sal"
            fmt_f = td / "formatted.sal"
            orig_f.write_text(unformatted, encoding="utf-8")

            r_fmt1 = run_salus("fmt", str(orig_f))
            self.assertEqual(r_fmt1.returncode, 0, r_fmt1.stderr)
            fmt1 = r_fmt1.stdout

            r_fmt2 = run_salus("fmt", "--stdin", stdin_text=fmt1)
            self.assertEqual(r_fmt2.returncode, 0, r_fmt2.stderr)
            self.assertEqual(fmt1, r_fmt2.stdout, "formatting twice must be idempotent")

            fmt_f.write_text(fmt1, encoding="utf-8")
            self.assertEqual(run_salus("fmt", "--check", str(fmt_f)).returncode, 0)

            # Also verify --indent-width 2 and --use-tabs are idempotent
            for extra in (("--indent-width", "2"), ("--use-tabs",)):
                r1 = run_salus("fmt", *extra, str(orig_f))
                self.assertEqual(r1.returncode, 0, r1.stderr)
                r2 = run_salus("fmt", *extra, "--stdin", stdin_text=r1.stdout)
                self.assertEqual(r2.returncode, 0, r2.stderr)
                self.assertEqual(r1.stdout, r2.stdout)

            # Semantic equivalence across AST, MIR, and Native before vs after formatting
            for engine_args in (["run"], ["run", "--engine", "mir"]):
                ro = run_salus(*engine_args, str(orig_f))
                rf = run_salus(*engine_args, str(fmt_f))
                self.assertEqual(ro.returncode, 0, ro.stderr)
                self.assertEqual(rf.returncode, 0, rf.stderr)
                self.assertEqual(ro.stdout, rf.stdout)
                self.assertEqual(ro.stderr, rf.stderr)
                self.assertEqual(ro.stdout.strip(), "12:6")

            bin_o = td / "orig_bin"
            bin_f = td / "fmt_bin"
            self.assertEqual(run_salus("build", "-o", str(bin_o), str(orig_f)).returncode, 0)
            self.assertEqual(run_salus("build", "-o", str(bin_f), str(fmt_f)).returncode, 0)
            no = subprocess.run([str(bin_o)], text=True, capture_output=True, check=False)
            nf = subprocess.run([str(bin_f)], text=True, capture_output=True, check=False)
            self.assertEqual(no.returncode, 0)
            self.assertEqual(no.stdout, nf.stdout)
            self.assertEqual(no.stderr, nf.stderr)

    def test_formatter_roundtrip_operators_attributes_and_contracts(self) -> None:
        source = """#![safety_class(B)]
module fmt.roundtrip;

#[test]
#[verifies("REQ-FMT-01")]
fn verify_roundtrip_ops() {
    var byte_val: u8 = 3;
    byte_val <<= 2;
    byte_val >>= 1;
    assert(byte_val == 6);
    let bx = Box::<i32> { item: 1 };
    assert(bx.tag() == 42);
    assert(bx.read_with(4) == 4);
}

concept Show {
    fn tag(&self) -> i32;
}

#[derive(Clone)]
struct Box<T> {
    item: T;

    fn read_with(&self, delta: i32) -> i32
        pre(delta >= 0)
        post(r: r >= delta)
    {
        let unused = delta;
        unused
    }
}

impl<T> Show for Box<T> {
    fn tag(&self) -> i32 {
        42
    }
}

#[req("REQ-FMT-01")]
fn mix_bits(a: u32, b: u16, p: &Box<i32>, q: *const u8, m: *mut u8) -> u32
    pre(a < 1000)
    post(res: res >= 0)
{
    var acc: u32 = ((a << 2) | (b as u32)) & ~1;
    acc <<= 1;
    acc >>= 1;
    let r: u32 = (acc >> 1) ^ 3;
    let _c = q as *const u8;
    let _m = m as *const u8;
    let _item = p.item;
    let f = |x: i32| x + 1;
    let g = || (2 as i32);
    let h: i32 = match f(g()) {
        1 | 2 => 10,
        _ => 20,
    };
    if h == 0 {
        return 0;
    }
    r
}

fn main() {
    var byte_val: u8 = 3;
    byte_val <<= 2;
    byte_val >>= 1;
    let val: i32 = 5;
    var bx = Box::<i32> { item: 1 };
    let _mr = &mut bx;
    let _sr = &bx;
    assert(bx.tag() == 42);
    assert(bx.read_with(4) == 4);
    assert(byte_val == 6);
    io::println(val << 1);
    io::println(val >> 1);
    io::println((7 & 3) | (8 ^ 1));
    io::println(bx.tag());
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            req = td / "roundtrip.requirements.txt"
            req.write_text("REQ-FMT-01\n", encoding="utf-8")
            src = td / "roundtrip.sal"
            src.write_text(source, encoding="utf-8")
            proj = td / "roundtrip.salproj"
            proj.write_text('entry "roundtrip.sal";\nrequirements "roundtrip.requirements.txt";\n', encoding="utf-8")

            r_fmt = run_salus("fmt", str(src))
            self.assertEqual(r_fmt.returncode, 0, r_fmt.stderr)
            formatted = r_fmt.stdout

            # Ensure critical tokens are never corrupted by formatting
            self.assertIn("#![safety_class(B)]", formatted)
            self.assertIn("#[derive(Clone)]", formatted)
            self.assertIn('#[req("REQ-FMT-01")]', formatted)
            self.assertIn("impl<T> Show for Box<T>", formatted)
            self.assertIn("q: *const u8, m: *mut u8", formatted)
            self.assertIn("let _mr = &mut bx;", formatted)
            self.assertIn("let _sr = &bx;", formatted)
            self.assertIn("<< 2", formatted)
            self.assertIn(">> 1", formatted)
            self.assertIn("<<= 1", formatted)
            self.assertIn(">>= 1", formatted)
            self.assertIn("| (b as u32)) & ~1", formatted)
            self.assertIn("1 | 2 =>", formatted)
            self.assertIn("|x: i32| x + 1", formatted)
            self.assertIn("|| (2 as i32)", formatted)
            self.assertIn("    pre(a < 1000)", formatted)
            self.assertIn("    post(res: res >= 0)", formatted)
            self.assertIn("        pre(delta >= 0)", formatted)
            self.assertIn("        post(r: r >= delta)", formatted)
            self.assertNotIn("< <", formatted)
            self.assertNotIn("> >", formatted)
            self.assertNotIn("#![ ", formatted)
            self.assertEqual(formatted, source)

            src.write_text(formatted, encoding="utf-8")
            self.assertEqual(run_salus("fmt", "--check", str(src)).returncode, 0)
            r_chk = run_salus("check", str(proj))
            self.assertEqual(r_chk.returncode, 0, r_chk.stderr)
            for engine_args in (["run"], ["run", "--engine", "mir"], ["test", "--engines=both"]):
                rr = run_salus(*engine_args, str(proj))
                self.assertEqual(rr.returncode, 0, rr.stderr)
                if engine_args[0] == "run":
                    self.assertEqual(rr.stdout, "10\n2\n11\n42\n")
            bin_rt = td / "roundtrip_bin"
            self.assertEqual(run_salus("build", "-o", str(bin_rt), str(proj)).returncode, 0)
            nr = subprocess.run([str(bin_rt)], text=True, capture_output=True, check=False)
            self.assertEqual((nr.returncode, nr.stdout), (0, "10\n2\n11\n42\n"))

            # Unformatted input (missing spaces around &/|/shifts, extra spaces around *const/#![)
            messy = (
                "#![ safety_class(B) ]\n"
                "module fmt.messy;\n"
                "fn f(p:*const u8,x:u32,y:u32)->u32\n"
                "pre(x<100)\n"
                "{\n"
                "var z=x<<2;\n"
                "z<<=1;\n"
                "z>>=1;\n"
                "(z|y)&(y|1)\n"
                "}\n"
                "fn main(){io::println(1);}\n"
            )
            rf = run_salus("fmt", "--stdin", stdin_text=messy)
            self.assertEqual(rf.returncode, 0, rf.stderr)
            self.assertIn("#![safety_class(B)]", rf.stdout)
            self.assertIn("p: *const u8", rf.stdout)
            self.assertIn("    pre(x < 100)", rf.stdout)
            self.assertIn("var z = x << 2;", rf.stdout)
            self.assertIn("z <<= 1;", rf.stdout)
            self.assertIn("z >>= 1;", rf.stdout)
            self.assertIn("(z | y) & (y | 1)", rf.stdout)
            mf = td / "messy.sal"
            mf.write_text(rf.stdout, encoding="utf-8")
            self.assertEqual(run_salus("fmt", "--check", str(mf)).returncode, 0)
            self.assertEqual(run_salus("check", str(mf)).returncode, 0, run_salus("check", str(mf)).stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
