#!/usr/bin/env python3
"""Tests for P5 support lifecycle, CVD/patch policy, and simulated defect drill (#72)."""

from __future__ import annotations

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import cvd_drill  # noqa: E402


class CvdSupportDrillTests(unittest.TestCase):
    def test_security_policy_documents_lifecycle_intake_and_internal_records(self) -> None:
        sec_path = ROOT / "SECURITY.md"
        self.assertTrue(sec_path.is_file())
        text = sec_path.read_text(encoding="utf-8")
        for needle in (
            "Minimum 3 years",
            "48 hours",
            "Private Vulnerability Reporting",
            "sbom.cdx.json",
            "SHA256SUMS",
            "docs/prereg/g4-decision-package.md",
            "tools/cvd_drill.py",
        ):
            self.assertIn(needle, text)

    def test_simulated_defect_drill_end_to_end(self) -> None:
        result = cvd_drill.run_simulated_drill()
        self.assertEqual(result["status"], "pass")
        self.assertEqual(result["defect_id"], "CVD-DRILL-2026-001")
        self.assertLessEqual(result["ack_hours"], 48.0)
        self.assertEqual(result["affected_releases"], ["1.0.0", "1.0.1"])
        self.assertEqual(result["unaffected_releases"], ["1.0.2"])
        self.assertTrue(result["reproducible"])
        self.assertEqual(result["integrity_ok"], "OK")
        self.assertEqual(result["integrity_tampered"], "HALT_AND_QUARANTINE")
        self.assertTrue(result["audit_chain_valid"])
        self.assertEqual(result["audit_events"], 4)

    def test_intake_sla_rejects_late_acknowledgement(self) -> None:
        late = cvd_drill.DefectReport(
            defect_id="CVD-LATE-001",
            component="rustls",
            vulnerable_versions=("0.23.1",),
            fixed_version="0.23.2",
            severity="high",
            reported_utc="2026-12-10T00:00:00Z",
            acknowledged_utc="2026-12-13T01:00:00Z",
            summary="Late ack",
        )
        with self.assertRaises(ValueError) as ctx:
            cvd_drill.validate_intake_sla(late)
        self.assertIn("E_CVD_SLA", str(ctx.exception))


if __name__ == "__main__":
    unittest.main()
