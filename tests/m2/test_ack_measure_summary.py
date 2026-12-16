#!/usr/bin/env python3
"""Unit and integration tests for M2 per-request 250 ms ACK measurement (#12, #21)."""

from __future__ import annotations

import contextlib
import copy
import io
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m2-equivalence"))
import measure_ack  # noqa: E402


class AckMeasureSummaryTests(unittest.TestCase):
    @staticmethod
    def completed_rows():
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
                            "rust": [10_000_000],
                            "ast": [15_000_000],
                            "mir": [12_000_000],
                            "native": [5_000_000],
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
                            "rust": [11_000_000, 22_000_000, 33_000_000, 11_000_000] * 2,
                            "ast": [14_000_000, 24_000_000, 34_000_000, 14_000_000] * 2,
                            "mir": [13_000_000, 23_000_000, 31_000_000, 13_000_000] * 2,
                            "native": [6_000_000, 9_000_000, 12_000_000, 6_000_000] * 2,
                        },
                    },
                },
            },
        ]
        for row in rows:
            row["report"]["against_rust"] = {
                eng: {"status": "equivalent", "differences": []} for eng in ("ast", "mir", "native")
            }
        return rows

    def test_summarize_all_equivalent_trials_and_percentiles(self) -> None:
        summary = measure_ack.summarize_rows(self.completed_rows(), deadline_ms=250)
        self.assertEqual(summary["totals"]["attempts"], 8)
        self.assertEqual(summary["totals"]["completed"], 8)
        self.assertEqual(summary["totals"]["ack_timeouts"], 0)
        self.assertEqual(summary["totals"]["build_failures"], 0)
        self.assertEqual(summary["totals"]["aborted"], 0)
        self.assertEqual(summary["totals"]["total_acks"], 36)
        self.assertEqual(summary["cases"]["retry-and-rejection"]["native"]["max_ack_ms"], 12.0)
        self.assertEqual(summary["cases"]["retry-and-rejection"]["native"]["p95_ack_ms"], 12.0)

    def test_invalid_engine_selection_cannot_generate_an_empty_or_duplicate_pass(self) -> None:
        for selection in ("", " ", ",", "mir,", "rust,rust", "ast, mir,ast"):
            with self.subTest(selection=selection), mock.patch.object(measure_ack, "run_trial") as launch:
                with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                    measure_ack.main(["--engines", selection, "--fail-on-error"])
                self.assertEqual(error.exception.code, 2)
                launch.assert_not_called()

    def test_prebuilt_workers_must_match_selected_engines(self) -> None:
        for option in ("--processor", "--native-processor"):
            with self.subTest(option=option), mock.patch.object(measure_ack, "run_trial") as launch:
                with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                    measure_ack.main(["--engines", "mir", option, "unused"])
                self.assertEqual(error.exception.code, 2)
                launch.assert_not_called()

    def test_exact_deadline_is_inclusive_and_failed_launches_never_pass(self) -> None:
        row = self.completed_rows()[0]
        row["report"]["ack_timing"]["elapsed_ns"]["mir"] = [250_000_000]
        self.assertEqual(measure_ack.summarize_rows([row])["totals"]["completed"], 4)
        for change in ({"exit_code": -9}, {"exit_code": False}, {"engines": []}, {"engines": ["mir", "mir"]}):
            with self.subTest(change=change):
                totals = measure_ack.summarize_rows([{**row, **change}])["totals"]
                self.assertEqual((totals["completed"], totals["aborted"]), (0, 4))

    def test_full_engine_set_always_requests_rust_comparison(self) -> None:
        with mock.patch.object(measure_ack, "run_trial", side_effect=self.completed_rows()) as launch:
            with contextlib.redirect_stdout(io.StringIO()):
                rc = measure_ack.main(["--engines", "native,rust,mir,ast", "--repeats", "1", "--fail-on-error"])
        self.assertEqual(rc, 0)
        self.assertEqual(launch.call_args.kwargs["engines"], measure_ack.ALL_ENGINES)

    def test_missing_or_inconsistent_evidence_fails_the_gate(self) -> None:
        baseline = self.completed_rows()
        for label, change in (
            ("empty samples", lambda r: r["ack_timing"]["elapsed_ns"].update(ast=[])),
            ("failure diagnostics", lambda r: r.update(validated_ack_ns={"ast": [1]})),
            ("missing sample", lambda r: r["ack_timing"]["elapsed_ns"]["native"].pop()),
            ("over deadline", lambda r: r["ack_timing"]["elapsed_ns"].update(ast=[250_000_001] * 8)),
            ("boolean", lambda r: r["ack_timing"]["elapsed_ns"].update(mir=[False] * 8)),
            ("missing engine", lambda r: r["expected"].pop("rust")),
            ("rust mismatch", lambda r: r["against_rust"]["ast"].update(differences=["acks"])),
            ("transport", lambda r: r["ack_timing"].update(transport="pipe")),
            ("deadline", lambda r: r["ack_timing"].update(deadline_ms=300)),
        ):
            rows = copy.deepcopy(baseline)
            change(rows[1]["report"])
            with self.subTest(label=label), mock.patch.object(measure_ack, "run_trial", side_effect=rows):
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    self.assertEqual(measure_ack.main(["--repeats", "1", "--fail-on-error"]), 1)
                totals = json.loads(out.getvalue())["totals"]
                self.assertEqual((totals["completed"], totals["aborted"]), (4, 4))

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

    def test_each_launch_uses_a_fresh_journal_and_keeps_failure_samples_out_of_totals(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            marker = root / "existing"
            marker.write_text("keep")
            seen = set()

            def launch(cmd, **kwargs):
                location = pathlib.Path(cmd[cmd.index("--state-dir") + 1])
                self.assertEqual(location.parent, root)
                self.assertTrue(location.is_dir())
                self.assertEqual(list(location.iterdir()), [])
                self.assertNotIn(location, seen)
                seen.add(location)
                (location / "data").write_text("trial")
                engine = cmd[cmd.index("--engine") + 1]
                if engine == "mir":
                    result = {"status": "equivalent", "differences": [],
                              "ack_timing": {"deadline_ms": 250, "transport": "tcp",
                                             "elapsed_ns": {"mir": [20] * 8}}}
                    return mock.Mock(returncode=0, stdout=json.dumps(result))
                result = {"status": "incomparable", "reason": "ack_timeout",
                          "ack_timeout": {"request_ordinal": 3}, "validated_ack_ns": {"native": [10, 11]}}
                return mock.Mock(returncode=2, stdout=json.dumps(result))

            engines = ("mir", "native")
            with mock.patch.object(measure_ack.subprocess, "run", side_effect=launch):
                rows = [measure_ack.run_trial("retry-and-rejection", repeat, engines=engines, deadline_ms=250,
                                              timeout_s=5, salus=None, trace_receiver=True, journal_root=root)
                        for repeat in (1, 2)]
            self.assertEqual(len(seen), 4)
            self.assertEqual(list(root.iterdir()), [marker])
            for row in rows:
                self.assertEqual(row["exit_code"], 2)
                self.assertEqual(row["report"]["validated_ack_ns"], {"mir": [20] * 8, "native": [10, 11]})
            totals = measure_ack.summarize_rows(rows, engines=engines)["totals"]
            self.assertEqual((totals["completed"], totals["ack_timeouts"], totals["total_acks"]), (2, 2, 16))
            for key, value, code in (("validated_ack_ns", None, 0), ("validated_ack_ns", [], 2),
                                     ("receiver_phases_ns", 1, 0)):
                proc = mock.Mock(returncode=code, stdout=json.dumps({key: value}))
                with self.subTest(key=key, code=code), mock.patch.object(measure_ack.subprocess, "run", return_value=proc):
                    bad = measure_ack.run_trial("training-admission", 1, engines=("mir",), deadline_ms=250,
                                                timeout_s=5, salus=None, trace_receiver=True, journal_root=root)
                    self.assertIsNone(bad["exit_code"])
                    self.assertIn("harness_error", bad)
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                measure_ack.main(["--journal-root", str(marker)])
            self.assertEqual(error.exception.code, 2)

    def test_live_single_repeat_salus_native_and_mir_pipeline(self) -> None:
        salus_bin = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus_bin.is_file():
            self.skipTest("salus prototype binary not built")
        with tempfile.TemporaryDirectory() as tmp:
            raw = pathlib.Path(tmp) / "raw.jsonl"
            out = pathlib.Path(tmp) / "summary.json"
            journals = pathlib.Path(tmp) / "journal root"
            journals.mkdir()
            rc = measure_ack.main(
                [
                    "--repeats",
                    "1",
                    "--engines",
                    "mir,native",
                    "--trace-receiver",
                    "--journal-root",
                    str(journals),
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
            self.assertEqual(list(journals.iterdir()), [])
            self.assertTrue(raw.is_file())
            self.assertTrue(out.is_file())
            rows = [json.loads(line) for line in raw.read_text(encoding="utf-8").splitlines()]
            self.assertEqual(len(rows), 2)
            for row in rows:
                phases = row["report"]["receiver_phases_ns"]
                self.assertEqual(set(phases), {"mir", "native"})
                for requests in phases.values():
                    self.assertEqual(len(requests), measure_ack.ACKS_PER_CASE[row["case"]])
                    for request in requests:
                        self.assertLessEqual(request["ordinal"], request["send"])
                        self.assertLessEqual(request["send"], request["sent"])
            summary = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(summary["totals"]["attempts"], 4)
            self.assertEqual(summary["totals"]["completed"], 4)
            self.assertEqual(summary["totals"]["ack_timeouts"], 0)
            self.assertEqual(summary["totals"]["build_failures"], 0)
            self.assertEqual(summary["totals"]["aborted"], 0)
            self.assertEqual(summary["totals"]["total_acks"], 18)
            self.assertNotIn("cold_start_probe", summary)

    def test_probe_cold_start_is_opt_in_and_preserves_default_schema(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            script = root / "dummy-bin"
            script.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            script.chmod(0o755)
            missing = root / "missing-bin"

            probe = measure_ack.probe_cold_start(
                {"salus": (script, ["--help"]), "processor": (missing, [])},
                timeout_s=5.0,
            )
            self.assertTrue(probe["salus"]["available"])
            self.assertEqual(len(probe["salus"]["samples_ms"]), 3)
            self.assertGreaterEqual(probe["salus"]["cold_ms"], 0.0)
            self.assertGreaterEqual(probe["salus"]["warm_ms"], 0.0)
            self.assertEqual(
                probe["salus"]["delta_ms"],
                round(probe["salus"]["cold_ms"] - probe["salus"]["warm_ms"], 3),
            )
            self.assertFalse(probe["processor"]["available"])
            self.assertEqual(probe["processor"]["error"], "not_found")

            rows = self.completed_rows()
            native_rows = [
                {
                    "repeat": 1,
                    "case": row["case"],
                    "engines": ["native"],
                    "exit_code": 0,
                    "report": {
                        "status": "equivalent",
                        "expected": {"native": {"status": "equivalent", "differences": []}},
                        "ack_timing": {
                            "deadline_ms": 250,
                            "transport": "tcp",
                            "elapsed_ns": {"native": row["report"]["ack_timing"]["elapsed_ns"]["native"]},
                        },
                    },
                }
                for row in rows
            ]
            with mock.patch.object(measure_ack, "run_trial", side_effect=native_rows):
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    rc = measure_ack.main(["--engines", "native", "--repeats", "1", "--salus", str(script)])
            self.assertEqual(rc, 0)
            default_summary = json.loads(out.getvalue())
            self.assertEqual(
                set(default_summary),
                {"deadline_ms", "host", "engines", "cases", "totals"},
            )

            with mock.patch.object(measure_ack, "run_trial", side_effect=copy.deepcopy(native_rows)):
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    rc = measure_ack.main(
                        ["--engines", "native", "--repeats", "1", "--salus", str(script), "--probe-cold-start"]
                    )
            self.assertEqual(rc, 0)
            probed_summary = json.loads(out.getvalue())
            self.assertIn("cold_start_probe", probed_summary)
            self.assertTrue(probed_summary["cold_start_probe"]["salus"]["available"])


if __name__ == "__main__":
    unittest.main()
