#!/usr/bin/env python3
"""Differential verification tests for M4 imaging gateway reference vs product implementation (#24, #60)."""

from __future__ import annotations

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m4-gateway"))

import diff_verify  # noqa: E402
import m4_reference  # noqa: E402


class M4GatewayDifferentialTests(unittest.TestCase):
    def test_all_8_m4_scenarios_match_independent_reference(self) -> None:
        report = diff_verify.compare_all()
        self.assertEqual(report["status"], "pass", report["mismatches"])
        self.assertEqual(report["total"], 8)
        self.assertEqual(report["matched"], 8)
        self.assertEqual(report["mismatches"], [])

    def test_each_scenario_carries_transition_id_inputs_and_replay_command(self) -> None:
        report = diff_verify.compare_all()
        seen_ids = set()
        for row in report["results"]:
            self.assertTrue(row["scenario_id"].startswith("M4-S"))
            self.assertTrue(row["transition_id"])
            self.assertTrue(row["hazard_id"].startswith("HZ-GW-"))
            self.assertGreater(len(row["inputs"]), 0)
            self.assertIn("--scenario " + row["scenario_id"], row["replay_command"])
            seen_ids.add(row["scenario_id"])
        self.assertEqual(len(seen_ids), len(m4_reference.SCENARIOS))

    def test_single_scenario_replay_filter(self) -> None:
        report = diff_verify.compare_all("M4-S04")
        self.assertEqual(report["status"], "pass")
        self.assertEqual(report["total"], 1)
        self.assertEqual(report["results"][0]["transition_id"], "E1->CRASH->E6")


if __name__ == "__main__":
    unittest.main()
