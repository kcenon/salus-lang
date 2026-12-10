"""Tests for #30: clinical med.units display rules (leading/trailing zero, FHIR/DICOM precision) and explicit-unit parse_entry."""
from __future__ import annotations

import json
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestUnitsDisplayEntry(unittest.TestCase):
    def test_dose_display_enforces_leading_zero_and_strips_trailing_zero(self) -> None:
        cases = [
            (".5", "mg", "0.5 mg"),
            ("5.0", "mg", "5 mg"),
            ("5.00", "mL", "5 mL"),
            ("0.250", "mg", "0.25 mg"),
            ("00.50", "g", "0.5 g"),
        ]
        for val, unit, expected in cases:
            with self.subTest(val=val, unit=unit):
                r = run_salus("units", "format", "--kind", "dose", val, unit)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stdout.strip(), expected)

    def test_measurement_display_preserves_fhir_dicom_source_precision(self) -> None:
        cases = [
            ("120.00", "mm", "120.00 mm"),
            ("0.50", "mL", "0.50 mL"),
            (".50", "mL", "0.50 mL"),
            ("37.0", "Cel", "37.0 Cel"),
        ]
        for val, unit, expected in cases:
            with self.subTest(val=val, unit=unit):
                r = run_salus("units", "format", "--kind", "measurement", val, unit)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stdout.strip(), expected)

    def test_parse_entry_requires_explicit_unit_and_rejects_forbidden_abbreviations(self) -> None:
        r_ok = run_salus("units", "parse-entry", "0.50 mg")
        self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
        data = json.loads(r_ok.stdout)
        self.assertEqual(data["dose_display"], "0.5 mg")
        self.assertEqual(data["measurement_display"], "0.50 mg")

        r_alias = run_salus("units", "parse-entry", "--allow-alias", "ml=mL", "10.0 ml")
        self.assertEqual(r_alias.returncode, 0, r_alias.stderr)
        self.assertEqual(json.loads(r_alias.stdout)["dose_display"], "10 mL")

        # Missing unit rejected
        r_missing = run_salus("units", "parse-entry", "500")
        self.assertEqual(r_missing.returncode, 1)
        self.assertIn("[E_UNIT]", r_missing.stderr)
        self.assertIn("missing explicit unit", r_missing.stderr)

        # Forbidden abbreviations rejected (cc, u, IU)
        for bad in ("5 cc", "10 u", "100 IU", "250 ml"):
            with self.subTest(bad=bad):
                r_bad = run_salus("units", "parse-entry", bad)
                self.assertEqual(r_bad.returncode, 1)
                self.assertIn("[E_UNIT]", r_bad.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
