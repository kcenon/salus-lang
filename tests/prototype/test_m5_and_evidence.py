#!/usr/bin/env python3
"""Tests for #27 (release-only evidence packager G4 6).

M5 volume geometry validation (#28) is verified across AST, MIR, and Native engines in
tests/run/declarative/volume_series_validation.sal and tests/prototype/test_volume_3d_acceptance.py.
"""

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import salus_evidence as se  # noqa: E402


class M5AndEvidenceTests(unittest.TestCase):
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
                provenance={
                    "schema": "salus.provenance.v1",
                    "profile": "release",
                    "reproducible": True,
                    "host_release_comparison": "match",
                    "binary_digest": "a" * 64,
                },
                sbom={"bomFormat": "CycloneDX", "specVersion": "1.5"},
                traceability_matrix=[{"id": "SRS-A01-01", "complete": True}],
                unsafe_inventory=[],
                usability_notes={"formative_usability": "not measured"},
            )
            data = json.loads(manifest.read_text(encoding="utf-8"))
            self.assertEqual(data["profile"], "release")
            self.assertEqual(data["safety_class"], "B")
            self.assertIn("file_sha256", data)
            self.assertEqual(set(data["file_sha256"]), set(data["files"]))
            for rel in data["files"]:
                self.assertTrue((out / rel).is_file(), f"missing {rel}")
                self.assertEqual(len(data["file_sha256"][rel]), 64)


if __name__ == "__main__":
    unittest.main()
