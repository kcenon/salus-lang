#!/usr/bin/env python3
"""Tests for Stage 6-B: #58 (med.dicom), #59 (fsync QuarantineScp), #24 (GatewayJournal crash recovery)."""

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import gateway_journal as gj  # noqa: E402
import med_dicom as md  # noqa: E402


class DicomGatewayTests(unittest.TestCase):
    def test_dicom_korean_charsets_and_lps_ras_frames(self):
        utf8_name = "홍길동^HONG".encode("utf-8")
        self.assertEqual(md.decode_dicom_text(utf8_name, "ISO_IR 192"), "홍길동^HONG")

        euckr_name = b"\x1b$)C" + "김영희".encode("euc-kr") + b"\x1b(B"
        self.assertEqual(md.decode_dicom_text(euckr_name, "ISO 2022 IR 149"), "김영희")
        self.assertEqual(md.decode_dicom_text(euckr_name, "\\ISO 2022 IR 149"), "김영희")
        self.assertEqual(
            md.decode_dicom_text(
                b"\x1b(BHONG^\x1b$)C" + "홍길동".encode("euc-kr") + b"\x1b(B",
                "ISO 2022 IR 6\\ISO 2022 IR 149",
            ),
            "HONG^홍길동",
        )
        with self.assertRaises(ValueError):
            md.decode_dicom_text(b"\x1b$Bbad", "ISO 2022 IR 149")

        with self.assertRaises(ValueError):
            md.decode_dicom_text(b"\xff\xfe", "ISO_IR 192")

        p_lps = md.Point3("Lps", 1.0, 2.0, 3.0)
        p_ras = md.Point3("Ras", -1.0, -2.0, 3.0)
        with self.assertRaises(TypeError):
            p_lps.distance_mm(p_ras)
        self.assertAlmostEqual(p_lps.to_ras().distance_mm(p_ras), 0.0)

    def test_quarantine_scp_echo_store_fsync_and_conflict(self):
        with tempfile.TemporaryDirectory() as td:
            scp = md.QuarantineScp(Path(td) / "quarantine")
            self.assertEqual(scp.handle_c_echo(), 0x0000)

            status, path = scp.handle_c_store("1.2.840.10008.1", b"DICOM_BYTES_A")
            self.assertEqual(status, 0x0000)
            self.assertEqual(path.read_bytes(), b"DICOM_BYTES_A")

            # Identical retransmission succeeds idempotently
            status2, _ = scp.handle_c_store("1.2.840.10008.1", b"DICOM_BYTES_A")
            self.assertEqual(status2, 0x0000)

            # Conflicting payload for same SOP UID rejected (even across restart!)
            status3, _ = scp.handle_c_store("1.2.840.10008.1", b"DICOM_BYTES_CORRUPT")
            self.assertEqual(status3, 0xC000)
            scp_restarted = md.QuarantineScp(Path(td) / "quarantine")
            status4, _ = scp_restarted.handle_c_store("1.2.840.10008.1", b"AFTER_RESTART_TAMPER")
            self.assertEqual(status4, 0xC000)
            self.assertEqual(path.read_bytes(), b"DICOM_BYTES_A")

            for bad_uid in ("BAD_UID", "1.2.03", "1..2", "../1.2"):
                with self.assertRaises(ValueError):
                    scp_restarted.handle_c_store(bad_uid, b"X")

    def test_gateway_journal_crash_recovery_without_duplicate_fhir(self):
        with tempfile.TemporaryDirectory() as td:
            db = Path(td) / "gateway.db"
            fhir_store: dict[str, int] = {}

            def register_fhir(uid: str) -> bool:
                fhir_store[uid] = fhir_store.get(uid, 0) + 1
                return True

            j1 = gj.GatewayJournal(db)
            j1.enqueue_received("1.2.840.99", "1.2.840.99.study")
            with self.assertRaises(SystemExit):
                j1.process_job("1.2.840.99", register_fhir, crash_after_fhir=True)
            j1.close()

            # Restart worker: recovers from REGISTERING using FHIR re-query without duplicate write
            j2 = gj.GatewayJournal(db)
            recovered = j2.recover_in_flight(lambda uid: uid in fhir_store)
            self.assertEqual(recovered, ["1.2.840.99"])
            self.assertEqual(fhir_store["1.2.840.99"], 1)
            self.assertEqual(j2.process_job("1.2.840.99", register_fhir), "DONE")
            self.assertEqual(fhir_store["1.2.840.99"], 1)
            j2.close()


if __name__ == "__main__":
    unittest.main()
