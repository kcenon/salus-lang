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


if __name__ == "__main__":
    unittest.main()
