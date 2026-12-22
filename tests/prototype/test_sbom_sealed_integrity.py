#!/usr/bin/env python3
"""Tests for #530 & #482: native CLI SBOM, provenance, verify-binary, and sealed diagnostics
(CycloneDX 1.5 / SPDX 2.3 SBOM, salus.provenance.v1, SALDIAG3 Argon2id AEAD sealed diag)."""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus")).resolve()


def _run_salus(*args: str, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )


class SbomSealedIntegrityTests(unittest.TestCase):
    def test_retired_python_wrapper_is_removed(self) -> None:
        self.assertFalse((ROOT / "tools/salus_sbom_provenance.py").exists())

    def test_reproducible_provenance_sbom_and_integrity_halt(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "main.sal"
            src.write_text("module app;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
            a = td_path / "a.bin"
            b = td_path / "b.bin"
            for idx, out in enumerate((a, b)):
                res = _run_salus(
                    "build", "--release", "-o", str(out), str(src),
                    env={**os.environ, "SALUS_CACHE_DIR": str(td_path / f"cache-{idx}")},
                )
                self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(a.read_bytes(), b.read_bytes())

            r_cdx = _run_salus("sbom", "--json", "--format", "cyclonedx", str(src))
            self.assertEqual(r_cdx.returncode, 0, r_cdx.stderr)
            cdx = json.loads(r_cdx.stdout)
            self.assertEqual(cdx["bomFormat"], "CycloneDX")
            self.assertEqual(cdx["specVersion"], "1.5")
            self.assertRegex(
                cdx.get("serialNumber", ""),
                r"^urn:uuid:[0-9a-f]{8}-[0-9a-f]{4}-5[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$",
            )
            for comp in cdx["components"]:
                for lic_entry in comp.get("licenses", []):
                    self.assertNotEqual(lic_entry.get("license", {}).get("id"), "NOASSERTION")
            by_name = {c["name"]: c for c in cdx["components"]}
            self.assertIn("salus", by_name)
            self.assertEqual(by_name["monocypher"]["licenses"], [{"expression": "BSD-2-Clause OR CC0-1.0"}])
            self.assertEqual(by_name["libsalus_rt"]["licenses"], [{"expression": "Apache-2.0 WITH LLVM-exception"}])

            r_spdx = _run_salus("sbom", "--json", "--format", "spdx", str(src))
            self.assertEqual(r_spdx.returncode, 0, r_spdx.stderr)
            spdx = json.loads(r_spdx.stdout)
            self.assertEqual(spdx["spdxVersion"], "SPDX-2.3")
            self.assertEqual(spdx["dataLicense"], "CC0-1.0")
            self.assertEqual(spdx["SPDXID"], "SPDXRef-DOCUMENT")
            spdx_names = {p["name"] for p in spdx["packages"]}
            self.assertEqual(spdx_names, set(by_name))

            r_prov = _run_salus("provenance", "-b", str(a), "--json", str(src))
            self.assertEqual(r_prov.returncode, 0, r_prov.stderr)
            prov = json.loads(r_prov.stdout)
            self.assertEqual(prov["schema"], "salus.provenance.v1")
            self.assertEqual(prov["profile"], "release")
            self.assertTrue(prov["reproducible"])
            self.assertEqual(prov["binary_digest"], hashlib.sha256(a.read_bytes()).hexdigest())
            prov_file = td_path / "app.prov.json"
            prov_file.write_text(r_prov.stdout, encoding="utf-8")

            r_ok = _run_salus("verify-binary", "--provenance", str(prov_file), str(b))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(json.loads(r_ok.stdout)["status"], "verified")

            # Tampering triggers fail-closed nonzero exit (#70)
            b.write_bytes(b.read_bytes() + b"\x00")
            r_tamper = _run_salus("verify-binary", "--provenance", str(prov_file), str(b))
            self.assertEqual(r_tamper.returncode, 1)

    def test_sealed_diagnostic_consent_aead_and_retention(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            raw = td_path / "diag.log"
            raw.write_text("trace-data", encoding="utf-8")
            key_file = td_path / "seal.key"
            key_file.write_text("test-32-byte-sealed-diag-key-000\n", encoding="utf-8")
            key_file.chmod(0o600)
            wrong_key_file = td_path / "wrong.key"
            wrong_key_file.write_text("wrong-key\n", encoding="utf-8")
            wrong_key_file.chmod(0o600)

            denied = td_path / "denied.saldiag"
            r_denied = _run_salus(
                "seal", "--consent", "   ", "--key-file", str(key_file),
                "--retention", "14", "--now-unix", "1000000", "-o", str(denied), str(raw),
            )
            self.assertEqual(r_denied.returncode, 1)
            self.assertFalse(denied.exists())

            b1 = td_path / "b1.saldiag"
            b2 = td_path / "b2.saldiag"
            r_s1 = _run_salus(
                "seal", "--consent", "C-01", "--key-file", str(key_file),
                "--retention", "14", "--now-unix", "1000000", "-o", str(b1), str(raw),
            )
            r_s2 = _run_salus(
                "seal", "--consent", "C-01", "--key-file", str(key_file),
                "--retention", "14", "--now-unix", "1000000", "-o", str(b2), str(raw),
            )
            self.assertEqual(r_s1.returncode, 0, r_s1.stderr)
            self.assertEqual(r_s2.returncode, 0, r_s2.stderr)
            meta = json.loads(r_s1.stdout)
            env = b1.read_bytes()
            env2 = b2.read_bytes()
            self.assertTrue(env.startswith(b"SALDIAG3"))
            self.assertEqual(meta["schema"], "salus.sealed_diag.v3")
            self.assertEqual(meta["kdf"], {"alg": "argon2id", "m_kib": 19456, "t": 3, "p": 1})
            self.assertNotEqual(env, env2)

            r_open = _run_salus(
                "unseal", "--key-file", str(key_file), "--now-unix", str(1000000 + 10 * 86400), str(b1),
            )
            self.assertEqual(r_open.returncode, 0, r_open.stderr)
            self.assertEqual(r_open.stdout, "trace-data")

            # Expired retention rejected
            r_exp = _run_salus(
                "unseal", "--key-file", str(key_file), "--now-unix", str(1000000 + 15 * 86400), str(b1),
            )
            self.assertEqual(r_exp.returncode, 1)
            self.assertIn("E_SEALED_EXPIRED", r_exp.stderr)

            # Wrong key rejected
            r_wrong = _run_salus(
                "unseal", "--key-file", str(wrong_key_file), "--now-unix", str(1000000 + 10 * 86400), str(b1),
            )
            self.assertEqual(r_wrong.returncode, 1)

            # Tampered ciphertext rejected
            tampered = td_path / "tampered.saldiag"
            buf = bytearray(env)
            buf[-1] ^= 0xFF
            tampered.write_bytes(bytes(buf))
            r_tampered = _run_salus(
                "unseal", "--key-file", str(key_file), "--now-unix", str(1000000 + 10 * 86400), str(tampered),
            )
            self.assertEqual(r_tampered.returncode, 1)


if __name__ == "__main__":
    unittest.main()
