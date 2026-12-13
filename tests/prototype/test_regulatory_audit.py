#!/usr/bin/env python3
"""Tests for Stage 7-A: #65 (safety_class), #106 (unsafe inventory), #68 (coverage traceability matrix)."""

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import salus_regulatory as sr  # noqa: E402


class RegulatoryAuditTests(unittest.TestCase):
    def test_safety_class_dependency_direction_and_class_b_rules(self):
        with tempfile.TemporaryDirectory() as td:
            a = Path(td) / "low.sal"
            b = Path(td) / "high.sal"
            a.write_text("#![safety_class(A)]\nmodule low;\nexport fn helper() {}\n", encoding="utf-8")
            b.write_text(
                "#![safety_class(B)]\nmodule high;\nimport low;\nfn bad() { let _ = x.unwrap(); }\n",
                encoding="utf-8",
            )
            errs = sr.check_safety_profiles([a, b])
            self.assertEqual(len(errs), 2)
            self.assertTrue(any("cannot import lower Class A" in e for e in errs))
            self.assertTrue(any("forbids unwrap/expect/explicit panic" in e for e in errs))

    def test_unsafe_inventory_collects_justified_and_rejects_unjustified(self):
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "ffi.sal"
            f.write_text(
                'module ffi;\n'
                'fn ok() {\n'
                '    #[safety("buffer length checked before copy")]\n'
                '    unsafe { copy(); }\n'
                '}\n'
                'fn bad() {\n'
                '    unsafe { raw(); }\n'
                '}\n',
                encoding="utf-8",
            )
            inv, viol = sr.audit_unsafe_inventory([f])
            self.assertEqual(len(inv), 1)
            self.assertEqual(inv[0]["justification"], "buffer length checked before copy")
            self.assertEqual(len(viol), 1)
            self.assertIn("E_UNSAFE_AUDIT", viol[0])

    def test_coverage_traceability_matrix_links_req_test_and_mir_decisions(self):
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "pump.sal"
            f.write_text(
                'module pump;\n'
                '#[req("SRS-PUMP-012")]\n'
                '#[risk_control("RC-031", hazard = "HAZ-007")]\n'
                'fn check_rate() {}\n'
                '#[test]\n'
                '#[verifies("SRS-PUMP-012", "RC-031")]\n'
                'fn test_check_rate() {}\n',
                encoding="utf-8",
            )
            matrix = sr.build_coverage_traceability_matrix([f], {"check_rate": {"covered": 6, "total": 6}})
            self.assertEqual(len(matrix), 2)
            for row in matrix:
                self.assertTrue(row["complete"])
                self.assertEqual(row["mir_decision_pct"], 100.0)


if __name__ == "__main__":
    unittest.main()
