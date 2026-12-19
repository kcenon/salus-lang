#!/usr/bin/env python3
"""Tests for Stage 7-B: #66 (repro provenance), #67 (CycloneDX SBOM/SOUP), #69 (sealed diag), #70 (integrity)."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import salus_sbom_provenance as ssp  # noqa: E402


class SbomSealedIntegrityTests(unittest.TestCase):
    def test_reproducible_provenance_and_integrity_halt(self):
        with tempfile.TemporaryDirectory() as td:
            a = Path(td) / "a.bin"
            b = Path(td) / "b.bin"
            a.write_bytes(b"ELF_RELEASE_BINARY_V1")
            b.write_bytes(b"ELF_RELEASE_BINARY_V1")
            self.assertTrue(ssp.verify_reproducible(a, b))

            prov = ssp.generate_provenance(a, "75098fd", "clang-18", 1733529600)
            self.assertEqual(ssp.check_deployment_integrity(a, prov["sha256"]), "OK")

            # Tampering triggers fail-closed HALT_AND_QUARANTINE (#70)
            a.write_bytes(b"ELF_RELEASE_BINARY_V1_TAMPERED")
            self.assertEqual(ssp.check_deployment_integrity(a, prov["sha256"]), "HALT_AND_QUARANTINE")

    def test_sbom_includes_soup_support_and_eol(self):
        comp_simple = ssp.SoupComponent("rustls", "0.23.12", "Apache-2.0", "supported", "2028-12-31", "a" * 64)
        comp_expr = ssp.SoupComponent(
            "kcenon/common_system",
            "main",
            "Apache-2.0 WITH LLVM-exception",
            "supported",
            "2028-12-31",
            "b" * 64,
        )
        sbom = ssp.generate_sbom("salus-gateway", "1.0.0", [comp_simple, comp_expr])
        self.assertEqual(sbom["bomFormat"], "CycloneDX")
        self.assertEqual(sbom["specVersion"], "1.5")
        self.assertEqual(sbom["components"][0]["licenses"], [{"license": {"id": "Apache-2.0"}}])
        self.assertEqual(sbom["components"][1]["licenses"], [{"expression": "Apache-2.0 WITH LLVM-exception"}])
        props = {p["name"]: p["value"] for p in sbom["components"][0]["properties"]}
        self.assertEqual(props["salus:support_status"], "supported")
        self.assertEqual(props["salus:eol_date"], "2028-12-31")

    def test_sealed_diagnostic_consent_mac_and_retention(self):
        key = b"test-32-byte-sealed-diag-key-000"
        with self.assertRaises(PermissionError):
            ssp.create_sealed_diagnostic(b"trace-data", user_consent=False, key=key, retention_days=14, created_day=100)

        env = ssp.create_sealed_diagnostic(b"trace-data", user_consent=True, key=key, retention_days=14, created_day=100)
        env2 = ssp.create_sealed_diagnostic(b"trace-data", user_consent=True, key=key, retention_days=14, created_day=100)
        self.assertNotEqual(env["nonce_hex"], env2["nonce_hex"])
        self.assertNotEqual(env["ciphertext_hex"], env2["ciphertext_hex"])
        self.assertEqual(ssp.open_sealed_diagnostic(env, key, current_day=110), b"trace-data")

        # Expired retention rejected
        with self.assertRaises(PermissionError):
            ssp.open_sealed_diagnostic(env, key, current_day=115)

        # Tampered expires_day rejected as MAC failure BEFORE expiry check
        tampered_ttl = dict(env, expires_day=999999)
        with self.assertRaises(ValueError):
            ssp.open_sealed_diagnostic(tampered_ttl, key, current_day=110)

        # Tampered ciphertext rejected
        bad_env = dict(env, ciphertext_hex="00" * 10)
        with self.assertRaises(ValueError):
            ssp.open_sealed_diagnostic(bad_env, key, current_day=110)


if __name__ == "__main__":
    unittest.main()
