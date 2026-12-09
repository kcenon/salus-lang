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


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
