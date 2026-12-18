#!/usr/bin/env python3
"""Tests for Stage 5-D med.* core modules (#30, #46, #47, #49, #52, #53)."""

from decimal import Decimal
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import med_core as mc  # noqa: E402


class MedCoreTests(unittest.TestCase):
    def test_med_units_clinical_input_and_display_policy(self):
        self.assertEqual(mc.parse_clinical_quantity("0.5 mg"), (Decimal("0.5"), "mg"))
        self.assertEqual(mc.parse_clinical_quantity("5 mg"), (Decimal("5"), "mg"))
        self.assertEqual(mc.format_clinical_quantity(Decimal("5.00"), "mg"), "5 mg")
        self.assertEqual(mc.format_clinical_quantity(Decimal("0.50"), "mL"), "0.5 mL")
        for bad in (
            "5.0 mg", ".5 mg", "05 mg", "5", "5 cc", "10 U",
            "5 CC", "10 Iu", "1 qd", "2 qod", "10 U/mL", "5 IU/L", "20 cc/hr",
            "-5 mg", "-0 mg",
        ):
            with self.assertRaises(ValueError, msg=f"should reject {bad}"):
                mc.parse_clinical_quantity(bad)
        for bad_val, bad_unit in (
            (Decimal("NaN"), "mg"),
            (Decimal("Infinity"), "mg"),
            (Decimal("-1"), "mg"),
            (Decimal("10"), "U/mL"),
            (Decimal("5"), "cc/hr"),
        ):
            with self.assertRaises(ValueError, msg=f"should reject format({bad_val}, {bad_unit})"):
                mc.format_clinical_quantity(bad_val, bad_unit)

    def test_med_phi_blocks_implicit_str_and_audits_reveal(self):
        p = mc.Phi("SYNTH-PATIENT-001")
        with self.assertRaises(PermissionError):
            str(p)
        audit: list[dict] = []
        self.assertEqual(p.reveal("dr.kim", "verify-mrn", audit), "SYNTH-PATIENT-001")
        self.assertEqual(len(audit), 1)
        self.assertEqual(audit[0]["event"], "PHI_REVEAL")
        self.assertEqual(len(p.audit_records()), 1)
        self.assertTrue(p.verify_audit_integrity())
        # Off-the-record reveal without caller list still records to internal HMAC audit chain
        self.assertEqual(p.reveal("dr.park", "review"), "SYNTH-PATIENT-001")
        self.assertEqual(len(p.audit_records()), 2)
        self.assertTrue(p.verify_audit_integrity())
        # Whitespace actor or reason rejected
        for bad_actor, bad_reason in (("   ", "ok"), ("dr.kim", "  "), ("", "ok")):
            with self.assertRaises(ValueError):
                p.reveal(bad_actor, bad_reason)

    def test_med_coding_version_and_loinc_check_digit(self):
        a = mc.MedicalCode("LOINC", "2.77", "2345-7")
        b = mc.MedicalCode("LOINC", "2.77", "2345-7")
        self.assertTrue(a.equals_strict(b))
        with self.assertRaises(ValueError):
            mc.MedicalCode("LOINC", "2.77", "2345-8")  # bad check digit
        snomed = mc.MedicalCode("SNOMED-CT", "2026-09", "44054006")
        with self.assertRaises(TypeError):
            a.equals_strict(snomed)

    def test_med_alert_grouping_escalation_and_heartbeat(self):
        mgr = mc.AlertManager(escalate_after_ticks=10)
        a1 = mgr.raise_alert("study-1", "HIGH", tick=1)
        a2 = mgr.raise_alert("study-1", "HIGH", tick=3)
        self.assertIs(a1, a2)
        self.assertEqual(a1.count, 2)
        self.assertEqual(mgr.check_escalations(now_tick=11), ["study-1"])
        mgr.acknowledge("study-1")
        a3 = mgr.raise_alert("study-1", "HIGH", tick=12)
        self.assertIsNot(a1, a3)
        self.assertFalse(mgr.delivery_path_healthy(now_tick=12, max_gap=5))

    def test_med_ops_auth_rbac_expiry_and_audit(self):
        ops = mc.OpsBoundary()
        s_ops = ops.issue_session("op1", "radiology_ops", expires_tick=100)
        s_viewer = ops.issue_session("v1", "viewer", expires_tick=100)
        forged = mc.OpsSession("", "admin", expires_tick=999999)
        entry = ops.authorize_and_execute(s_ops, "quarantine.release", "Q-42", now_tick=50)
        self.assertEqual(entry["target"], "Q-42")
        self.assertEqual(entry["outcome"], "ALLOW")
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(s_viewer, "quarantine.release", "Q-42", now_tick=50)
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(s_ops, "quarantine.release", "Q-42", now_tick=101)
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(forged, "config.approve", "Q-42", now_tick=50)
        outcomes = [rec["outcome"] for rec in ops.audit]
        self.assertEqual(outcomes, ["ALLOW", "DENY", "DENY", "DENY"])

    def test_patient_matching_config_approval_and_rollback(self):
        with self.assertRaises(ValueError):
            mc.MatchingConfigStore(mc.MatchingConfig(1, ("SYNTH^MR",), require_exact_mrn=False))
        ops = mc.OpsBoundary()
        admin = ops.issue_session("kcenon", "admin", expires_tick=100)
        viewer = ops.issue_session("viewer1", "viewer", expires_tick=100)
        c1 = mc.MatchingConfig(1, ("SYNTH^MR",), True, approved_by="kcenon")
        store = mc.MatchingConfigStore(c1, ops=ops)
        with self.assertRaises(PermissionError):
            store.apply(mc.MatchingConfig(2, ("SYNTH^MR", "HOSP^MR"), True, approved_by=None), session=admin)
        with self.assertRaises(PermissionError):
            store.apply(mc.MatchingConfig(2, ("SYNTH^MR", "HOSP^MR"), True, approved_by="   "), session=admin)
        c2 = mc.MatchingConfig(2, ("SYNTH^MR", "HOSP^MR"), True, approved_by="kcenon")
        with self.assertRaises(PermissionError):
            store.apply(c2, session=None)
        store.apply(c2, session=admin, now_tick=10)
        self.assertEqual(store.active.version, 2)
        with self.assertRaises(PermissionError):
            store.rollback(session=None)
        with self.assertRaises(PermissionError):
            store.rollback(session=viewer)
        store.rollback(session=admin, now_tick=11)
        self.assertEqual(store.active.version, 1)
        self.assertEqual([e["event"] for e in store.audit], ["CONFIG_APPLY", "CONFIG_ROLLBACK"])


if __name__ == "__main__":
    unittest.main()
