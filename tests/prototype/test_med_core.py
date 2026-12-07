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
        for bad in ("5.0 mg", ".5 mg", "05 mg", "5", "5 cc", "10 U"):
            with self.assertRaises(ValueError, msg=f"should reject {bad}"):
                mc.parse_clinical_quantity(bad)

    def test_med_phi_blocks_implicit_str_and_audits_reveal(self):
        p = mc.Phi("SYNTH-PATIENT-001")
        with self.assertRaises(PermissionError):
            str(p)
        audit: list[dict] = []
        self.assertEqual(p.reveal("dr.kim", "verify-mrn", audit), "SYNTH-PATIENT-001")
        self.assertEqual(len(audit), 1)
        self.assertEqual(audit[0]["event"], "PHI_REVEAL")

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
        s_ops = mc.OpsSession("op1", "radiology_ops", expires_tick=100)
        s_viewer = mc.OpsSession("v1", "viewer", expires_tick=100)
        entry = ops.authorize_and_execute(s_ops, "quarantine.release", "Q-42", now_tick=50)
        self.assertEqual(entry["target"], "Q-42")
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(s_viewer, "quarantine.release", "Q-42", now_tick=50)
        with self.assertRaises(PermissionError):
            ops.authorize_and_execute(s_ops, "quarantine.release", "Q-42", now_tick=101)

    def test_patient_matching_config_approval_and_rollback(self):
        c1 = mc.MatchingConfig(1, ("SYNTH^MR",), True, approved_by="kcenon")
        store = mc.MatchingConfigStore(c1)
        with self.assertRaises(PermissionError):
            store.apply(mc.MatchingConfig(2, ("SYNTH^MR", "HOSP^MR"), True, approved_by=None))
        c2 = mc.MatchingConfig(2, ("SYNTH^MR", "HOSP^MR"), True, approved_by="kcenon")
        store.apply(c2)
        self.assertEqual(store.active.version, 2)
        store.rollback()
        self.assertEqual(store.active.version, 1)


if __name__ == "__main__":
    unittest.main()
