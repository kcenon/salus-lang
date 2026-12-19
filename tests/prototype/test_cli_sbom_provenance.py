"""Tests for #66 (provenance), #67 (CycloneDX SBOM/SOUP), and #70 (deployment integrity verification)."""
from __future__ import annotations

import hashlib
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
    def test_verify_binary_requires_one_top_level_digest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            binary, prov = Path(tmp) / "sample", Path(tmp) / "record.json"
            binary.write_bytes(b"synthetic sample")
            digest = hashlib.sha256(binary.read_bytes()).hexdigest()
            field = f'"binary_digest":"{digest}"'
            for text in ('{"other":{' + field + '}}', '{' + field + ',' + field + '}',
                         '{' + field + '} trailing', '{"binary_digest":"abc"}', '{"binary_digest":1}'):
                with self.subTest(text=text):
                    prov.write_text(text, encoding="utf-8")
                    result = run_salus("verify-binary", "--provenance", str(prov), str(binary))
                    self.assertEqual((result.returncode, result.stdout), (2, ""))
            prov.write_text(json.dumps({"binary_digest": digest}, indent=2), encoding="utf-8")
            bad_missing = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual((bad_missing.returncode, bad_missing.stdout), (2, ""))

            prov.write_text(json.dumps({
                "schema": "salus.provenance.v1",
                "profile": "release",
                "reproducible": False,
                "host_release_comparison": "mismatch",
                "binary_digest": digest,
            }, indent=2), encoding="utf-8")
            bad_repro = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual(bad_repro.returncode, 1)

            prov.write_text(json.dumps({
                "schema": "salus.provenance.v1",
                "profile": "release",
                "reproducible": True,
                "host_release_comparison": "match",
                "binary_digest": digest,
            }, indent=2), encoding="utf-8")
            result = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["status"], "verified")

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

            # #67: Deterministic CycloneDX 1.5 SBOM including valid SOUP scope, SPDX license & EOL metadata
            r_sbom1 = run_salus("sbom", "--json", str(proj))
            r_sbom2 = run_salus("sbom", "--json", str(proj))
            self.assertEqual(r_sbom1.returncode, 0, r_sbom1.stderr)
            self.assertEqual(r_sbom1.stdout, r_sbom2.stdout)
            sbom = json.loads(r_sbom1.stdout)
            self.assertEqual(sbom["bomFormat"], "CycloneDX")
            self.assertEqual(sbom["specVersion"], "1.5")
            scopes = {c["scope"] for c in sbom["components"]}
            self.assertTrue(scopes.issubset({"required", "optional", "excluded"}))
            self.assertIn("required", scopes)
            by_name = {c["name"]: c for c in sbom["components"]}
            for req_soup in ("monocypher", "picosha2", "libsalus_rt", "helper"):
                self.assertIn(req_soup, by_name)
                props = {p["name"]: p["value"] for p in by_name[req_soup].get("properties", [])}
                self.assertIn(props.get("salus:component_class"), ("soup", "runtime"))
                self.assertEqual(props.get("salus:support_status"), "supported")
                self.assertRegex(props.get("salus:eol_date", ""), r"^\d{4}-\d{2}-\d{2}$")
                self.assertTrue(by_name[req_soup].get("licenses"))
            self.assertEqual(
                by_name["libsalus_rt"]["licenses"],
                [{"expression": "Apache-2.0 WITH LLVM-exception"}],
            )
            lock_json = ROOT / "runtime/adapters/kcenon.lock.json"
            r_sbom_k = run_salus("sbom", "--json", "--kcenon-lock", str(lock_json), str(proj))
            self.assertEqual(r_sbom_k.returncode, 0, r_sbom_k.stderr)
            k_by_name = {c["name"]: c for c in json.loads(r_sbom_k.stdout)["components"]}
            k_names = [n for n in k_by_name if n.startswith("kcenon/")]
            self.assertEqual(len(k_names), 9)
            for k_name in k_names:
                self.assertEqual(
                    k_by_name[k_name]["licenses"],
                    [{"expression": "Apache-2.0 WITH LLVM-exception"}],
                )
            sources = {"main.sal": main_f, "helper.sal": helper, "helper": helper}
            for name, src_path in sources.items():
                digest = hashlib.sha256(src_path.read_bytes()).hexdigest()
                self.assertEqual(by_name[name]["hashes"], [{"alg": "SHA-256", "content": digest}])

            # #66: Deterministic build provenance linking source, lockfile, and binary
            r_prov1 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj))
            r_prov2 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj))
            self.assertEqual(r_prov1.returncode, 0, r_prov1.stderr)
            self.assertEqual(r_prov1.stdout, r_prov2.stdout)
            prov = json.loads(r_prov1.stdout)
            self.assertTrue(prov["reproducible"])
            self.assertEqual(prov["profile"], "release")
            self.assertEqual(prov["host_release_comparison"], "match")
            self.assertEqual(prov["binary_digest"], hashlib.sha256(bin_path.read_bytes()).hexdigest())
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

            changed = run_salus("provenance", "-b", str(bin_path), "--json", str(proj))
            self.assertEqual(changed.returncode, 0, changed.stderr)
            self.assertFalse(json.loads(changed.stdout)["reproducible"])
            self.assertIsNone(json.loads(changed.stdout)["profile"])
            self.assertEqual(json.loads(changed.stdout)["host_release_comparison"], "mismatch")

            r_fc = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "fail-closed", str(bin_path))
            self.assertEqual(r_fc.returncode, 1)
            self.assertIn("fail-closed", r_fc.stderr)

            r_deg = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "degraded", str(bin_path))
            self.assertEqual(r_deg.returncode, 2)
            self.assertEqual(json.loads(r_deg.stdout)["status"], "degraded")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
