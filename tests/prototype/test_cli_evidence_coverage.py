"""Tests for #68 (`salus coverage-matrix` MIR decision coverage) and #27 (`salus evidence` release-only packager)."""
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


class TestCliEvidenceCoverage(unittest.TestCase):
    def test_coverage_matrix_links_requirements_controls_and_mir_decisions(self) -> None:
        src = """module clinic.dosing;

#[req("REQ-DOSE-01")]
#[risk_control("RC-010", hazard = "H-01")]
fn clamp_dose(x: i32) -> i32 {
    if x < 0 { 0 } else if x > 100 { 100 } else { x }
}

#[test]
#[verifies("REQ-DOSE-01", "RC-010")]
fn test_clamp() {
    assert(clamp_dose(-5) == 0);
    assert(clamp_dose(150) == 100);
}

fn main() -> i32 {
    let d = clamp_dose(50);
    io::println(f"{d}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")

            r = run_salus("coverage-matrix", "--json", str(f))
            self.assertEqual(r.returncode, 0, r.stderr)
            mat = json.loads(r.stdout)
            self.assertEqual(mat["schema"], "salus.coverage_matrix.v1")
            self.assertGreaterEqual(mat["total_decision_points"], 2)
            self.assertEqual(mat["verified_count"], 2)
            by_name = {fn["name"]: fn for fn in mat["functions"]}
            clamp = by_name["clamp_dose"]
            self.assertGreaterEqual(clamp["mir_decision_points"], 2)
            self.assertTrue(clamp["requirements"][0]["verified"])
            self.assertTrue(clamp["risk_controls"][0]["verified"])

    def test_evidence_packager_enforces_safety_class_and_creates_manifest(self) -> None:
        src = """module clinic.sample_b;

fn main() -> i32 {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN")]
    let port: i32 = 2576;
    if port > 0 { io::println(f"{port}"); }
    0
}
"""
        src_no_reason = """module clinic.sample_bad_b;

fn main() -> i32 {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;
    io::println(f"{port}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")
            bin_path = td / "app_release"
            self.assertEqual(run_salus("build", "--release", "-o", str(bin_path), str(f)).returncode, 0)

            out_dir = td / "evidence_pkg"
            r_ev = run_salus("evidence", "--binary", str(bin_path), "--safety-class", "B", "-o", str(out_dir), str(f))
            self.assertEqual(r_ev.returncode, 0, r_ev.stderr)
            manifest = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest["release_only"])
            self.assertEqual(manifest["safety_class"], "B")
            self.assertEqual(manifest["plaintext_allows"], 1)
            self.assertGreaterEqual(manifest["mir_decision_points"], 1)
            self.assertEqual(len(manifest["bundle_digest"]), 64)

            # Class B failure blocks evidence generation
            f_bad = td / "bad.sal"
            f_bad.write_text(src_no_reason, encoding="utf-8")
            bad_dir = td / "bad_evidence"
            r_bad = run_salus("evidence", "--binary", str(bin_path), "--safety-class", "B", "-o", str(bad_dir), str(f_bad))
            self.assertEqual(r_bad.returncode, 1)
            self.assertFalse((bad_dir / "manifest.json").exists())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
