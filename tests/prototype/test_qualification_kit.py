#!/usr/bin/env python3
"""Tests for Safety Manual and executable Tool Qualification Kit (#71, #27)."""

from __future__ import annotations

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import qualification_kit  # noqa: E402


class QualificationKitTests(unittest.TestCase):
    def test_safety_manual_covers_class_ab_scope_tcb_and_limitations(self) -> None:
        manual = ROOT / "docs" / "safety-manual.md"
        self.assertTrue(manual.is_file())
        text = manual.read_text(encoding="utf-8")
        for needle in (
            "IEC 62304 Class A and Class B",
            "pre-qualification prototype toolchain",
            "no claim of regulatory compliance",
            "Trusted Computing Base",
            "not measured",
            "tools/qualification_kit.py",
            "SECURITY.md",
        ):
            self.assertIn(needle, text)
        self.assertRegex(text, r"Out of Scope[^\n]*IEC 62304 Class C[^\n]*hard real-time")

    def test_qualification_kit_executes_on_sample_class_b_product(self) -> None:
        report = qualification_kit.run_qualification_kit()
        self.assertEqual(report["status"], "pass", report)
        self.assertEqual(report["profile_errors"], [])
        self.assertEqual(report["unsafe_violations"], [])
        self.assertEqual(report["traceability_rows"], 2)
        self.assertTrue(report["non_release_refused"])
        self.assertIn("provenance.json", report["evidence_files"])
        self.assertIn("sbom.cdx.json", report["evidence_files"])
        self.assertIn("traceability.json", report["evidence_files"])
        self.assertIn("unsafe-audit.json", report["evidence_files"])
        self.assertIn("usability/handoff.json", report["evidence_files"])


if __name__ == "__main__":
    unittest.main()
