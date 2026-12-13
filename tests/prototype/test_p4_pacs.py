#!/usr/bin/env python3
"""Tests for Stage 8 (P4): #74/#75 (Mini-PACS C-FIND/C-MOVE/C-GET), #76 (DICOMweb),
#77 (PS3.15 pseudonymize vs anonymize + burned-in PHI), #78 (codec subprocess sandbox)."""

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import p4_pacs as p4  # noqa: E402


class P4PacsTests(unittest.TestCase):
    def test_mini_pacs_cfind_cmove_cget_and_dicomweb(self):
        pacs = p4.MiniPacs()
        pacs.destinations["VIEWER_AE"] = []
        obj = p4.DicomObject("1.2.3.1", "1.2.3", "1.2.3.0", "PAT-1", "HONG^GILDONG", "CT", pixel_bytes=b"\x01\x02")
        self.assertEqual(pacs.stow_rs(obj), 200)
        self.assertEqual(len(pacs.c_find(patient_id="PAT-1", modality="CT")), 1)
        self.assertEqual(len(pacs.qido_rs(PatientID="PAT-1", Modality="CT")), 1)
        self.assertEqual(len(pacs.c_get("1.2.3")), 1)
        self.assertEqual(pacs.c_move("1.2.3", "VIEWER_AE"), 1)
        self.assertEqual(len(pacs.destinations["VIEWER_AE"]), 1)
        self.assertIsNotNone(pacs.wado_rs("1.2.3", "1.2.3.1"))

    def test_ps315_pseudonymize_anonymize_and_burned_in_rejection(self):
        obj = p4.DicomObject("1.2.3.1", "1.2.3", "1.2.3.0", "PAT-1", "HONG^GILDONG", "CT")
        key = b"study-pseudo-secret-key"
        p1 = p4.deidentify_ps315(obj, "pseudonymize", key=key)
        p2 = p4.deidentify_ps315(obj, "pseudonymize", key=key)
        self.assertEqual(p1.patient_id, p2.patient_id)
        self.assertTrue(p1.patient_id.startswith("PSEUDO-"))
        self.assertNotIn("PAT-1", p1.patient_id)

        anon = p4.deidentify_ps315(obj, "anonymize")
        self.assertEqual(anon.patient_id, "ANON")
        self.assertEqual(anon.patient_name, "ANONYMOUS")

        burned = p4.DicomObject("1.2.3.2", "1.2.3", "1.2.3.0", "PAT-1", "HONG^GILDONG", "US", burned_in_annotation="YES")
        with self.assertRaises(ValueError):
            p4.deidentify_ps315(burned, "anonymize")

    def test_codec_sandbox_isolates_crash_and_decodes_valid(self):
        self.assertEqual(p4.decode_in_sandbox(b"ABCD"), b"DCBA")
        with self.assertRaises(RuntimeError):
            p4.decode_in_sandbox(b"CRASH_BAD_J2K")


if __name__ == "__main__":
    unittest.main()
