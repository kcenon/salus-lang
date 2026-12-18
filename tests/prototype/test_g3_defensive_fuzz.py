#!/usr/bin/env python3
"""G3 defensive input validation, deterministic fuzzing, and TLS/SOUP boundary tests (#57)."""

from __future__ import annotations

import argparse
import io
import json
import pathlib
import random
import sys
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "review" / "m2-equivalence"))

import med_core  # noqa: E402
import med_hl7_fhir  # noqa: E402
import net_audit_policy  # noqa: E402
import salus_transport  # noqa: E402

FUZZ_SEED = 20261210
FUZZ_ITERS = 300


def _random_bytes(rng: random.Random, max_len: int = 256) -> bytes:
    length = rng.randint(0, max_len)
    return bytes(rng.getrandbits(8) for _ in range(length))


class G3DefensiveFuzzTests(unittest.TestCase):
    def test_mllp_unframe_and_stream_frames_fuzz_no_unhandled_crash(self) -> None:
        rng = random.Random(FUZZ_SEED)
        rejected = 0
        for _ in range(FUZZ_ITERS):
            blob = _random_bytes(rng, 512)
            try:
                med_hl7_fhir.mllp_unframe(blob)
            except ValueError as exc:
                self.assertIn("E_MLLP_FRAME", str(exc))
                rejected += 1
        self.assertGreater(rejected, FUZZ_ITERS - 5)

        # Oversized frame (> 1 MiB) and embedded control chars must be rejected by salus_transport.frames
        oversized = salus_transport.START + (b"A" * (salus_transport.MAX_FRAME + 16)) + salus_transport.END
        with self.assertRaises(ValueError):
            list(salus_transport.frames(io.BytesIO(oversized)))

        for ctrl in (b"\x00", b"\x07", b"\x0a", b"\x1b", b"\x7f"):
            bad_ctrl = salus_transport.START + b"MSH|^~\\&|" + ctrl + b"\r" + salus_transport.END
            with self.assertRaises(ValueError):
                list(salus_transport.frames(io.BytesIO(bad_ctrl)))

        # Truncated frame without END marker
        with self.assertRaises(ValueError):
            list(salus_transport.frames(io.BytesIO(salus_transport.START + b"MSH|^~\\&|\r")))

    def test_hl7_parser_fuzz_and_malformed_headers_controlled_errors(self) -> None:
        rng = random.Random(FUZZ_SEED + 1)
        rejected = 0
        for _ in range(FUZZ_ITERS):
            blob = _random_bytes(rng, 384)
            try:
                med_hl7_fhir.parse_hl7(blob)
            except ValueError as exc:
                msg = str(exc)
                self.assertTrue(
                    "E_HL7_CHARSET" in msg or "E_HL7_MSH" in msg,
                    f"unexpected ValueError message: {msg}",
                )
                rejected += 1
        self.assertEqual(rejected, FUZZ_ITERS)

        # Structured adversarial HL7 payloads
        adversarial = [
            b"",
            b"\xff\xfe\xfd",
            b"PID|1||MRN001\r",
            b"MSH|^~\\&|APP|FAC\r",
            b"MSH|^~\\&|APP|FAC|RCV|RFAC|20261210||ADT^A01||P|2.5.1\r",  # empty MSH-10
        ]
        for payload in adversarial:
            with self.assertRaises(ValueError):
                med_hl7_fhir.parse_hl7(payload)

    def test_fhir_nested_modifier_extension_always_rejected(self) -> None:
        rng = random.Random(FUZZ_SEED + 2)
        for depth in range(1, 8):
            leaf: dict = {
                "modifierExtension": [{"url": f"http://example.org/ext/unknown-{depth}-{rng.randint(1, 999)}"}]
            }
            node: dict = leaf
            for level in range(depth):
                node = {"resourceType": "Patient", "id": f"p-{depth}", "nested": [node] if level % 2 == 0 else node}
            with self.assertRaises(ValueError) as ctx:
                med_hl7_fhir.check_modifier_extensions(node)
            self.assertIn("E_FHIR_MODIFIER_EXT", str(ctx.exception))

        # Server refuses commit when modifierExtension is present
        server = med_hl7_fhir.InMemoryFhirR4Server()
        with self.assertRaises(ValueError):
            server.put_patient("p-bad", {"resourceType": "Patient", "id": "p-bad", "modifierExtension": [{"url": "u"}]})
        self.assertIsNone(server.get_patient("p-bad"))

    def test_tls_soup_and_plaintext_phi_defensive_boundaries(self) -> None:
        for bad_ver in ("SSLv3", "TLSv1.0", "TLSv1.1", "TLSv1.4", "", "plaintext"):
            errs = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(min_version=bad_ver))
            self.assertTrue(any("E_TLS_VERSION" in e for e in errs), f"failed to reject {bad_ver!r}")

        for bad_timeout in (0, -1, -5000):
            errs = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(connect_timeout_ms=bad_timeout))
            self.assertTrue(any("E_NET_TIMEOUT" in e for e in errs))
            errs2 = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(read_timeout_ms=bad_timeout))
            self.assertTrue(any("E_NET_TIMEOUT" in e for e in errs2))

        # Empty or whitespace SOUP identifier and unwaived require_mtls=False rejected
        errs = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(soup_library=""))
        self.assertTrue(any("E_TLS_SOUP" in e for e in errs))
        errs_mtls = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(require_mtls=False))
        self.assertTrue(any("E_TLS_MTLS" in e for e in errs_mtls))

        # Plaintext exception requires valid RC- token and explicit phi_plaintext_policy when carrying PHI
        errs_rc = net_audit_policy.validate_net_config(net_audit_policy.TlsConfig(allow_plaintext_rc="BAD-TOKEN"))
        self.assertTrue(any("E_PLAINTEXT_RC" in e for e in errs_rc))
        errs_phi = net_audit_policy.validate_net_config(
            net_audit_policy.TlsConfig(allow_plaintext_rc="RC-MLLP-01", carries_phi=True, phi_plaintext_policy=None)
        )
        self.assertTrue(any("E_PHI_PLAINTEXT" in e for e in errs_phi))

        # Handshake policy distinguishes valid / cert failure / timeout
        valid_cfg = net_audit_policy.TlsConfig()
        self.assertEqual(net_audit_policy.verify_tls_handshake_policy(True, 100, valid_cfg)[0], "connected")
        self.assertEqual(net_audit_policy.verify_tls_handshake_policy(False, 100, valid_cfg)[0], "auth_failed")
        self.assertEqual(net_audit_policy.verify_tls_handshake_policy(True, 9999, valid_cfg)[0], "timeout")

        # SOUP inventory includes declared library and host SSL version
        inv = net_audit_policy.tls_soup_inventory(valid_cfg)
        self.assertEqual(inv["declared_soup"], "rustls-0.23")
        self.assertTrue(inv["host_ssl_version"])
        self.assertEqual(inv["min_tls_version"], "TLSv1.3")
        self.assertTrue(inv["require_mtls"])

    def test_ops_boundary_rbac_expiry_phi_and_audit_tamper_resistance(self) -> None:
        boundary = med_core.OpsBoundary()
        # Missing session
        with self.assertRaises(PermissionError) as ctx:
            boundary.authorize_and_execute(None, "quarantine.release", "study-1", 10)
        self.assertIn("E_OPS_AUTH", str(ctx.exception))

        # Expired or unsigned sessions rejected
        expired = boundary.issue_session("op-1", "admin", expires_tick=5)
        with self.assertRaises(PermissionError) as ctx:
            boundary.authorize_and_execute(expired, "quarantine.release", "study-1", 6)
        self.assertIn("E_OPS_EXPIRED", str(ctx.exception))
        forged_unsigned = med_core.OpsSession(operator_id="op-1", role="admin", expires_tick=100)
        with self.assertRaises(PermissionError) as ctx:
            boundary.authorize_and_execute(forged_unsigned, "config.approve", "cfg-2", 10)
        self.assertIn("E_OPS_AUTH", str(ctx.exception))

        # Unauthorized roles & unknown actions
        for bad_role in ("viewer", "guest", "radiology_ops", "", "root"):
            sess = med_core.OpsSession(operator_id="op-2", role=bad_role, expires_tick=100) if not bad_role else boundary.issue_session("op-2", bad_role, expires_tick=100)
            with self.assertRaises(PermissionError) as ctx:
                boundary.authorize_and_execute(sess, "config.approve", "cfg-2", 10)
            expected_code = "E_OPS_AUTH" if not bad_role else "E_OPS_RBAC"
            self.assertIn(expected_code, str(ctx.exception))

        # Hash-chained audit channel refuses raw PHI and detects tampering + truncation
        bus = net_audit_policy.SeparatedTelemetryBus()
        with self.assertRaises(ValueError) as ctx:
            bus.audit.append("op-1", "release", "study-1", raw_phi="Jane Doe 1980-01-01")
        self.assertIn("E_PHI_CHANNEL", str(ctx.exception))
        bus.audit.append("op-1", "release", "study-1")
        bus.audit.append("op-1", "approve", "cfg-2")
        self.assertTrue(bus.audit.verify_integrity())
        saved_last = bus.audit.records.pop()
        self.assertFalse(bus.audit.verify_integrity())
        bus.audit.records.append(saved_last)
        bus.audit.records[0]["target_id"] = "tampered"
        self.assertFalse(bus.audit.verify_integrity())


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report-json", type=pathlib.Path, help="Write fuzzing & SOUP report JSON to path")
    args, remaining = parser.parse_known_args(argv)

    t0 = time.monotonic()
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(G3DefensiveFuzzTests)
    result = unittest.TextTestRunner(verbosity=2 if "-v" in remaining else 1).run(suite)
    elapsed_ms = round((time.monotonic() - t0) * 1000.0, 2)

    if args.report_json is not None:
        report = {
            "seed": FUZZ_SEED,
            "fuzz_iterations_per_parser": FUZZ_ITERS,
            "tests_run": result.testsRun,
            "failures": len(result.failures),
            "errors": len(result.errors),
            "elapsed_ms": elapsed_ms,
            "tls_soup": net_audit_policy.tls_soup_inventory(net_audit_policy.TlsConfig()),
        }
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
