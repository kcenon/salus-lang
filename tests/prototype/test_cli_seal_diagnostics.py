"""Tests for #69 (Monocypher AEAD sealed diagnostics + consent) and #48 (channel PHI isolation)."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import sealed_diag_drill  # noqa: E402

SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestCliSealDiagnostics(unittest.TestCase):
    def test_seal_requires_consent_and_blocks_phi_in_ops_diag_channels(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            clean = td / "ops.log"
            clean.write_text("service=gateway latency_ms=12 status=ok\n", encoding="utf-8")
            leaked = td / "leaked.log"
            leaked.write_text("event=admit PHI:SYN-KIM-1985\n", encoding="utf-8")
            bundle = td / "out.saldiag"

            r_no_consent = run_salus("seal", "--consent", "   ", "--key", "test-key", "-o", str(bundle), str(clean))
            self.assertEqual(r_no_consent.returncode, 1)
            self.assertFalse(bundle.exists())

            r_leak = run_salus("seal", "--consent", "CONSENT-01", "--channel", "ops", "--key", "test-key", "-o", str(bundle), str(leaked))
            self.assertEqual(r_leak.returncode, 1)
            self.assertIn("[E_PHI]", r_leak.stderr)
            self.assertFalse(bundle.exists())

            # Audit channel permits protected records with consent
            r_audit = run_salus("seal", "--consent", "CONSENT-01", "--channel", "audit", "--key", "test-key", "-o", str(bundle), str(leaked))
            self.assertEqual(r_audit.returncode, 0, r_audit.stderr)
            self.assertTrue(bundle.exists())

    def test_seal_unseal_roundtrip_and_tamper_detection(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            diag = td / "diag.txt"
            payload = "crash_sig=0xdeadbeef frame=0 latency_ms=4\n"
            diag.write_text(payload, encoding="utf-8")
            bundle = td / "diag.saldiag"

            r_seal = run_salus(
                "seal", "--consent", "CONSENT-2026-01", "--retention", "14",
                "--channel", "diag", "--key", "k-secret-1", "-o", str(bundle), str(diag),
            )
            self.assertEqual(r_seal.returncode, 0, r_seal.stderr)
            meta = json.loads(r_seal.stdout)
            self.assertEqual(meta["schema"], "salus.sealed_diag.v3")
            self.assertEqual(meta["consent"], "CONSENT-2026-01")
            self.assertEqual(meta["retention_days"], 14)
            self.assertEqual(meta["channel"], "diag")
            self.assertEqual(meta["kdf"], {"alg": "argon2id", "m_kib": 19456, "t": 3, "p": 1})

            # Ciphertext does not contain plaintext or cleartext input_digest oracle, and mode is 0600
            raw_bytes = bundle.read_bytes()
            self.assertTrue(raw_bytes.startswith(b"SALDIAG3"))
            self.assertNotIn(b"crash_sig=0xdeadbeef", raw_bytes)
            self.assertNotIn(b"input_digest", raw_bytes)
            self.assertEqual(bundle.stat().st_mode & 0o777, 0o600)

            r_meta = run_salus("unseal", "--key", "k-secret-1", "--meta-only", str(bundle))
            self.assertEqual(r_meta.returncode, 0, r_meta.stderr)
            self.assertEqual(json.loads(r_meta.stdout)["consent"], "CONSENT-2026-01")

            r_unseal = run_salus("unseal", "--key", "k-secret-1", str(bundle))
            self.assertEqual(r_unseal.returncode, 0, r_unseal.stderr)
            self.assertEqual(r_unseal.stdout, payload)

            # Wrong key rejected
            r_wrong = run_salus("unseal", "--key", "wrong-key", str(bundle))
            self.assertEqual(r_wrong.returncode, 1)
            self.assertIn("authentication failed", r_wrong.stderr)

            # Legacy SALDIAG2 (weak Argon2i) magic rejected fail-closed
            legacy_magic = td / "legacy.saldiag"
            legacy_magic.write_bytes(b"SALDIAG2" + raw_bytes[8:])
            r_legacy = run_salus("unseal", "--key", "k-secret-1", str(legacy_magic))
            self.assertEqual(r_legacy.returncode, 1)
            self.assertIn("invalid sealed diagnostic bundle header", r_legacy.stderr)

            # Tampered authenticated KDF header metadata rejected before decryption output
            tampered_hdr = bytearray(raw_bytes)
            hdr_pos = tampered_hdr.find(b'"m_kib":19456')
            self.assertNotEqual(hdr_pos, -1)
            tampered_hdr[hdr_pos + 8 : hdr_pos + 13] = b"01024"
            hdr_tampered = td / "hdr_tampered.saldiag"
            hdr_tampered.write_bytes(bytes(tampered_hdr))
            r_hdr_tamp = run_salus("unseal", "--key", "k-secret-1", str(hdr_tampered))
            self.assertEqual(r_hdr_tamp.returncode, 1)
            self.assertIn("authentication failed", r_hdr_tamp.stderr)

            # Tampered ciphertext rejected
            tampered = bytearray(raw_bytes)
            tampered[-1] ^= 0xFF
            bundle.write_bytes(bytes(tampered))
            r_tamp = run_salus("unseal", "--key", "k-secret-1", str(bundle))
            self.assertEqual(r_tamp.returncode, 1)
            self.assertIn("authentication failed", r_tamp.stderr)

    def test_seal_ttl_cap_expiry_key_file_and_broad_phi_guard(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            clean = td / "clean.txt"
            clean.write_text("subsystem=dicom_scp status=ok\n", encoding="utf-8")
            key_file = td / "seal.key"
            key_file.write_text("seal-file-secret-2026\n", encoding="utf-8")
            key_file.chmod(0o600)

            # Retention > 90 days rejected fail-closed
            over = td / "over.saldiag"
            r_over = run_salus(
                "seal", "--consent", "C-91", "--retention", "91",
                "--key-file", str(key_file), "-o", str(over), str(clean),
            )
            self.assertEqual(r_over.returncode, 1)
            self.assertIn("[E_SEALED_TTL]", r_over.stderr)
            self.assertFalse(over.exists())

            # Deterministic --now-unix enforces expiration on unseal
            bundle = td / "timed.saldiag"
            r_seal = run_salus(
                "seal", "--consent", "C-14", "--retention", "14", "--now-unix", "1000000",
                "--key-file", str(key_file), "-o", str(bundle), str(clean),
            )
            self.assertEqual(r_seal.returncode, 0, r_seal.stderr)
            r_exp = run_salus(
                "unseal", "--key-file", str(key_file), "--now-unix", str(1000000 + 15 * 86400), str(bundle),
            )
            self.assertEqual(r_exp.returncode, 1)
            self.assertIn("[E_SEALED_EXPIRED]", r_exp.stderr)

            # Lowercase/HL7/RRN PHI markers blocked on diag & ops channels
            for idx, snippet in enumerate(("lowercase phi:abc\n", "patientname=DOE^JANE\n", "PID|1||MRN1\n", "id=9001011234567\n")):
                bad_in = td / f"phi_{idx}.txt"
                bad_out = td / f"phi_{idx}.saldiag"
                bad_in.write_text(snippet, encoding="utf-8")
                r_phi = run_salus(
                    "seal", "--consent", "C-PHI", "--channel", "diag",
                    "--key-file", str(key_file), "-o", str(bad_out), str(bad_in),
                )
                self.assertEqual(r_phi.returncode, 1, f"missed PHI pattern: {snippet!r}")
                self.assertIn("[E_PHI]", r_phi.stderr)
                self.assertFalse(bad_out.exists())


class SealedDiagnosticsFieldDrillTests(unittest.TestCase):
    def test_g4_sealed_diagnostics_field_failure_drill_end_to_end(self) -> None:
        result = sealed_diag_drill.run_field_failure_drill(SALUS)
        self.assertEqual(result["status"], "pass")
        self.assertEqual(result["drill_id"], "G4-SEALED-DRILL-2026-001")
        self.assertTrue(result["salus_cli_verified"])
        self.assertTrue(result["consent_denied_without_approval"])
        self.assertTrue(result["phi_blocked_on_ops_and_diag"])
        self.assertTrue(result["audit_channel_permitted_with_consent"])
        self.assertTrue(result["ciphertext_hides_plaintext"])
        self.assertTrue(result["recovery_exact_match"])
        self.assertTrue(result["wrong_key_rejected"])
        self.assertTrue(result["tamper_rejected"])
        self.assertTrue(result["retention_ttl_enforced"])
        self.assertTrue(result["audit_chain_valid"])
        self.assertEqual(result["audit_events"], 6)

    def test_soup_inventory_and_g4_drill_record_present(self) -> None:
        soup_en = (ROOT / "spec/soup-inventory.md").read_text(encoding="utf-8")
        soup_ko = (ROOT / "spec/soup-inventory.ko.md").read_text(encoding="utf-8")
        g4_doc = (ROOT / "docs/prereg/g4-decision-package.md").read_text(encoding="utf-8")
        for needle in ("Monocypher", "PicoSHA2", "OpenSSL", "SQLite", "kcenon.lock.json", "tools/sealed_diag_drill.py"):
            self.assertIn(needle, soup_en)
            self.assertIn(needle, soup_ko)
        self.assertIn("G4-SEALED-DRILL-2026-001", g4_doc)
        self.assertIn("[x] G4", g4_doc)


if __name__ == "__main__":
    argv = [sys.argv[0], *(a for a in sys.argv[1:] if a.startswith("-"))]
    unittest.main(argv=argv)
