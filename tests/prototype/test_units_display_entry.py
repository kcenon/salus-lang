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
    def test_unit_help_lists_supported_options_and_exits(self) -> None:
        for option in ("--help", "-h"):
            result = run_salus("units", option)
            self.assertEqual((result.returncode, result.stderr), (0, ""))
            for token in ("dose", "measurement", "--allow-alias", "ml=mL", "mmHg=mm[Hg]", "mcg=ug",
                          "1 invalid input", "2 invalid options"):
                self.assertIn(token, result.stdout)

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
                self.assertEqual(r.stdout, expected + "\n")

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
                self.assertEqual(r.stdout, expected + "\n")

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

        # Forbidden abbreviations rejected (cc, u, IU) and case/compound forms
        for bad in (
            "5 cc", "10 U", "10 u", "100 IU", "250 ml", "120 mmHg",
            "5 CC", "10 Iu", "1 qd", "2 qod", "10 U/mL", "5 IU/L", "20 cc/hr",
            "2\n mg", "1\r mg", "1\r\n\tmg",
        ):
            with self.subTest(bad=bad):
                r_bad = run_salus("units", "parse-entry", bad)
                self.assertEqual(r_bad.returncode, 1)
                self.assertIn("[E_UNIT]", r_bad.stderr)

    def test_cli_rejects_empty_units_and_detached_exponents(self) -> None:
        for unit in ("", "   ", "\t", " \t ", "mg 5", "mg +2", "g\t-2", "kg / m 2", "mm[Hg] 3", "mg\n/h", "\nmg"):
            for args in (("format", "1", unit), ("parse-entry", "1 " + unit)):
                with self.subTest(args=args):
                    result = run_salus("units", *args)
                    self.assertEqual((result.returncode, result.stdout), (1, ""))
                    self.assertIn("[E_UNIT]", result.stderr)

    def test_format_rejects_repeated_kind_instead_of_losing_precision(self) -> None:
        for first, last in (("measurement", "dose"), ("dose", "measurement"), ("dose", "dose")):
            with self.subTest(first=first, last=last):
                for operands in (("5.00", "mg"), ()):
                    result = run_salus("units", "format", "--kind", first, "--kind", last, *operands)
                    self.assertEqual((result.returncode, result.stdout), (2, ""))
                    self.assertIn("--kind", result.stderr)

    def test_numeric_syntax_is_separate_from_option_validation(self) -> None:
        for value in ("--5", "+-1", "+.", "1.", "1..2", "1e5", "nan", "Infinity", "-Infinity"):
            for args in (("format", value, "mg"), ("parse-entry", f"{value} mg")):
                with self.subTest(args=args):
                    result = run_salus("units", *args)
                    self.assertEqual((result.returncode, result.stdout), (1, ""))
                    self.assertIn("[E_UNIT]", result.stderr)

    def test_explicit_dimensionless_compounds_and_decimal_precision(self) -> None:
        for unit in ("1", "kg/m2", "mg / h", "mg / 1", "s-1", "mm[Hg]", "[degF]", "mcg", "%"):
            with self.subTest(unit=unit):
                display = run_salus("units", "format", "+00030.0400", "  " + unit + "\t")
                self.assertEqual((display.returncode, display.stdout, display.stderr), (0, f"30.04 {unit}\n", ""))
                parsed = run_salus("units", "parse-entry", f" +00030.0400\t{unit} ")
                self.assertEqual((parsed.returncode, parsed.stderr), (0, ""))
                self.assertEqual(json.loads(parsed.stdout), {
                    "dose_display": f"30.04 {unit}", "measurement_display": f"30.0400 {unit}", "unit": unit,
                })

    def test_only_requested_aliases_are_applied_to_whole_entries(self) -> None:
        flags = ("--allow-alias", "ml=mL,mmHg=mm[Hg]", "--allow-alias", "mcg=ug")
        for name, unit in (("ml", "mL"), ("mmHg", "mm[Hg]"), ("mcg", "ug"), ("kg", "kg")):
            with self.subTest(name=name):
                parsed = run_salus("units", "parse-entry", *flags, f".0500 {name}")
                self.assertEqual((parsed.returncode, parsed.stderr), (0, ""))
                self.assertEqual(json.loads(parsed.stdout), {
                    "dose_display": f"0.05 {unit}", "measurement_display": f"0.0500 {unit}", "unit": unit,
                })
        for name in ("ml/h", "mmHg", "cc"):
            with self.subTest(name=name):
                bad = run_salus("units", "parse-entry", "--allow-alias", "ml=mL", f"1 {name}")
                self.assertEqual((bad.returncode, bad.stdout), (1, ""))
                self.assertIn("[E_UNIT]", bad.stderr)

    def test_alias_options_are_validated_before_processing_the_entry(self) -> None:
        for spec in ("mg=g", "mcg=mg", "kg/m2=g", "1=%", "ml=kg", "cc=mL", "U=mg", "u=mg",
                     "IU=mg", "x= ", "2=mg", "", "ml", "=mL", "ml=", "ml=mL=g", "ml=mL,",
                     ",ml=mL", "ml=mL,,mcg=ug", "ml=mL,ml=g", "ml=mL,ml=mL", "bad,ml=mL"):
            with self.subTest(spec=spec):
                for entry in ("2 " + spec.partition("=")[0], "3 mg"):
                    result = run_salus("units", "parse-entry", "--allow-alias", spec, entry)
                    self.assertEqual((result.returncode, result.stdout), (2, ""))
                    self.assertIn("--allow-alias", result.stderr)
        for args in (("--allow-alias",), ("--allow-alias", "ml=mL"),
                     ("--allow-alias", "ml=mL", "--allow-alias", "ml=mL", "1 ml")):
            with self.subTest(args=args):
                result = run_salus("units", "parse-entry", *args)
                self.assertEqual((result.returncode, result.stdout), (2, ""))
                self.assertIn("--allow-alias", result.stderr)

    def test_salus_clinical_units_module_three_engines(self) -> None:
        fixture = ROOT / "tests/run/p0-units-display-entry.sal"
        for engine in ("ast", "mir", "native"):
            with self.subTest(engine=engine):
                res = run_salus("run", "--engine", engine, str(fixture))
                self.assertEqual((res.returncode, res.stdout, res.stderr), (0, "", ""))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
