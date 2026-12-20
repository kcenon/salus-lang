#!/usr/bin/env python3
"""Tests for P5 support lifecycle, CVD/patch policy, and real SOUP/SBOM defect drill (#72, #485)."""

from __future__ import annotations

import os
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import cvd_drill  # noqa: E402

SALUS = (
    pathlib.Path(sys.argv[1])
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
    else pathlib.Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus"))
)


class CvdSupportDrillTests(unittest.TestCase):
    def test_security_policy_documents_lifecycle_intake_and_internal_records(self) -> None:
        sec_path = ROOT / "SECURITY.md"
        self.assertTrue(sec_path.is_file())
        text = sec_path.read_text(encoding="utf-8")
        for needle in (
            "Minimum 3 years",
            "48 hours",
            "90 days",
            "72 hours",
            "SOUP_REVIEW_CADENCE_DAYS = 90",
            "MAX_SOUP_TRIAGE_HOURS = 72",
            "Private Vulnerability Reporting",
            "sbom.cdx.json",
            "SHA256SUMS",
            "docs/prereg/g4-decision-package.md",
            "tools/cvd_drill.py",
        ):
            self.assertIn(needle, text)

    def test_simulated_defect_drill_end_to_end(self) -> None:
        result = cvd_drill.run_simulated_drill(salus_path=SALUS)
        self.assertEqual(result["status"], "pass")
        self.assertEqual(result["defect_id"], "CVD-DRILL-2026-001")
        self.assertEqual(result["component"], "kcenon/network_system")
        self.assertGreaterEqual(result["ack_hours"], 0.0)
        self.assertLessEqual(result["ack_hours"], 48.0)
        self.assertGreaterEqual(result["elapsed_seconds"], 0.0)
        self.assertEqual(result["affected_releases"], ["1.0.1"])
        self.assertEqual(result["unaffected_releases"], ["1.0.2"])
        self.assertTrue(result["reproducible"])
        self.assertEqual(result["integrity_ok"], "OK")
        self.assertEqual(result["integrity_prepatch"], "HALT_AND_QUARANTINE")
        self.assertEqual(result["integrity_tampered"], "HALT_AND_QUARANTINE")
        self.assertTrue(result["audit_chain_valid"])
        self.assertEqual(result["audit_events"], 4)

        self.assertNotIn("rustls", result["sbom_components"])
        self.assertIn("kcenon/network_system", result["sbom_diff"]["changed"])
        self.assertTrue(result["provenance_diff"]["source_digest_changed"])
        self.assertTrue(result["provenance_diff"]["mir_digest_changed"])
        self.assertTrue(result["provenance_diff"]["binary_digest_changed"])
        self.assertTrue(result["provenance_diff"]["kcenon_lock_digest_changed"])

        runtime_drill = result["runtime_soup_drill"]
        self.assertEqual(runtime_drill["linked_component"], "monocypher")
        self.assertEqual(runtime_drill["baseline_version"], "4.0.3")
        self.assertEqual(len(runtime_drill["monocypher_sha256"]), 64)
        self.assertEqual(runtime_drill["kcenon_repo_count"], 9)
        self.assertTrue(
            {"monocypher", "openssl", "sqlite3", "kcenon"}.issubset(runtime_drill["verified_components"])
        )
        self.assertGreaterEqual(runtime_drill["soup_triage_hours"], 0.0)
        self.assertLessEqual(runtime_drill["soup_triage_hours"], 72.0)
        self.assertEqual(runtime_drill["review_cadence_days"], 90)
        self.assertEqual(runtime_drill["affected_releases"], ["1.0.1"])
        self.assertEqual(runtime_drill["unaffected_releases"], ["1.0.2"])

    def test_soup_triage_sla_rejects_late_triage_and_negative_skew(self) -> None:
        with self.assertRaisesRegex(ValueError, "E_SOUP_TRIAGE_SLA"):
            cvd_drill.validate_soup_triage_sla("2026-12-10T00:00:00Z", "2026-12-14T00:01:00Z")
        with self.assertRaisesRegex(ValueError, "E_SOUP_TRIAGE_SLA"):
            cvd_drill.validate_soup_triage_sla("2026-12-10T01:00:00Z", "2026-12-10T00:59:00Z")

    def test_intake_sla_rejects_late_acknowledgement_and_negative_skew(self) -> None:
        late = cvd_drill.DefectReport(
            defect_id="CVD-LATE-001",
            component="kcenon/network_system",
            vulnerable_versions=("0" * 40,),
            fixed_version="f" * 40,
            severity="high",
            reported_utc="2026-12-10T00:00:00Z",
            acknowledged_utc="2026-12-13T01:00:00Z",
            summary="Late ack",
        )
        with self.assertRaisesRegex(ValueError, "E_CVD_SLA"):
            cvd_drill.validate_intake_sla(late)

        skewed = cvd_drill.DefectReport(
            defect_id="CVD-SKEW-001",
            component="kcenon/network_system",
            vulnerable_versions=("0" * 40,),
            fixed_version="f" * 40,
            severity="high",
            reported_utc="2026-12-10T01:00:00Z",
            acknowledged_utc="2026-12-10T00:59:00Z",
            summary="Negative clock skew",
        )
        with self.assertRaisesRegex(ValueError, "E_CVD_SLA"):
            cvd_drill.validate_intake_sla(skewed)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
