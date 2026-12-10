#!/usr/bin/env python3
"""Verify Track M reusable corpora, dictionaries, oracles, and simulators remain independently reproducible (#101)."""

from __future__ import annotations

import pathlib
import subprocess
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class TrackMReproducibilityTests(unittest.TestCase):
    def test_track_m_reusable_assets_and_standalone_commands_present(self) -> None:
        required_files = [
            "review/m1-hu/corpus.json",
            "review/m1-hu/oracle.py",
            "review/m1-hu/compare_engines.py",
            "review/m1-units/corpus.json",
            "review/m1-units/rehearse.py",
            "review/m2-equivalence/compare.py",
            "review/m2-equivalence/rehearse.py",
            "review/m2-equivalence/measure_ack.py",
            "review/m4-gateway/m4_reference.py",
            "review/m4-gateway/diff_verify.py",
            "docs/prereg/m1-readiness.md",
            "docs/prereg/g1-decision-package.md",
        ]
        for rel in required_files:
            path = ROOT / rel
            self.assertTrue(path.is_file(), f"missing Track M asset: {rel}")
            self.assertGreater(path.stat().st_size, 0, f"empty Track M asset: {rel}")

    def test_m1_hu_oracle_and_m4_gateway_reference_run_independently(self) -> None:
        hu_proc = subprocess.run(
            [sys.executable, "-IB", str(ROOT / "review" / "m1-hu" / "oracle.py")],
            capture_output=True,
            text=True,
            timeout=30,
            cwd=ROOT,
        )
        self.assertEqual(hu_proc.returncode, 0, hu_proc.stderr)
        self.assertIn("42/42 matched", hu_proc.stdout)

        m4_proc = subprocess.run(
            [sys.executable, "-IB", str(ROOT / "review" / "m4-gateway" / "diff_verify.py")],
            capture_output=True,
            text=True,
            timeout=30,
            cwd=ROOT,
        )
        self.assertEqual(m4_proc.returncode, 0, m4_proc.stderr)
        self.assertIn('"status": "pass"', m4_proc.stdout)


if __name__ == "__main__":
    unittest.main()
