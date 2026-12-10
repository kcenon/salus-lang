#!/usr/bin/env python3
"""Unit and integration tests for M2 per-request 250 ms ACK measurement (#12, #21)."""

from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m2-equivalence"))
import measure_ack  # noqa: E402


class AckMeasureSummaryTests(unittest.TestCase):
    def test_summarize_all_equivalent_trials_and_percentiles(self) -> None:
        rows = [
            {
                "repeat": 1,
                "case": "training-admission",
                "engines": ["rust", "ast", "mir", "native"],
                "exit_code": 0,
                "report": {
                    "status": "equivalent",
                    "expected": {
                        "rust": {"status": "equivalent", "differences": []},
                        "ast": {"status": "equivalent", "differences": []},
                        "mir": {"status": "equivalent", "differences": []},
                        "native": {"status": "equivalent", "differences": []},
                    },
                    "ack_timing": {
                        "deadline_ms": 250,
                        "transport": "tcp",
                        "elapsed_ns": {
                            "rust": [10_000_000, 20_000_000],
                            "ast": [15_000_000, 25_000_000],
                            "mir": [12_000_000, 18_000_000],
                            "native": [5_000_000, 8_000_000],
                        },
                    },
                },
            },
            {
                "repeat": 1,
                "case": "retry-and-rejection",
                "engines": ["rust", "ast", "mir", "native"],
                "exit_code": 0,
                "report": {
                    "status": "equivalent",
                    "expected": {
                        "rust": {"status": "equivalent", "differences": []},
                        "ast": {"status": "equivalent", "differences": []},
                        "mir": {"status": "equivalent", "differences": []},
                        "native": {"status": "equivalent", "differences": []},
                    },
                    "ack_timing": {
                        "deadline_ms": 250,
                        "transport": "tcp",
                        "elapsed_ns": {
                            "rust": [11_000_000, 22_000_000, 33_000_000],
                            "ast": [14_000_000, 24_000_000, 34_000_000],
                            "mir": [13_000_000, 23_000_000, 31_000_000],
                            "native": [6_000_000, 9_000_000, 12_000_000],
                        },
                    },
                },
            },
        ]
        summary = measure_ack.summarize_rows(rows, deadline_ms=250)
        self.assertEqual(summary["totals"]["attempts"], 8)
        self.assertEqual(summary["totals"]["completed"], 8)
        self.assertEqual(summary["totals"]["ack_timeouts"], 0)
        self.assertEqual(summary["totals"]["build_failures"], 0)
        self.assertEqual(summary["totals"]["aborted"], 0)
        self.assertEqual(summary["totals"]["total_acks"], 20)
        self.assertEqual(summary["cases"]["retry-and-rejection"]["native"]["max_ack_ms"], 12.0)

    def test_distinguishes_ack_timeout_build_failure_and_aborted(self) -> None:
        rows = [
            {
                "repeat": 1,
                "case": "retry-and-rejection",
                "engines": ["rust", "ast", "mir", "native"],
                "exit_code": 2,
                "report": {
                    "status": "incomparable",
                    "expected": {
                        "rust": {"status": "incomparable", "reason": "build_failed"},
                        "ast": {"status": "equivalent", "differences": []},
                        "mir": {"status": "incomparable", "reason": "processor_timeout"},
                        "native": {
                            "status": "incomparable",
                            "reason": "ack_timeout",
                            "ack_timeout": {
                                "request_index": 3,
                                "stage": "fhir_post",
                                "elapsed_ns": 265_000_000,
                                "deadline_ms": 250,
                            },
                        },
                    },
                },
            },
            {
                "repeat": 2,
                "case": "training-admission",
                "engines": ["rust", "ast", "mir", "native"],
                "exit_code": None,
                "harness_error": "launcher_timeout",
            },
        ]
        summary = measure_ack.summarize_rows(rows, deadline_ms=250)
        rr = summary["cases"]["retry-and-rejection"]
        self.assertEqual(rr["rust"]["build_failures"], 1)
        self.assertEqual(rr["rust"]["ack_timeouts"], 0)
        self.assertEqual(rr["ast"]["completed"], 1)
        self.assertEqual(rr["mir"]["aborted"], 1)
        self.assertEqual(rr["mir"]["abort_reasons"]["processor_timeout"], 1)
        self.assertEqual(rr["native"]["ack_timeouts"], 1)
        self.assertEqual(len(rr["native"]["timeout_events"]), 1)
        self.assertEqual(rr["native"]["timeout_events"][0]["details"]["request_index"], 3)
        self.assertEqual(rr["native"]["timeout_events"][0]["details"]["stage"], "fhir_post")

        ta = summary["cases"]["training-admission"]
        for eng in ("rust", "ast", "mir", "native"):
            self.assertEqual(ta[eng]["aborted"], 1)
            self.assertEqual(ta[eng]["abort_reasons"]["launcher_timeout"], 1)

    def test_live_single_repeat_salus_native_and_mir_pipeline(self) -> None:
        salus_bin = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus_bin.is_file():
            self.skipTest("salus prototype binary not built")
        with tempfile.TemporaryDirectory() as tmp:
            raw = pathlib.Path(tmp) / "raw.jsonl"
            out = pathlib.Path(tmp) / "summary.json"
            rc = measure_ack.main(
                [
                    "--repeats",
                    "1",
                    "--engines",
                    "mir,native",
                    "--ack-deadline-ms",
                    "2000",
                    "--salus",
                    str(salus_bin),
                    "--raw-jsonl",
                    str(raw),
                    "--summary-out",
                    str(out),
                    "--fail-on-error",
                ]
            )
            self.assertEqual(rc, 0)
            self.assertTrue(raw.is_file())
            self.assertTrue(out.is_file())
            import json

            summary = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(summary["totals"]["attempts"], 4)
            self.assertEqual(summary["totals"]["completed"], 4)
            self.assertEqual(summary["totals"]["ack_timeouts"], 0)
            self.assertEqual(summary["totals"]["build_failures"], 0)
            self.assertEqual(summary["totals"]["aborted"], 0)
            self.assertEqual(summary["totals"]["total_acks"], 18)


if __name__ == "__main__":
    unittest.main()
