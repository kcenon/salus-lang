"""End-to-end P3 hardening verification for #44, #49, #50, #51, #52, #53, #56."""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import med_core
import med_hl7_fhir
import net_audit_policy


class TestP3RuntimeHardening(unittest.TestCase):
    def test_tls_handshake_policy_and_soup_inventory_44(self) -> None:
        cfg = net_audit_policy.TlsConfig(min_version="TLSv1.3", require_mtls=True, connect_timeout_ms=2000, read_timeout_ms=5000)
        self.assertEqual(net_audit_policy.verify_tls_handshake_policy(True, 150, cfg), ("connected", "ok"))
        status_auth, msg_auth = net_audit_policy.verify_tls_handshake_policy(False, 150, cfg)
        self.assertEqual(status_auth, "auth_failed")
        self.assertIn("E_TLS_CERT", msg_auth)
        status_to, msg_to = net_audit_policy.verify_tls_handshake_policy(True, 2500, cfg)
        self.assertEqual(status_to, "timeout")
        self.assertIn("E_NET_TIMEOUT", msg_to)

        soup = net_audit_policy.tls_soup_inventory(cfg)
        self.assertEqual(soup["declared_soup"], "rustls-0.23")
        self.assertTrue(bool(soup["host_ssl_version"]))
        self.assertEqual(soup["review_cadence_days"], 90)

    def test_alert_bundling_escalation_and_fallback_recovery_49(self) -> None:
        mgr = med_core.AlertManager(escalate_after_ticks=5)
        mgr.last_heartbeat_tick = 0
        # Healthy path
        a1 = mgr.raise_alert("audit-lag", "high", tick=2)
        a2 = mgr.raise_alert("audit-lag", "high", tick=3)
        self.assertEqual(a1.count, 2)
        self.assertIs(a1, a2)
        self.assertEqual(mgr.check_escalations(now_tick=7), ["audit-lag"])
        mgr.acknowledge("audit-lag")
        # Unhealthy delivery path triggers fallback queue
        mgr.raise_alert("fhir-down", "critical", tick=20)
        self.assertEqual(mgr.fallback_queue, ["fhir-down"])
        self.assertEqual(mgr.flush_fallback(now_tick=21), [])
        mgr.last_heartbeat_tick = 22
        self.assertEqual(mgr.flush_fallback(now_tick=23), ["fhir-down"])
        self.assertEqual(mgr.fallback_queue, [])

    def test_ops_rbac_and_matching_config_approval_rollback_52_53(self) -> None:
        ops = med_core.OpsBoundary()
        admin = ops.issue_session("op-1", "admin", expires_tick=100)
        viewer = ops.issue_session("op-2", "viewer", expires_tick=100)
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(viewer, "config.approve", "match-v2", now_tick=10)
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(admin, "config.approve", "match-v2", now_tick=150)
        rec = ops.authorize_and_execute(admin, "config.approve", "match-v2", now_tick=10)
        self.assertEqual(rec["operator"], "op-1")

        store = med_core.MatchingConfigStore(med_core.MatchingConfig(version=1, allowed_issuers=("HOSP-A",)), ops=ops)
        with self.assertRaises(PermissionError):
            store.apply(med_core.MatchingConfig(version=2, allowed_issuers=("HOSP-A", "HOSP-B"), approved_by=None), session=admin)
        store.apply(med_core.MatchingConfig(version=2, allowed_issuers=("HOSP-A", "HOSP-B"), approved_by="op-1"), session=admin, now_tick=12)
        self.assertEqual(store.active.version, 2)
        rolled = store.rollback(session=admin, now_tick=13)
        self.assertEqual(rolled.version, 1)

    def test_hl7_fhir_a01_fault_drills_and_demo_guard_50_51_56(self) -> None:
        with self.assertRaises(PermissionError):
            med_hl7_fhir.enforce_demo_only_guard(True, "production")
        med_hl7_fhir.enforce_demo_only_guard(True, "staging")
        med_hl7_fhir.enforce_demo_only_guard(False, "production")

        a01_valid = med_hl7_fhir.mllp_frame(
            b"MSH|^~\\&|HIS|HOSP|SALUS|GW|20261209||ADT^A01|MSG-100|P|2.5.1\rPID|1||SYN-P100\r"
        )
        a01_no_pid = med_hl7_fhir.mllp_frame(
            b"MSH|^~\\&|HIS|HOSP|SALUS|GW|20261209||ADT^A01|MSG-101|P|2.5.1\rPID|1||\r"
        )
        server = med_hl7_fhir.InMemoryFhirR4Server()

        # 1. Missing PID-3 -> AE (ERR-101)
        ack_ae, tag_ae = med_hl7_fhir.process_a01_with_faults(a01_no_pid, server)
        self.assertEqual(tag_ae, "missing_pid3")
        self.assertIn(b"MSA|AE|MSG-101|ERR-101", med_hl7_fhir.mllp_unframe(ack_ae))

        # 2. Audit outage -> Enhanced CR (or Original AR) without mutating FHIR
        ack_cr, tag_ar = med_hl7_fhir.process_a01_with_faults(a01_valid, server, audit_available=False, enhanced_ack=True)
        self.assertEqual(tag_ar, "audit_outage_ar")
        self.assertIn(b"MSA|CR|MSG-100|", med_hl7_fhir.mllp_unframe(ack_cr))
        self.assertIsNone(server.get_patient("SYN-P100"))

        # 3. FHIR response loss after commit -> recovered via re-query + Enhanced CA
        server.drop_next_response = True
        ack_ca, tag_rec = med_hl7_fhir.process_a01_with_faults(a01_valid, server, enhanced_ack=True)
        self.assertEqual(tag_rec, "recovered_via_requery")
        self.assertIn(b"MSA|CA|MSG-100", med_hl7_fhir.mllp_unframe(ack_ca))
        self.assertEqual(server.get_patient("SYN-P100")["id"], "SYN-P100")


if __name__ == "__main__":
    unittest.main()
