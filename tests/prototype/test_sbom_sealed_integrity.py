#!/usr/bin/env python3
"""Tests for Stage 7-B & #482: native CLI delegation in tools/salus_sbom_provenance.py
(CycloneDX 1.5 / SPDX 2.3 SBOM, salus.provenance.v1, SALDIAG3 Argon2id AEAD sealed diag)."""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import salus_sbom_provenance as ssp  # noqa: E402


class SbomSealedIntegrityTests(unittest.TestCase):
    def test_python_wrapper_has_no_custom_xor_or_duplicate_schemas(self) -> None:
        src = (ROOT / "tools/salus_sbom_provenance.py").read_text(encoding="utf-8")
        for forbidden in (
            "_ctr_xor_keystream",
            "_derive_sealed_subkeys",
            "salus-sealed-diag-v2",
            "salus-provenance-v1",
            "import hmac",
            '"bomFormat": "CycloneDX"',
        ):
            self.assertNotIn(forbidden, src)

    def test_reproducible_provenance_sbom_and_integrity_halt(self) -> None:
        salus = ssp.resolve_salus_binary()
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "main.sal"
            src.write_text("module app;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
            a = td_path / "a.bin"
            b = td_path / "b.bin"
            for idx, out in enumerate((a, b)):
                res = subprocess.run(
                    [str(salus), "build", "--release", "-o", str(out), str(src)],
                    env={**os.environ, "SALUS_CACHE_DIR": str(td_path / f"cache-{idx}")},
                    text=True,
                    capture_output=True,
                    check=True,
                )
                self.assertEqual(res.returncode, 0)
            self.assertTrue(ssp.verify_reproducible(a, b))

            cdx = ssp.run_salus_sbom(src, fmt="cyclonedx", salus_path=salus)
            self.assertEqual(cdx["bomFormat"], "CycloneDX")
            self.assertEqual(cdx["specVersion"], "1.5")
            by_name = {c["name"]: c for c in cdx["components"]}
            self.assertIn("salus", by_name)
            self.assertEqual(by_name["monocypher"]["licenses"], [{"expression": "BSD-2-Clause OR CC0-1.0"}])
            self.assertEqual(by_name["libsalus_rt"]["licenses"], [{"expression": "Apache-2.0 WITH LLVM-exception"}])

            spdx = ssp.run_salus_sbom(src, fmt="spdx", salus_path=salus)
            self.assertEqual(spdx["spdxVersion"], "SPDX-2.3")
            self.assertEqual(spdx["dataLicense"], "CC0-1.0")
            self.assertEqual(spdx["SPDXID"], "SPDXRef-DOCUMENT")
            spdx_names = {p["name"] for p in spdx["packages"]}
            self.assertEqual(spdx_names, set(by_name))

            prov = ssp.run_salus_provenance(a, src, salus_path=salus)
            self.assertEqual(prov["schema"], "salus.provenance.v1")
            self.assertEqual(prov["profile"], "release")
            self.assertTrue(prov["reproducible"])
            self.assertEqual(prov["binary_digest"], hashlib.sha256(a.read_bytes()).hexdigest())
            self.assertEqual(ssp.check_deployment_integrity(b, prov, salus_path=salus), "OK")

            # Tampering triggers fail-closed HALT_AND_QUARANTINE (#70)
            b.write_bytes(b.read_bytes() + b"\x00")
            self.assertEqual(ssp.check_deployment_integrity(b, prov, salus_path=salus), "HALT_AND_QUARANTINE")

    def test_sealed_diagnostic_consent_aead_and_retention(self) -> None:
        key = "test-32-byte-sealed-diag-key-000"
        with self.assertRaises(PermissionError):
            ssp.seal_diagnostic(b"trace-data", consent="   ", key=key, retention_days=14, now_unix=1000000)

        env, meta = ssp.seal_diagnostic(b"trace-data", consent="C-01", key=key, retention_days=14, now_unix=1000000)
        env2, _ = ssp.seal_diagnostic(b"trace-data", consent="C-01", key=key, retention_days=14, now_unix=1000000)
        self.assertTrue(env.startswith(b"SALDIAG3"))
        self.assertEqual(meta["schema"], "salus.sealed_diag.v3")
        self.assertEqual(meta["kdf"], {"alg": "argon2id", "m_kib": 19456, "t": 3, "p": 1})
        self.assertNotEqual(env, env2)
        self.assertEqual(ssp.unseal_diagnostic(env, key=key, now_unix=1000000 + 10 * 86400), b"trace-data")

        # Expired retention rejected
        with self.assertRaises(PermissionError):
            ssp.unseal_diagnostic(env, key=key, now_unix=1000000 + 15 * 86400)

        # Wrong key rejected
        with self.assertRaises(ValueError):
            ssp.unseal_diagnostic(env, key="wrong-key", now_unix=1000000 + 10 * 86400)

        # Tampered ciphertext rejected
        tampered = bytearray(env)
        tampered[-1] ^= 0xFF
        with self.assertRaises(ValueError):
            ssp.unseal_diagnostic(bytes(tampered), key=key, now_unix=1000000 + 10 * 86400)


if __name__ == "__main__":
    unittest.main()
