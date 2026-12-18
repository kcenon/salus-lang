#!/usr/bin/env python3
"""Tests for Stage 5-C: #44 (TLS/mTLS/timeout), #48 (separated audit channels), #104 (plaintext/PHI)."""

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import net_audit_policy as nap  # noqa: E402


class NetAuditPlaintextTests(unittest.TestCase):
    def test_tls_mtls_and_mandatory_timeout(self):
        self.assertEqual(nap.validate_net_config(nap.TlsConfig()), [])
        self.assertEqual(nap.validate_net_config(nap.TlsConfig(min_version="TLSv1.2")), [])

        bad_ver = nap.validate_net_config(nap.TlsConfig(min_version="TLSv1.0"))
        self.assertTrue(any("E_TLS_VERSION" in e for e in bad_ver))

        bad_to = nap.validate_net_config(nap.TlsConfig(connect_timeout_ms=0))
        self.assertTrue(any("E_NET_TIMEOUT" in e for e in bad_to))

        bad_phi_plain = nap.validate_net_config(
            nap.TlsConfig(allow_plaintext_rc="RC-NET-01", carries_phi=True, phi_plaintext_policy=None)
        )
        self.assertTrue(any("E_PHI_PLAINTEXT" in e for e in bad_phi_plain))

        bad_no_mtls = nap.validate_net_config(nap.TlsConfig(require_mtls=False))
        self.assertTrue(any("E_TLS_MTLS" in e for e in bad_no_mtls))
        self.assertEqual(nap.validate_net_config(nap.TlsConfig(require_mtls=False, allow_no_mtls_rc="RC-TLS-01")), [])

        bad_ws_policy = nap.validate_net_config(
            nap.TlsConfig(allow_plaintext_rc="RC-NET-01", carries_phi=True, phi_plaintext_policy="   ")
        )
        self.assertTrue(any("E_PHI_PLAINTEXT" in e for e in bad_ws_policy))

        bad_nl_rc = nap.validate_net_config(nap.TlsConfig(allow_plaintext_rc="RC-NET-01\n"))
        self.assertTrue(any("E_PLAINTEXT_RC" in e for e in bad_nl_rc))

    def test_separated_audit_hash_chain_and_tamper_detection(self):
        bus = nap.SeparatedTelemetryBus()
        bus.audit.append("svc-a01", "REGISTER_PATIENT", "PAT-001")
        bus.audit.append("svc-a01", "EMIT_ACK", "MSG-100")
        bus.security.append("auth", "MTLS_HANDSHAKE_OK", "peer-ris")
        self.assertTrue(bus.audit.verify_integrity())
        self.assertTrue(bus.security.verify_integrity())
        self.assertEqual(len(bus.audit.records), 2)
        self.assertEqual(len(bus.security.records), 1)

        # Tampering with audit record breaks hash chain
        bus.audit.records[0]["target_id"] = "PAT-999"
        self.assertFalse(bus.audit.verify_integrity())

        # Raw PHI payload refused on audit channel (both explicit param and inline field)
        with self.assertRaises(ValueError):
            bus.audit.append("svc", "LOG", "PAT-001", raw_phi="Kim Younghee")
        with self.assertRaises(ValueError):
            bus.audit.append("svc", "LOG", "PatientName=Kim^Younghee")

        # Full rewrite or tail truncation detected by HMAC & expected seq check
        bus.audit.records.clear()
        self.assertFalse(bus.audit.verify_integrity())

    def test_static_plaintext_and_phi_policy_checker(self):
        bad_src = 'fn send() {\n    net::connect_plaintext("10.0.0.5:2575", phi_patient);\n}\n'
        errs = nap.check_plaintext_source(bad_src)
        self.assertEqual(len(errs), 2)
        self.assertTrue(any("[E_PROFILE]" in e for e in errs))
        self.assertTrue(any("[E_PHI]" in e for e in errs))

        # Comment-wrapped attribute & spacing/multiline bypasses must be caught
        bypass_src = (
            '// #[allow_plaintext(rc = "RC-FAKE")]\n'
            '/* #[phi_plaintext_policy("ok")] */\n'
            'fn send() {\n'
            '    net :: connect_plaintext(\n'
            '        "10.0.0.5:2575",\n'
            '        Phi<str>::reveal\n'
            '    );\n'
            '}\n'
        )
        bypass_errs = nap.check_plaintext_source(bypass_src)
        self.assertEqual(len(bypass_errs), 2, bypass_errs)

        ok_src = (
            '#[allow_plaintext(rc = "RC-NET-01")]\n'
            '#[phi_plaintext_policy("isolated-hospital-vlan-ipsec")]\n'
            'fn send() {\n'
            '    net::connect_plaintext("10.0.0.5:2575", phi_patient);\n'
            '}\n'
        )
        self.assertEqual(nap.check_plaintext_source(ok_src), [])


if __name__ == "__main__":
    unittest.main()
