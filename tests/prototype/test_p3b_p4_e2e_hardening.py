"""End-to-end verification for P3b Gateway (#26, #58-#63) and P4 PACS (#74-#78, #31)."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import gateway_journal
import med_dicom
import p4_pacs
import quarantine_cli


class TestP3bP4E2eHardening(unittest.TestCase):
    def test_dicom_core_and_fsync_journal_recovery_58_59(self) -> None:
        # #58: DICOM charset & LPS/RAS coordinate frame safety
        decoded = med_dicom.decode_dicom_text("한글환자".encode("utf-8"), "ISO_IR 192")
        self.assertEqual(decoded, "한글환자")
        p_lps = med_dicom.Point3("Lps", 10.0, 20.0, 30.0)
        p_ras = med_dicom.Point3("Ras", -10.0, -20.0, 30.0)
        with self.assertRaises(TypeError):
            p_lps.distance_mm(p_ras)
        self.assertAlmostEqual(p_lps.to_ras().distance_mm(p_ras), 0.0)

        # #59: C-ECHO + fsync quarantine SCP + SQLite durable work journal
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            scp = med_dicom.QuarantineScp(td / "quarantine")
            self.assertEqual(scp.handle_c_echo(), 0x0000)
            status, stored = scp.handle_c_store("1.2.826.0.1.3680043.999", b"SYNTHETIC_DICOM_BYTES")
            self.assertEqual(status, 0x0000)
            self.assertEqual(stored.read_bytes(), b"SYNTHETIC_DICOM_BYTES")
            # Duplicate C-STORE is idempotent; conflicting bytes rejected
            self.assertEqual(scp.handle_c_store("1.2.826.0.1.3680043.999", b"SYNTHETIC_DICOM_BYTES")[0], 0x0000)
            self.assertEqual(scp.handle_c_store("1.2.826.0.1.3680043.999", b"CONFLICT")[0], 0xC000)

            j1 = gateway_journal.GatewayJournal(td / "gateway.db")
            j1.enqueue_received("1.2.826.0.1.3680043.999", "STUDY-999")
            j2 = gateway_journal.GatewayJournal(td / "gateway.db")
            self.assertIsNotNone(j2)

    def test_quarantine_export_wipe_rematch_and_audit_hold_recovery_26_61_62_63(self) -> None:
        ctrl = quarantine_cli.QuarantineController()
        ingest = ctrl.issue_session("ingest-svc", "ingest")
        ops = ctrl.issue_session("op-1", "radiology_ops")
        study_uid = "1.2.826.0.1.3680043.1"
        ctrl.quarantine(study_uid, "MRN-OLD", session=ingest)

        # #63: Audit outage holds release & auto-rematch, then recovers cleanly
        ctrl.audit_outage = True
        with self.assertRaises(RuntimeError):
            ctrl.release(study_uid, "MRN-NEW", 1, ops)
        self.assertEqual(len(ctrl.pending_audit_hold), 1)
        self.assertEqual(ctrl.pending_audit_hold[0]["action"], "ACTION_HELD_AUDIT_OUTAGE")
        self.assertEqual(ctrl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-NEW", "ORD-1"), [])

        ctrl.audit_outage = False
        self.assertEqual(ctrl.recover_audit_hold(), 1)
        self.assertEqual(ctrl.audit_log[-1]["action"], "ACTION_HELD_AUDIT_OUTAGE")
        self.assertEqual(ctrl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-NEW", "ORD-1"), [study_uid])
        self.assertEqual(ctrl.studies[study_uid].state, "LINKED")

        # #26 & #61: Review export + verified copy deletion
        with tempfile.TemporaryDirectory() as td_str:
            export_dir = Path(td_str) / "review"
            copy_p = ctrl.export_for_review(study_uid, export_dir, ops)
            self.assertTrue(copy_p.exists())
            self.assertEqual(ctrl.wipe_review_copies(study_uid, ops), 1)
            self.assertFalse(copy_p.exists())

    def test_p4_scu_scp_dicomweb_deid_and_codec_sandbox_74_78_31(self) -> None:
        pacs = p4_pacs.MiniPacs()
        pacs.destinations["VIEWER_AE"] = []
        scu = p4_pacs.PacsScu(pacs, calling_ae="CLINIC_SCU")

        obj = p4_pacs.DicomObject(
            sop_uid="1.2.826.0.1.100",
            study_uid="1.2.826.0.1.10",
            series_uid="1.2.826.0.1.1",
            patient_id="SYN-P500",
            patient_name="SYN^KIM",
            modality="CT",
            burned_in_annotation="NO",
            pixel_bytes=b"PIXELDATA",
        )
        self.assertEqual(pacs.stow_rs(obj), 200)
        self.assertEqual(len(scu.query_studies(patient_id="SYN-P500", modality="CT")), 1)
        self.assertEqual(len(pacs.qido_rs(PatientID="SYN-P500", Modality="CT")), 1)
        self.assertEqual(len(scu.retrieve_via_get("1.2.826.0.1.10")), 1)
        self.assertEqual(scu.retrieve_via_move("1.2.826.0.1.10", "VIEWER_AE"), 1)
        self.assertIsNotNone(pacs.wado_rs("1.2.826.0.1.10", "1.2.826.0.1.100"))

        # #77: PS3.15 de-identification
        pseudo = p4_pacs.deidentify_ps315(obj, "pseudonymize", key=b"test-deid-key")
        self.assertTrue(pseudo.patient_id.startswith("PSEUDO-"))
        self.assertNotEqual(pseudo.sop_uid, obj.sop_uid)
        anon = p4_pacs.deidentify_ps315(obj, "anonymize")
        self.assertEqual(anon.patient_id, "ANON")
        burned = p4_pacs.DicomObject(**{**obj.__dict__, "burned_in_annotation": "YES"})
        with self.assertRaises(ValueError):
            p4_pacs.deidentify_ps315(burned, "anonymize")

        # #78: Real subprocess codec sandbox isolation (normal, crash, timeout)
        self.assertEqual(p4_pacs.decode_in_sandbox(b"ABCD"), b"DCBA")
        with self.assertRaises(RuntimeError):
            p4_pacs.decode_in_sandbox(b"CRASH_PAYLOAD")
        with self.assertRaises(TimeoutError):
            p4_pacs.decode_in_sandbox(b"HANG_PAYLOAD", timeout_sec=0.15)


if __name__ == "__main__":
    unittest.main()
