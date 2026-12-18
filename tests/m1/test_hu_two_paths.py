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
            self.assertEqual(report["paths"][eng]["executed_in_salus"], 42)
            self.assertEqual(report["paths"][eng]["mismatches"], [])
            self.assertEqual(report["paths"][eng]["rejected"], 23)

    def test_salus_engines_reject_non_ct_modality_lut_and_overflow_without_partial_stdout(self) -> None:
        import json

        salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus.is_file():
            self.skipTest("salus prototype binary not built")
        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]

        for extra, pixel_hex, count, expected in (
            ({"modality": "MR"}, "0100", 1, {"status": "outside-scope", "reason": "modality"}),
            ({"modality_lut_sequence": [{"LUTDescriptor": [256, 0, 16]}]}, "0100", 1, {"status": "outside-scope", "reason": "modality-lut"}),
            ({"slope": "1e308"}, "0000ffff", 2, {"status": "invalid", "reason": "hu-range"}),
        ):
            res = compare_engines.evaluate_case(salus, defaults | extra, pixel_hex, count, engines=("mir", "native"))
            for eng in ("mir", "native"):
                self.assertEqual(res[eng], expected, f"{eng}: {extra}")

    def test_archived_linux_x86_64_two_path_evidence(self) -> None:
        import hashlib
        import json

        ev_dir = ROOT / "review" / "m1-hu" / "evidence" / "5fd1439-linux-x86-64"
        env_text = (ev_dir / "env.txt").read_text(encoding="utf-8")
        self.assertIn("arch=x86_64", env_text)
        report = json.loads((ev_dir / "hu-two-paths-42.json").read_text(encoding="utf-8"))
        corpus_sha = hashlib.sha256((ROOT / "review" / "m1-hu" / "corpus.json").read_bytes()).hexdigest()
        self.assertEqual(report["status"], "pass")
        self.assertEqual(report["host"], "Linux-x86_64")
        self.assertEqual(report["corpus_sha256"], corpus_sha)
        self.assertEqual(report["total"], 42)
        for eng in ("mir", "native"):
            self.assertEqual(report["paths"][eng]["matched"], 42)
            self.assertEqual(report["paths"][eng]["mismatches"], [])
            self.assertEqual(report["paths"][eng]["rejected"], 23)


if __name__ == "__main__":
    unittest.main()
