"""Tests for #68 (`salus coverage-matrix` MIR decision coverage) and #27 (`salus evidence` release-only packager)."""
from __future__ import annotations

import hashlib
import json
import os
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
            self.assertEqual(manifest["binary_digest"], hashlib.sha256(bin_path.read_bytes()).hexdigest())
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

    def test_evidence_matches_only_a_fresh_host_release(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "main.sal"
            src.write_text('module app;\nfn main() { io::println("one"); }\n', encoding="utf-8")
            artifact = root / "app"
            out = root / "evidence"
            manifest = out / "manifest.json"

            def build(*flags):
                r = subprocess.run([str(SALUS), "build", *flags, "-o", str(artifact), str(src)],
                                   env={**os.environ, "SALUS_CACHE_DIR": str(root / "separate-cache")},
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)

            def refuse():
                r = run_salus("evidence", "--binary", str(artifact), "--safety-class", "B", "-o", str(out), str(src))
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertIn("does not match", r.stderr)
                self.assertFalse(manifest.exists())

            artifact.write_bytes(b"fixture")
            refuse()
            for flags in ((), ("--trace-mir",)):
                build(*flags)
                refuse()
            build("--release")
            release = artifact.read_bytes()
            artifact.write_bytes(release[:-1] + bytes([release[-1] ^ 1]))
            refuse()
            artifact.write_bytes(release)
            src.write_text('module app;\nfn main() { io::println("two"); }\n', encoding="utf-8")
            refuse()

    def test_evidence_refuses_aliases_and_unavailable_rebuilds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "main.sal"
            src.write_text("module app;\nfn main() {}\n", encoding="utf-8")
            artifact = root / "app"
            built = run_salus("build", "--release", "-o", str(artifact), str(src))
            self.assertEqual(built.returncode, 0, built.stderr)
            release = artifact.read_bytes()
            manifest = root / "manifest.json"
            args = ["evidence", "--binary", str(artifact), "--safety-class", "B", "-o", str(root), str(src)]
            failure_env = {**os.environ, "SALUS_CLANGXX": str(root / "missing-compiler")}
            failed = subprocess.run([str(SALUS), *args], env=failure_env, capture_output=True, text=True)
            self.assertEqual(failed.returncode, 2, failed.stderr)
            self.assertIn("cannot verify", failed.stderr)
            self.assertFalse(manifest.exists())
            project = root / "other.salproj"
            project.write_text('entry "main.sal";\nruntime_backend "kcenon";\n', encoding="utf-8")
            missing_prefix = run_salus(
                "evidence", "--binary", str(artifact), "--safety-class", "B",
                "--backend", "kcenon", "--kcenon-prefix", str(root / "no-such-prefix"),
                "-o", str(root), str(project),
            )
            self.assertEqual(missing_prefix.returncode, 2, missing_prefix.stderr)
            self.assertIn("kcenon host --release", missing_prefix.stderr)
            self.assertFalse(manifest.exists())
            other = root / "untouched"
            other.write_text("original", encoding="utf-8")
            manifest.symlink_to(other)
            self.assertEqual(run_salus(*args).returncode, 2)
            self.assertEqual(other.read_text(encoding="utf-8"), "original")
            manifest.unlink()
            os.link(artifact, manifest)
            self.assertEqual(run_salus(*args).returncode, 2)
            self.assertEqual(manifest.read_bytes(), release)
            self.assertEqual(artifact.read_bytes(), release)

            kcenon_build_dir = ROOT / ".salus-build" / "kcenon-build"
            if (kcenon_build_dir / "libsalus_rt_kcenon_pool.a").is_file():
                k_bin = root / "k_app"
                r_kb = run_salus("build", "--release", "--backend", "kcenon", "--kcenon-prefix", str(kcenon_build_dir), "-o", str(k_bin), str(project))
                self.assertEqual(r_kb.returncode, 0, r_kb.stderr)
                k_out = root / "ev_k_ok"
                r_kev = run_salus("evidence", "--binary", str(k_bin), "--safety-class", "B", "--kcenon-prefix", str(kcenon_build_dir), "-o", str(k_out), str(project))
                self.assertEqual(r_kev.returncode, 0, r_kev.stderr)
                km = json.loads((k_out / "manifest.json").read_text(encoding="utf-8"))
                self.assertEqual(km["runtime_backend"], "kcenon")
                self.assertEqual(len(km["kcenon_lock_digest"]), 64)

    def test_mir_digest_and_live_coverage_matrix_verification(self) -> None:
        base_src = """module clinic.verify;
fn id<T>(x: T) -> T { x }
#[req("REQ-PASS")]
fn check_val(x: i32) -> i32 { if x > 10 { 1 } else { 0 } }
#[req("REQ-FAIL")]
fn check_fail(x: i32) -> i32 { x + 1 }
#[req("REQ-NZ")]
fn check_nz(x: i32) -> i32 { x + 2 }
#[test]
#[verifies("REQ-PASS")]
fn test_ok() { assert(id(check_val(11)) == 1); }
#[test]
#[verifies("REQ-FAIL")]
fn test_fail() { assert(check_fail(1) == 999); }
#[test]
#[verifies("REQ-NZ")]
fn test_nonzero() -> i32 { let _ = check_nz(1); 1 }
fn main() -> i32 { 0 }
"""
        mutated_const_src = base_src.replace("x > 10", "x > 20")
        lib_src = """module clinic.lib_only;
#[req("REQ-L1")]
export fn classify(x: i32) -> i32 { if x > 0 { 1 } else { 0 } }
#[test]
#[verifies("REQ-L1")]
fn test_lib() { assert(classify(5) == 1); }
"""
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            f1 = p / "base.sal"
            f2 = p / "mutated.sal"
            flib = p / "lib.sal"
            f1.write_text(base_src, encoding="utf-8")
            f2.write_text(mutated_const_src, encoding="utf-8")
            flib.write_text(lib_src, encoding="utf-8")

            r1 = run_salus("coverage-matrix", "--json", str(f1))
            r2 = run_salus("coverage-matrix", "--json", str(f2))
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            m1 = json.loads(r1.stdout)
            m2 = json.loads(r2.stdout)
            self.assertNotEqual(m1["mir_digest"], m2["mir_digest"])
            by_fn = {fn["name"]: fn for fn in m1["functions"]}
            self.assertGreaterEqual(by_fn["check_val"]["mir_decision_points"], 1)
            self.assertTrue(by_fn["check_val"]["requirements"][0]["verified"])
            self.assertFalse(by_fn["check_fail"]["requirements"][0]["verified"])
            self.assertFalse(by_fn["check_nz"]["requirements"][0]["verified"])

            rlib = run_salus("coverage-matrix", "--library", "--json", str(flib))
            self.assertEqual(rlib.returncode, 0, rlib.stderr)
            mlib = json.loads(rlib.stdout)
            lby = {fn["name"]: fn for fn in mlib["functions"]}
            self.assertGreaterEqual(lby["classify"]["mir_decision_points"], 1)
            self.assertTrue(lby["classify"]["requirements"][0]["verified"])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
