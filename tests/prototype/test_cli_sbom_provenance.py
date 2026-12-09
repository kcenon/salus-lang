"""Tests for #66 (provenance), #67 (CycloneDX SBOM/SOUP), and #70 (deployment integrity verification)."""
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


class TestCliSbomProvenance(unittest.TestCase):
    def test_sbom_provenance_and_verify_binary_policies(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            helper = td / "helper.sal"
            helper.write_text("module helper;\nexport fn val() -> i32 { 7 }\n", encoding="utf-8")
            main_f = td / "main.sal"
            main_f.write_text("module app;\nimport helper;\nfn main() -> i32 { io::println(f\"{helper::val()}\"); 0 }\n", encoding="utf-8")
            proj = td / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            lock = td / "salus.lock"
            self.assertEqual(run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal").returncode, 0)

            bin_path = td / "app_bin"
            r_build = run_salus("build", "--release", "-o", str(bin_path), str(proj))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)

            # #67: Deterministic CycloneDX SBOM including SOUP entries
            r_sbom1 = run_salus("sbom", "--json", str(proj))
            r_sbom2 = run_salus("sbom", "--json", str(proj))
            self.assertEqual(r_sbom1.returncode, 0, r_sbom1.stderr)
            self.assertEqual(r_sbom1.stdout, r_sbom2.stdout)
            sbom = json.loads(r_sbom1.stdout)
            self.assertEqual(sbom["bomFormat"], "CycloneDX")
            self.assertEqual(sbom["specVersion"], "1.5")
            scopes = {c["scope"] for c in sbom["components"]}
            self.assertIn("required", scopes)
            self.assertIn("soup", scopes)

            # #66: Deterministic build provenance linking source, lockfile, and binary
            r_prov1 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj))
            r_prov2 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj))
            self.assertEqual(r_prov1.returncode, 0, r_prov1.stderr)
            self.assertEqual(r_prov1.stdout, r_prov2.stdout)
            prov = json.loads(r_prov1.stdout)
            self.assertTrue(prov["reproducible"])
            self.assertIsNotNone(prov["lockfile_digest"])
            self.assertGreater(prov["binary_size"], 0)
            prov_file = td / "provenance.json"
            prov_file.write_text(r_prov1.stdout, encoding="utf-8")

            # #70: Integrity verification — verified, fail-closed, and degraded
            r_ok = run_salus("verify-binary", "--provenance", str(prov_file), str(bin_path))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(json.loads(r_ok.stdout)["status"], "verified")

            # Tamper binary
            with bin_path.open("ab") as fh:
                fh.write(b"\x00tamper")

            r_fc = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "fail-closed", str(bin_path))
            self.assertEqual(r_fc.returncode, 1)
            self.assertIn("fail-closed", r_fc.stderr)

            r_deg = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "degraded", str(bin_path))
            self.assertEqual(r_deg.returncode, 2)
            self.assertEqual(json.loads(r_deg.stdout)["status"], "degraded")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
