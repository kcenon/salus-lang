#!/usr/bin/env python3
"""Tests for Stage 7-C: #28 (M5 volume corpus) and #27 (release evidence packager G4 ⑥)."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import m5_volume_corpus as m5  # noqa: E402
import salus_evidence as se  # noqa: E402


class M5AndEvidenceTests(unittest.TestCase):
    def test_m5_volume_corpus_valid_and_geometry_defects(self):
        # Out-of-order IPP slices sort cleanly and pass
        valid = [m5.CtSlice(3, 2.0), m5.CtSlice(1, 0.0), m5.CtSlice(2, 1.0)]
        self.assertEqual(m5.validate_volume_series(valid), [])

        # Missing slice detected
        missing = [m5.CtSlice(1, 0.0), m5.CtSlice(2, 1.0), m5.CtSlice(4, 3.0)]
        errs_miss = m5.validate_volume_series(missing)
        self.assertTrue(any("E_VOL_MISSING_SLICE" in e for e in errs_miss))

        # Gantry tilt detected
        tilted = [m5.CtSlice(1, 0.0, 5.0), m5.CtSlice(2, 1.0, 5.0), m5.CtSlice(3, 2.0, 5.0)]
        errs_tilt = m5.validate_volume_series(tilted)
        self.assertTrue(any("E_VOL_GANTRY_TILT" in e for e in errs_tilt))

        # Spacing deviation detected
        uneven = [m5.CtSlice(1, 0.0), m5.CtSlice(2, 1.25), m5.CtSlice(3, 2.25)]
        errs_sp = m5.validate_volume_series(uneven)
        self.assertTrue(any("E_VOL_SPACING" in e for e in errs_sp))

    def test_release_evidence_accepts_release_and_refuses_non_release_profiles(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "evidence"
            for bad_profile in ("debug", "demo", "test"):
                with self.assertRaises(ValueError):
                    se.build_evidence_package(
                        out, "salus-a01-gateway", "B", bad_profile,
                        provenance={}, sbom={}, traceability_matrix=[], unsafe_inventory=[], usability_notes={},
                    )

            current = {"profile": "release", "schema": "salus.provenance.v1"}
            for provenance in ({}, {"profile": "debug"}, {"profile": "release"}, current,
                               {**current, "schema": "unknown"}, {**current, "reproducible": False},
                               {**current, "reproducible": True, "host_release_comparison": "mismatch"},
                               {**current, "schema": "salus-provenance-v1", "host_release_comparison": "mismatch"}):
                with self.assertRaisesRegex(ValueError, "E_EVIDENCE_PROFILE"):
                    se.build_evidence_package(out, "sample", "B", "release", provenance, {}, [], [], {})
                self.assertFalse(out.exists())

            manifest = se.build_evidence_package(
                out,
                product_name="salus-a01-gateway",
                safety_class="B",
                profile="release",
                provenance={"schema": "salus-provenance-v1", "profile": "release"},
                sbom={"bomFormat": "CycloneDX", "specVersion": "1.5"},
                traceability_matrix=[{"id": "SRS-A01-01", "complete": True}],
                unsafe_inventory=[],
                usability_notes={"formative_user_study": "측정하지 않음 (2026-12-06 #19)"},
            )
            data = json.loads(manifest.read_text(encoding="utf-8"))
            self.assertEqual(data["profile"], "release")
            self.assertEqual(data["safety_class"], "B")
            for rel in data["files"]:
                self.assertTrue((out / rel).is_file(), f"missing {rel}")


if __name__ == "__main__":
    unittest.main()
