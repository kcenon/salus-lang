"""Tests for #54 (`salus lint` CLI rules) and #65 (`--safety-class A|B|C` compiler enforcement)."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestCliLintAndSafetyClass(unittest.TestCase):
    def test_lint_detects_all_medical_rules_with_locations(self) -> None:
        src = """module clinic.lint_cases;

fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;

    let v: i32 = #[safety("bounded arithmetic")] unsafe { port + 1 };

    let a: f64 = 1.0;
    let b: f64 = 1.0;
    let eq: bool = a == b;

    let name: Phi<str> = Phi::new("SYN-PATIENT");
    io::println(name.reveal("debug"));
    io::println(f"{v}:{eq}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_json = run_salus("lint", "--json", str(f))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            warnings = json.loads(r_json.stdout)["warnings"]
            codes = {w["code"]: w for w in warnings}
            self.assertIn("W_MED_PLAINTEXT_NO_REASON", codes)
            self.assertIn("W_MED_UNSAFE_BLOCK", codes)
            self.assertIn("W_MED_FLOAT_EQ", codes)
            self.assertIn("W_MED_PHI_REVEAL_TO_OUTPUT", codes)
            for w in warnings:
                self.assertGreater(w["line"], 0)
                self.assertGreater(w["column"], 0)
                self.assertTrue(w["file"].endswith("main.sal"))
                self.assertTrue(bool(w["fix"]))

            r_deny = run_salus("lint", "--deny-warnings", str(f))
            self.assertEqual(r_deny.returncode, 1)
            self.assertIn("[W_MED_FLOAT_EQ]", r_deny.stdout)
            self.assertIn("[W_MED_PHI_REVEAL_TO_OUTPUT]", r_deny.stdout)

    def test_lint_clean_program_passes_zero_warnings(self) -> None:
        src = """module clinic.clean;

fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN LAB-03")]
    let port: i32 = 2576;

    let a: f64 = 1.0;
    let b: f64 = 1.0;
    let close: bool = (a - b) < 0.001;
    let name: Phi<str> = Phi::new("SYN-PATIENT");
    let _revealed: str = name.reveal("chart-view");
    io::println(f"{port}:{close}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("lint", "--deny-warnings", "--json", str(f))
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(json.loads(r.stdout)["warnings"], [])

    def test_lint_distinguishes_compiler_error_from_warning(self) -> None:
        src = "module clinic.err;\nfn main() { let x: i32 = \"wrong\"; }\n"
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("lint", str(f))
            self.assertEqual(r.returncode, 1)
            self.assertIn("[E_TYPE]", r.stderr)
            self.assertEqual(r.stdout, "")

    def test_safety_class_profiles_on_check_build_and_audit(self) -> None:
        src_no_reason = """module clinic.class_b;
fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;
    io::println(f"{port}");
}
"""
        src_with_reason = """module clinic.class_bc;
fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN")]
    let port: i32 = 2576;
    io::println(f"{port}");
}
"""
        src_unsafe = """module clinic.class_c_unsafe;
fn main() {
    let x: i32 = #[safety("checked")] unsafe { 7 };
    io::println(f"{x}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            f1 = Path(td) / "no_reason.sal"
            f1.write_text(src_no_reason, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "A", str(f1)).returncode, 0)
            r_b = run_salus("check", "--safety-class", "B", str(f1))
            self.assertEqual(r_b.returncode, 1)
            self.assertIn("[E_TYPE]", r_b.stderr)
            self.assertIn("Class B", r_b.stderr)

            f2 = Path(td) / "with_reason.sal"
            f2.write_text(src_with_reason, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "B", str(f2)).returncode, 0)
            r_c = run_salus("check", "--safety-class", "C", str(f2))
            self.assertEqual(r_c.returncode, 1)
            self.assertIn("[E_PHI]", r_c.stderr)
            self.assertIn("Class C", r_c.stderr)

            r_audit_c = run_salus("audit", "--safety-class", "C", str(f2))
            self.assertEqual(r_audit_c.returncode, 1)
            self.assertIn("CL-49", r_audit_c.stderr)

            f3 = Path(td) / "unsafe.sal"
            f3.write_text(src_unsafe, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "B", str(f3)).returncode, 0)
            out_bin = Path(td) / "blocked_app"
            r_build_c = run_salus("build", "--safety-class", "C", "-o", str(out_bin), str(f3))
            self.assertEqual(r_build_c.returncode, 1)
            self.assertIn("Class C", r_build_c.stderr)
            self.assertFalse(out_bin.exists())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
