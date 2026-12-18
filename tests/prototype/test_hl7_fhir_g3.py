#!/usr/bin/env python3
"""Tests for Stage 5-E: #50 (med.hl7), #51 (med.fhir), and #56 (A01 fault drill)."""

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import med_hl7_fhir as mhf  # noqa: E402


class Hl7FhirG3Tests(unittest.TestCase):
    SAMPLE_A01 = (
        b"MSH|^~\\&|ADT_APP|HOSP_A|SALUS|GATEWAY|202612071200||ADT^A01|CTL-1001|T|2.5.1\r"
        b"PID|1||SYNTH-001^^^SYNTH^MR||DOE^JANE\r"
    )

    def test_mllp_hl7_parse_and_original_vs_enhanced_ack(self):
        framed = mhf.mllp_frame(self.SAMPLE_A01)
        raw = mhf.mllp_unframe(framed)
        msg = mhf.parse_hl7(raw)
        self.assertEqual(msg.control_id, "CTL-1001")
        self.assertEqual(msg.processing_id, "T")
        self.assertEqual(msg.patient_id, "SYNTH-001^^^SYNTH^MR")

        orig_aa = mhf.build_ack(msg, "AA", enhanced=False).decode("utf-8")
        self.assertIn("MSA|AA|CTL-1001", orig_aa)
        enh_ca = mhf.build_ack(msg, "AA", enhanced=True).decode("utf-8")
        self.assertIn("MSA|CA|CTL-1001", enh_ca)
        orig_ar = mhf.build_ack(msg, "AR", reason="prod-rejected").decode("utf-8")
        self.assertIn("MSA|AR|CTL-1001|prod-rejected", orig_ar)

        with self.assertRaises(ValueError):
            mhf.mllp_unframe(b"bad-frame")

    def test_fhir_modifier_extension_rejected_and_lost_response_recovered(self):
        srv = mhf.InMemoryFhirR4Server()
        bad_res = {
            "resourceType": "Patient",
            "id": "SYNTH-001",
            "modifierExtension": [{"url": "http://example.org/ext/do-not-admit", "valueBoolean": True}],
        }
        with self.assertRaises(ValueError):
            srv.put_patient("SYNTH-001", bad_res)
        self.assertIsNone(srv.get_patient("SYNTH-001"))

        # Fault drill (#56): lost HTTP response after commit recovers cleanly via re-query
        good_res = {"resourceType": "Patient", "id": "SYNTH-001", "active": True}
        srv.drop_next_response = True
        saved, recovered = mhf.upsert_patient_with_recovery(srv, "SYNTH-001", good_res)
        self.assertTrue(saved)
        self.assertTrue(recovered)
        self.assertEqual(len(srv.patients), 1)

    def test_med_hl7_fhir_hardening_edges(self):
        # 1. MLLP smuggled framing bytes rejected on both encode and decode
        with self.assertRaises(ValueError):
            mhf.mllp_frame(b"MSH|1\x0bINJECT")
        with self.assertRaises(ValueError):
            mhf.mllp_frame(b"MSH|1\x1cINJECT")
        with self.assertRaises(ValueError):
            mhf.mllp_unframe(b"\x0bMSH|1\x0bBAD\x1c\x0d")

        # 2. build_ack emits valid 12+ field MSH parseable by parse_hl7 and extracts trigger from 3-part MSH-9
        raw_3part = (
            b"MSH|^~\\&|HIS|HOSP|RIS|PACS|202612071200||ADT^A01^ADT_A01|CTL-3P|D|2.5.1\r"
            b"PID|1||MRN-3P\r"
        )
        msg = mhf.parse_hl7(raw_3part)
        ack_bytes = mhf.build_ack(msg, "AA")
        ack_parsed = mhf.parse_hl7(ack_bytes)
        self.assertEqual(ack_parsed.msg_type, "ACK^A01")
        self.assertEqual(ack_parsed.processing_id, "D")

        # 3. Non-list and nested-list modifierExtension fail closed
        with self.assertRaises(ValueError):
            mhf.check_modifier_extensions({"resourceType": "Patient", "modifierExtension": {"url": "x"}})
        with self.assertRaises(ValueError):
            mhf.check_modifier_extensions({"resourceType": "Patient", "items": [[{"modifierExtension": [{"url": "u"}]}]]})

        # 4. Pre-commit timeout must NOT misreport stale existing record as committed
        srv = mhf.InMemoryFhirR4Server()
        srv.put_patient("P-EXIST", {"resourceType": "Patient", "id": "P-EXIST", "active": False})
        orig_put = srv.put_patient

        def timeout_before_write(pid, resource):
            raise TimeoutError("timed out before reaching server")

        srv.put_patient = timeout_before_write  # type: ignore[assignment]
        saved, recovered = mhf.upsert_patient_with_recovery(
            srv, "P-EXIST", {"resourceType": "Patient", "id": "P-EXIST", "active": True}
        )
        self.assertEqual((saved, recovered), (False, False))
        srv.put_patient = orig_put  # type: ignore[assignment]


if __name__ == "__main__":
    unittest.main()
