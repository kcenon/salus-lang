#!/usr/bin/env python3
"""Tests for #22: M2 FHIR A08 patient update and A40 patient merge."""

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import m2_adt_a08_a40 as m2  # noqa: E402


class M2A08A40Tests(unittest.TestCase):
    def test_a08_updates_patient_and_bumps_version(self):
        ledger = m2.FhirPatientLedger()
        p = ledger.apply_a01("P-100", "SYNTH^MR", "KIM^MIN")
        self.assertEqual(p.version, 1)
        updated = ledger.apply_a08("P-100", "SYNTH^MR", "KIM^MINSU")
        self.assertEqual(updated.name, "KIM^MINSU")
        self.assertEqual(updated.version, 2)
        self.assertEqual(ledger.audit[-1]["event"], "ADT_A08")

    def test_a40_merges_subsumed_into_survivor_and_is_idempotent(self):
        ledger = m2.FhirPatientLedger()
        ledger.apply_a01("P-SURV", "SYNTH^MR", "LEE^HANA")
        ledger.apply_a01("P-OLD", "SYNTH^MR", "LEE^HANA")
        surv = ledger.apply_a40("P-SURV", "P-OLD", "SYNTH^MR")
        self.assertEqual(surv.mrn, "P-SURV")
        self.assertEqual(surv.version, 2)
        self.assertFalse(ledger.patients["P-OLD"].active)
        self.assertEqual(ledger.resolve_survivor("P-OLD").mrn, "P-SURV")

        # Duplicate A40 is idempotent
        surv2 = ledger.apply_a40("P-SURV", "P-OLD", "SYNTH^MR")
        self.assertEqual(surv2.version, 2)

        # Self-merge rejected
        with self.assertRaises(ValueError):
            ledger.apply_a40("P-SURV", "P-SURV", "SYNTH^MR")


if __name__ == "__main__":
    unittest.main()
