#!/usr/bin/env python3
"""Tests for Stage 6-C: #25 (HU oracle 42/42), #26/#61 (reconcile CLI & export wipe),
#62 (auto-rematch), and #63/#64 (audit outage hold & forged release rejection)."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import g3b_reconcile_walkthrough as gw  # noqa: E402
import quarantine_cli as qc  # noqa: E402


class G3bReconcileAndHuTests(unittest.TestCase):
    def test_hu_oracle_42_cases_pass(self):
        r = subprocess.run([sys.executable, "-IB", str(ROOT / "review" / "m1-hu" / "oracle.py")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("42/42 matched", r.stdout)

    def test_quarantine_release_review_export_wipe_and_forged_rejection(self):
        with tempfile.TemporaryDirectory() as td:
            ctl = qc.QuarantineController()
            ctl.quarantine("STUDY-1", "MRN-TEMP")

            # Forged / unauthorized role rejected (#64)
            with self.assertRaises(PermissionError):
                ctl.release("STUDY-1", "MRN-REAL", "mallory", "guest")
            self.assertEqual(ctl.studies["STUDY-1"].state, "QUARANTINED")

            # Audit outage holds release (#63, CL-28)
            ctl.audit_outage = True
            with self.assertRaises(RuntimeError):
                ctl.release("STUDY-1", "MRN-REAL", "op1", "radiology_ops")
            self.assertEqual(ctl.studies["STUDY-1"].state, "QUARANTINED")

            # Audit restored -> export, wipe, release succeed with audit entries
            ctl.audit_outage = False
            copy = ctl.export_for_review("STUDY-1", Path(td) / "exports", "op1", "radiology_ops")
            self.assertTrue(copy.exists())
            wiped = ctl.wipe_review_copies("STUDY-1", "op1", "radiology_ops")
            self.assertEqual(wiped, 1)
            self.assertFalse(copy.exists())

            rel = ctl.release("STUDY-1", "MRN-REAL", "op1", "radiology_ops")
            self.assertEqual(rel.state, "RELEASED")
            self.assertEqual(rel.mrn, "MRN-REAL")

    def test_study_auto_rematch_after_a40_merge_and_late_order(self):
        ctl = qc.QuarantineController()
        ctl.quarantine("STUDY-CT-7", "MRN-OLD")
        matched = ctl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-SURV", "ORD-500")
        self.assertEqual(matched, ["STUDY-CT-7"])
        st = ctl.studies["STUDY-CT-7"]
        self.assertEqual(st.state, "LINKED")
        self.assertEqual(st.mrn, "MRN-SURV")
        self.assertEqual(st.order_id, "ORD-500")

    def test_g3b_item9_walkthrough_passes_and_records_unmeasured_formative(self):
        report = gw.run_walkthrough()
        self.assertEqual(report["walkthrough_id"], "G3B-WALKTHROUGH-2026-001")
        self.assertEqual(report["status"], "pass")
        self.assertEqual(report["developer_task_check"], "pass")
        self.assertEqual(report["formative_evaluation"], "not measured")
        self.assertEqual(report["representative_user_participants"], 0)
        self.assertTrue(report["handoff_verified"])
        self.assertEqual(len(report["tasks"]), 4)

    def test_assign_correct_and_batch_enforce_revisions_uncertain_and_caps(self):
        ctl = qc.QuarantineController()
        s1 = ctl.quarantine("S-1", "MRN-1")
        s1.pacs_archived = True
        s1.pacs_content_digest = "sha256:immutable"
        s1.correction_task_open = True
        ctl.quarantine("S-2", "MRN-2")
        ctl.quarantine("S-3", "MRN-3")

        ctl.assign("S-1", "P11", "O11", expected_version=1, actor="op1", role="radiology_ops")
        audits = len(ctl.audit_log)
        with self.assertRaisesRegex(ValueError, "E_STALE_REVISION"):
            ctl.assign("S-1", "P12", "O12", expected_version=1, actor="op1", role="radiology_ops")
        self.assertEqual(len(ctl.audit_log), audits)

        with self.assertRaisesRegex(ValueError, "E_STALE_REVISION"):
            ctl.correct_study("S-1", "P31", expected_version=1, actor="op1", role="radiology_ops")
        self.assertEqual(len(ctl.audit_log), audits)

        ctl.correct_study("S-1", "P31", expected_version=2, actor="op1", role="radiology_ops", lost_response=True)
        self.assertEqual(s1.outcome_status, "UNCERTAIN")
        self.assertTrue(s1.correction_task_open)
        self.assertEqual(s1.fhir_target_mrn, "P11")
        self.assertEqual(s1.pacs_content_digest, "sha256:immutable")

        audits = len(ctl.audit_log)
        with self.assertRaisesRegex(ValueError, "E_BATCH_CAP_EXCEEDED"):
            ctl.batch_action(["S-1", "S-2", "S-3"], "release", "P40", actor="op1", role="radiology_ops", max_batch_size=2)
        with self.assertRaisesRegex(ValueError, "E_WILDCARD_FORBIDDEN"):
            ctl.batch_action(["*"], "release", "P40", actor="op1", role="radiology_ops", max_batch_size=2)
        self.assertEqual(ctl.studies["S-2"].state, "QUARANTINED")
        self.assertEqual(ctl.studies["S-3"].state, "QUARANTINED")
        self.assertEqual(len(ctl.audit_log), audits)

    def test_g3b_item9_docs_pin_walkthrough_id_and_external_gate_pending(self):
        pkg = (ROOT / "docs" / "prereg" / "g3b-decision-package.md").read_text(encoding="utf-8")
        formative = (ROOT / "docs" / "prereg" / "g3b-med-ops-formative.md").read_text(encoding="utf-8")
        self.assertIn("G3B-WALKTHROUGH-2026-001", pkg)
        self.assertIn("G3B-WALKTHROUGH-2026-001", formative)
        self.assertIn("- [x] Completed `kcenon` synthetic-environment reconciliation CLI task walkthrough", pkg)
        self.assertIn("- [x] Two-implementation external DICOM interoperability confirmed in CI (G3b ⑤", pkg)
        self.assertIn("- [ ] Domain reviewer and usability reviewer sign-off (G3b ①)", pkg)


if __name__ == "__main__":
    unittest.main()
