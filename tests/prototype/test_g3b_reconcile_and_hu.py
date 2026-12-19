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
        import stat
        with tempfile.TemporaryDirectory() as td:
            ctl = qc.QuarantineController()
            ingest = ctl.issue_session("ingest-svc", "ingest")
            ops = ctl.issue_session("op1", "radiology_ops")
            guest_sess = ctl.issue_session("mallory", "guest")
            forged_sess = qc.QuarantineSession("op1", "admin", token="forged")
            study_uid = "1.2.840.10008.1"
            ctl.quarantine(study_uid, "MRN-TEMP", session=ingest)

            # Duplicate quarantine overwrite rejected (CL-29 / PT-F05)
            with self.assertRaisesRegex(ValueError, "E_STUDY_EXISTS"):
                ctl.quarantine(study_uid, "MRN-OTHER", session=ingest)

            # Forged / unauthorized session rejected (#64 / PT-F05)
            with self.assertRaises(PermissionError):
                ctl.release(study_uid, "MRN-REAL", 1, guest_sess)
            with self.assertRaises(PermissionError):
                ctl.release(study_uid, "MRN-REAL", 1, forged_sess)
            with self.assertRaises(PermissionError):
                ctl.quarantine("1.2.840.10008.2", "MRN-2", session=guest_sess)
            self.assertEqual(ctl.studies[study_uid].state, "QUARANTINED")

            # Stale revision blocked on release before audit append
            audits_before = len(ctl.audit_log)
            with self.assertRaisesRegex(ValueError, "E_STALE_REVISION"):
                ctl.release(study_uid, "MRN-REAL", 99, ops)
            self.assertEqual(len(ctl.audit_log), audits_before)

            # Audit outage holds release (#63, CL-28) without fabricating committed action on recovery
            ctl.audit_outage = True
            with self.assertRaises(RuntimeError):
                ctl.release(study_uid, "MRN-REAL", 1, ops)
            self.assertEqual(ctl.studies[study_uid].state, "QUARANTINED")
            ctl.audit_outage = False
            self.assertEqual(ctl.recover_audit_hold(), 1)
            self.assertEqual(ctl.audit_log[-1]["action"], "ACTION_HELD_AUDIT_OUTAGE")
            self.assertFalse(ctl.audit_log[-1]["committed"])

            # Bad study UID rejected on export before creating path
            with self.assertRaisesRegex(ValueError, "E_DICOM_UID"):
                ctl.export_for_review("../escape", Path(td) / "exports", ops)

            # Audit restored -> export (0o600), wipe, release succeed with audit entries
            copy = ctl.export_for_review(study_uid, Path(td) / "exports", ops)
            self.assertTrue(copy.exists())
            self.assertEqual(stat.S_IMODE(copy.stat().st_mode), 0o600)
            wiped = ctl.wipe_review_copies(study_uid, ops)
            self.assertEqual(wiped, 1)
            self.assertFalse(copy.exists())

            rel = ctl.release(study_uid, "MRN-REAL", 1, ops)
            self.assertEqual(rel.state, "RELEASED")
            self.assertEqual(rel.mrn, "MRN-REAL")
            # Re-releasing already released study rejected
            with self.assertRaisesRegex(ValueError, "E_INVALID_STATE"):
                ctl.release(study_uid, "MRN-REAL2", 2, ops)

    def test_study_auto_rematch_after_a40_merge_and_late_order(self):
        ctl = qc.QuarantineController()
        ingest = ctl.issue_session("ingest-svc", "ingest")
        ctl.quarantine("STUDY-CT-7", "MRN-OLD", session=ingest)
        ctl.audit_outage = True
        self.assertEqual(ctl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-SURV", "ORD-HOLD"), [])
        self.assertNotIn("MRN-SURV", ctl.orders)
        ctl.audit_outage = False

        matched = ctl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-SURV", "ORD-500")
        self.assertEqual(matched, ["STUDY-CT-7"])
        st = ctl.studies["STUDY-CT-7"]
        self.assertEqual(st.state, "LINKED")
        self.assertEqual(st.mrn, "MRN-SURV")
        self.assertEqual(st.order_id, "ORD-500")

        # CL-30 group-case exclusion: multiple quarantined studies for same MRN hold auto-rematch
        ctl2 = qc.QuarantineController()
        ingest2 = ctl2.issue_session("ingest-svc", "ingest")
        ctl2.quarantine("STUDY-DUP-1", "MRN-M", session=ingest2)
        ctl2.quarantine("STUDY-DUP-2", "MRN-M", session=ingest2)
        self.assertEqual(ctl2.auto_rematch_on_order_or_merge("MRN-M", "MRN-M2", "ORD-999"), [])
        self.assertEqual(ctl2.studies["STUDY-DUP-1"].state, "QUARANTINED")
        self.assertEqual(ctl2.studies["STUDY-DUP-2"].state, "QUARANTINED")
        self.assertNotIn("MRN-M2", ctl2.orders)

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
        ingest = ctl.issue_session("ingest-svc", "ingest")
        ops = ctl.issue_session("op1", "radiology_ops")
        s1 = ctl.quarantine("S-1", "MRN-1", session=ingest)
        s1.pacs_archived = True
        s1.pacs_content_digest = "sha256:immutable"
        s1.correction_task_open = True
        ctl.quarantine("S-2", "MRN-2", session=ingest)
        ctl.quarantine("S-3", "MRN-3", session=ingest)

        ctl.assign("S-1", "P11", "O11", expected_version=1, session=ops)
        audits = len(ctl.audit_log)
        with self.assertRaisesRegex(ValueError, "E_STALE_REVISION"):
            ctl.assign("S-1", "P12", "O12", expected_version=1, session=ops)
        self.assertEqual(len(ctl.audit_log), audits)

        with self.assertRaisesRegex(ValueError, "E_STALE_REVISION"):
            ctl.correct_study("S-1", "P31", expected_version=1, session=ops)
        self.assertEqual(len(ctl.audit_log), audits)

        ctl.correct_study("S-1", "P31", expected_version=2, session=ops, lost_response=True)
        self.assertEqual(s1.outcome_status, "UNCERTAIN")
        self.assertTrue(s1.correction_task_open)
        self.assertEqual(s1.fhir_target_mrn, "P11")
        self.assertEqual(s1.pacs_content_digest, "sha256:immutable")
        # Committing correction or releasing while UNCERTAIN / correction_task_open blocked
        with self.assertRaisesRegex(ValueError, "E_UNCERTAIN_UNVERIFIED"):
            ctl.correct_study("S-1", "P31", expected_version=2, session=ops)
        with self.assertRaisesRegex(ValueError, "E_CORRECTION_OPEN"):
            ctl.release("S-1", "P31", 2, ops)
        with self.assertRaisesRegex(ValueError, "E_CORRECTION_OPEN"):
            ctl.batch_action(["S-1", "S-2"], "release", "P40", ops, expected_versions={"S-1": 2, "S-2": 1})

        audits = len(ctl.audit_log)
        with self.assertRaisesRegex(ValueError, "E_BATCH_CAP_EXCEEDED"):
            ctl.batch_action(["S-1", "S-2", "S-3"], "release", "P40", ops, expected_versions={"S-1": 2, "S-2": 1, "S-3": 1}, max_batch_size=99)
        for bad_wc in ("*", "S-?"):
            with self.assertRaisesRegex(ValueError, "E_WILDCARD_FORBIDDEN"):
                ctl.batch_action([bad_wc], "release", "P40", ops, expected_versions={bad_wc: 1}, max_batch_size=2)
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
