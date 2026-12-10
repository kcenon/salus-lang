#!/usr/bin/env python3
"""Differential verification of Salus MIR and Native classic CT HU paths against the 42-case oracle (#25)."""

from __future__ import annotations

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m1-hu"))
import compare_engines  # noqa: E402


class ClassicCtHuTwoPathsTests(unittest.TestCase):
    def test_mir_and_native_match_all_42_classic_ct_hu_cases(self) -> None:
        salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus.is_file():
            self.skipTest("salus prototype binary not built")
        report = compare_engines.run_comparison(salus, engines=("mir", "native"))
        self.assertEqual(report["status"], "pass", report)
        self.assertEqual(report["total"], 42)
        for eng in ("mir", "native"):
            self.assertEqual(report["paths"][eng]["matched"], 42)
            self.assertEqual(report["paths"][eng]["mismatches"], [])
            self.assertEqual(report["paths"][eng]["rejected"], 23)


if __name__ == "__main__":
    unittest.main()
