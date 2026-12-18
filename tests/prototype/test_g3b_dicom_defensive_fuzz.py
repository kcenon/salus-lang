#!/usr/bin/env python3
"""G3b imaging gateway privilege boundary and DICOM input defensive fuzzing tests (#64)."""

from __future__ import annotations

import argparse
import json
import pathlib
import random
import stat
import sys
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "review" / "m1-hu"))

import med_dicom  # noqa: E402
import oracle as hu_oracle  # noqa: E402
import quarantine_cli  # noqa: E402

FUZZ_SEED = 20261210
FUZZ_ITERS = 300


class G3bDicomDefensiveFuzzTests(unittest.TestCase):
    def test_dicom_charset_decoder_rejects_unsupported_and_malformed_bytes(self) -> None:
        for bad_cs in ("ISO_IR 100", "ISO 2022 IR 87", "SHIFT_JIS", "UTF-16", "UNKNOWN"):
            with self.assertRaises(ValueError) as ctx:
                med_dicom.decode_dicom_text(b"hello", bad_cs)
            self.assertIn("E_DICOM_CHARSET", str(ctx.exception))

        rng = random.Random(FUZZ_SEED)
        for cs in ("", "ISO_IR 6", "ISO_IR 192", "ISO 2022 IR 149"):
            for _ in range(FUZZ_ITERS // 3):
                raw = bytes(rng.getrandbits(8) for _ in range(rng.randint(1, 64)))
                try:
                    decoded = med_dicom.decode_dicom_text(raw, cs)
                    self.assertIsInstance(decoded, str)
                except ValueError as exc:
                    self.assertIn("E_DICOM_DECODE", str(exc))

    def test_quarantine_scp_blocks_path_traversal_and_conflicting_sop_overwrite(self) -> None:
        with tempfile.TemporaryDirectory(prefix="g3b-scp-") as tmp:
            store = pathlib.Path(tmp) / "quarantine"
            scp = med_dicom.QuarantineScp(store)
            self.assertEqual(scp.handle_c_echo(), 0x0000)

            for bad_uid in ("", "../escape", "dir/file", "dir\\file", "1.2.3..4", ".."):
                with self.assertRaises(ValueError) as ctx:
                    scp.handle_c_store(bad_uid, b"DICM")
                self.assertIn("E_DICOM_UID", str(ctx.exception))

            status, path = scp.handle_c_store("1.2.840.10008.1", b"ORIGINAL_BYTES")
            self.assertEqual(status, 0x0000)
            self.assertTrue(path.is_file())
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)

            # Duplicate identical payload succeeds idempotently
            status_dup, _ = scp.handle_c_store("1.2.840.10008.1", b"ORIGINAL_BYTES")
            self.assertEqual(status_dup, 0x0000)

            # Conflicting payload for same SOP UID must fail safely (0xC000) and preserve original
            status_conflict, _ = scp.handle_c_store("1.2.840.10008.1", b"TAMPERED_BYTES")
            self.assertEqual(status_conflict, 0xC000)
            self.assertEqual(path.read_bytes(), b"ORIGINAL_BYTES")

    def test_coordinate_frame_mixing_rejected(self) -> None:
        p_lps = med_dicom.Point3("Lps", 10.0, 20.0, 30.0)
        p_ras = med_dicom.Point3("Ras", 10.0, 20.0, 30.0)
        with self.assertRaises(TypeError) as ctx:
            p_lps.distance_mm(p_ras)
        self.assertIn("E_SPACE", str(ctx.exception))
        self.assertAlmostEqual(p_lps.to_ras().distance_mm(p_lps.to_ras()), 0.0)

    def test_quarantine_privilege_boundary_and_audit_outage_hold(self) -> None:
        ctrl = quarantine_cli.QuarantineController()
        ingest = ctrl.issue_session("ingest-svc", "ingest")
        admin = ctrl.issue_session("op1", "admin")
        study_uid = "1.2.840.10008.99"
        ctrl.quarantine(study_uid, "MRN-SEC-1", session=ingest)
        with tempfile.TemporaryDirectory(prefix="g3b-exp-") as tmp:
            export_dir = pathlib.Path(tmp)
            for bad_role in ("guest", "viewer", "clinician", "", "superuser"):
                bad_sess = (
                    quarantine_cli.QuarantineSession("mallory", bad_role, token="")
                    if not bad_role
                    else ctrl.issue_session("mallory", bad_role)
                )
                with self.assertRaises(PermissionError) as ctx:
                    ctrl.release(study_uid, "MRN-NEW", 1, bad_sess)
                self.assertIn("E_OPS_FORGED", str(ctx.exception))
                with self.assertRaises(PermissionError):
                    ctrl.export_for_review(study_uid, export_dir, bad_sess)
                with self.assertRaises(PermissionError):
                    ctrl.wipe_review_copies(study_uid, bad_sess)

            # Audit outage holds all external state transitions (CL-28)
            ctrl.audit_outage = True
            with self.assertRaises(RuntimeError) as ctx:
                ctrl.release(study_uid, "MRN-NEW", 1, admin)
            self.assertIn("E_AUDIT_OUTAGE", str(ctx.exception))
            self.assertEqual(ctrl.studies[study_uid].state, "QUARANTINED")
            self.assertEqual(ctrl.auto_rematch_on_order_or_merge("MRN-SEC-1", "MRN-SURV", "ORD-1"), [])
            self.assertEqual(len(ctrl.pending_audit_hold), 1)
            self.assertEqual(ctrl.pending_audit_hold[0]["action"], "ACTION_HELD_AUDIT_OUTAGE")

            # Recovery logs held attempt explicitly without fabricating committed release
            ctrl.audit_outage = False
            self.assertEqual(ctrl.recover_audit_hold(), 1)
            self.assertEqual(len(ctrl.pending_audit_hold), 0)
            self.assertEqual(ctrl.audit_log[-1]["action"], "ACTION_HELD_AUDIT_OUTAGE")
            self.assertFalse(ctrl.audit_log[-1]["committed"])

    def test_ct_hu_oracle_fuzz_handles_arbitrary_metadata_without_crash(self) -> None:
        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]
        rng = random.Random(FUZZ_SEED + 7)
        for _ in range(FUZZ_ITERS):
            meta = dict(defaults)
            choice = rng.randint(0, 7)
            if choice == 0:
                meta["slope"] = rng.choice(["", "nan", "inf", "1e999", "0", "-0", "1e-500", "abc", "12345678901234567"])
            elif choice == 1:
                meta["intercept"] = rng.choice(["", "inf", "1e500", "1 2", None])
            elif choice == 2:
                meta["stored"] = rng.choice([0, 8, 11, 17, 32, -1])
            elif choice == 3:
                meta["high_bit"] = rng.choice([0, 7, 15, 16, -1])
            elif choice == 4:
                meta["representation"] = rng.choice([-1, 2, 99])
            elif choice == 5:
                meta["padding"] = rng.choice([-99999, 99999, "bad", 12])
                meta["padding_limit"] = rng.choice([10, 99999, None])
            elif choice == 6:
                meta["iod"] = rng.choice(["enhanced-ct", "mr", ""])
            else:
                meta["transfer"] = rng.choice(["explicit-be", "jpeg-2000", ""])

            pixel_hex = rng.choice(["0100", "", "zz", "01", "ffff0000"])
            count = rng.choice([0, 1, 2, -1])
            try:
                res = hu_oracle.convert(meta, pixel_hex, count)
                self.assertEqual(res["status"], "hu")
            except hu_oracle.Rejected as rej:
                self.assertIn(rej.result["status"], ("invalid", "outside-scope"))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report-json", type=pathlib.Path, help="Write fuzzing report JSON to path")
    args, remaining = parser.parse_known_args(argv)

    t0 = time.monotonic()
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(G3bDicomDefensiveFuzzTests)
    result = unittest.TextTestRunner(verbosity=2 if "-v" in remaining else 1).run(suite)
    elapsed_ms = round((time.monotonic() - t0) * 1000.0, 2)

    if args.report_json is not None:
        report = {
            "seed": FUZZ_SEED,
            "fuzz_iterations": FUZZ_ITERS,
            "tests_run": result.testsRun,
            "failures": len(result.failures),
            "errors": len(result.errors),
            "elapsed_ms": elapsed_ms,
        }
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
