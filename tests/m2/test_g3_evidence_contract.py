#!/usr/bin/env python3
"""Contract checks for Linux x86-64 G3 A01 equivalence (#21) and ANO-003 250 ms ACK evidence (#12)."""

from __future__ import annotations

import json
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
EVIDENCE_DIR = ROOT / "review" / "m2-equivalence" / "evidence" / "4b3ec05-linux-x86-64"


class G3LinuxEvidenceContractTests(unittest.TestCase):
    def test_env_records_linux_x86_64_and_rust_toolchain(self) -> None:
        env_map: dict[str, str] = {}
        for line in (EVIDENCE_DIR / "env.txt").read_text(encoding="utf-8").splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                env_map[k.strip()] = v.strip()
        for key in ("commit", "arch", "kernel", "mem_kb", "clang", "rustc", "python"):
            self.assertTrue(env_map.get(key), f"missing {key} in env.txt")
        self.assertEqual(env_map["arch"], "x86_64")

    def test_both_a01_cases_equivalent_against_expected_and_rust(self) -> None:
        for fname in ("a01-training-admission.json", "a01-retry-and-rejection.json"):
            data = json.loads((EVIDENCE_DIR / fname).read_text(encoding="utf-8"))
            self.assertEqual(data["status"], "equivalent", fname)
            for eng in ("rust", "ast", "mir", "native"):
                self.assertEqual(data["expected"][eng]["status"], "equivalent", f"{fname}:{eng}")
                self.assertEqual(data["expected"][eng]["differences"], [], f"{fname}:{eng}")
            for eng in ("ast", "mir", "native"):
                self.assertEqual(data["against_rust"][eng]["status"], "equivalent", f"{fname}:vs-rust:{eng}")
                self.assertEqual(data["against_rust"][eng]["differences"], [], f"{fname}:vs-rust:{eng}")

    def test_ano_003_250ms_ack_summary_and_raw_jsonl(self) -> None:
        summary = json.loads((EVIDENCE_DIR / "ack-summary.json").read_text(encoding="utf-8"))
        self.assertEqual(summary["host"], "Linux-x86_64")
        self.assertEqual(summary["deadline_ms"], 250)
        self.assertEqual(summary["engines"], ["rust", "ast", "mir", "native"])
        totals = summary["totals"]
        self.assertEqual(totals["attempts"], 80)
        self.assertEqual(totals["completed"], 80)
        self.assertEqual(totals["ack_timeouts"], 0)
        self.assertEqual(totals["build_failures"], 0)
        self.assertEqual(totals["aborted"], 0)
        self.assertEqual(totals["total_acks"], 360)
        for case_name, expected_acks in (("training-admission", 10), ("retry-and-rejection", 80)):
            for eng in ("rust", "ast", "mir", "native"):
                bucket = summary["cases"][case_name][eng]
                self.assertEqual(bucket["attempts"], 10)
                self.assertEqual(bucket["completed"], 10)
                self.assertEqual(bucket["ack_timeouts"], 0)
                self.assertEqual(bucket["total_acks"], expected_acks)
                self.assertLess(bucket["max_ack_ms"], 250.0)
        raw_lines = [
            line for line in (EVIDENCE_DIR / "ack-measure.jsonl").read_text(encoding="utf-8").splitlines() if line.strip()
        ]
        self.assertEqual(len(raw_lines), 20)


if __name__ == "__main__":
    unittest.main()
