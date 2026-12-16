#!/usr/bin/env python3
"""Per-request 250 ms ACK latency measurement and classification harness for M2 A01 (#12, #21)."""

from __future__ import annotations

import argparse
import json
import math
import pathlib
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ACKS_PER_CASE = {"training-admission": 1, "retry-and-rejection": 8}
CASES = tuple(ACKS_PER_CASE)
ALL_ENGINES = ("rust", "ast", "mir", "native")
BUILD_FAILURE_REASONS = frozenset({"build_failed", "rustc_unavailable", "salus_unavailable"})


def _percentile(values: list[float], pct: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    idx = min(len(ordered) - 1, max(0, math.ceil((pct / 100.0) * len(ordered)) - 1))
    return round(ordered[idx], 3)


def success_problem(report: dict[str, Any], case: str, engines: tuple[str, ...], deadline_ms: int) -> str | None:
    """A successful rehearsal must cover every requested engine and every ACK."""
    def equivalent(results: Any, names: tuple[str, ...]) -> bool:
        return (isinstance(results, dict) and set(results) == set(names)
                and all(isinstance(item, dict) and item.get("status") == "equivalent"
                        and item.get("differences") == [] for item in results.values()))

    if report.get("status") != "equivalent" or not equivalent(report.get("expected"), engines):
        return "incomplete_comparison"
    if "validated_ack_ns" in report:
        return "unexpected_failure_diagnostics"
    if engines == ALL_ENGINES and not equivalent(report.get("against_rust"), ALL_ENGINES[1:]):
        return "incomplete_rust_comparison"
    timing = report.get("ack_timing")
    if (not isinstance(timing, dict) or timing.get("transport") != "tcp"
            or timing.get("deadline_ms") != deadline_ms):
        return "invalid_ack_timing"
    elapsed = timing.get("elapsed_ns")
    if not isinstance(elapsed, dict) or set(elapsed) != set(engines):
        return "incomplete_ack_timing"
    for samples in elapsed.values():
        if not isinstance(samples, list) or len(samples) != ACKS_PER_CASE[case]:
            return "invalid_ack_count"
        if any(type(ns) is not int or not 0 <= ns <= deadline_ms * 1_000_000 for ns in samples):
            return "invalid_ack_duration"
    return None


def summarize_rows(
    rows: list[dict[str, Any]],
    *,
    deadline_ms: int = 250,
    engines: tuple[str, ...] = ALL_ENGINES,
) -> dict[str, Any]:
    """Classify every trial by case and engine, separating completed, ACK timeout, build failure, and aborted."""
    summary_cases: dict[str, dict[str, dict[str, Any]]] = {}
    for case in CASES:
        summary_cases[case] = {
            eng: {
                "attempts": 0,
                "completed": 0,
                "ack_timeouts": 0,
                "build_failures": 0,
                "aborted": 0,
                "total_acks": 0,
                "max_ack_ms": None,
                "p95_ack_ms": None,
                "timeout_events": [],
                "abort_reasons": {},
                "_latencies_ms": [],
            }
            for eng in engines
        }

    for row in rows:
        case = row.get("case")
        if case not in summary_cases:
            continue
        repeat = row.get("repeat")
        row_engines = tuple(row.get("engines") or ())
        harness_error = row.get("harness_error")
        report = row.get("report")
        if isinstance(row.get("exit_code"), bool):
            harness_error = "invalid_exit_code"
        if row_engines != engines:
            harness_error = "unexpected_engines"
            row_engines = engines
        elif not harness_error and isinstance(report, dict) and row.get("exit_code") == 0:
            # A malformed successful row cannot supply a partial pass. Failed
            # trials below still retain per-engine timeout and failure details.
            harness_error = success_problem(report, case, engines, deadline_ms)
        elif isinstance(report, dict) and report.get("status") == "equivalent":
            harness_error = harness_error or "unexpected_exit_code"

        if harness_error or not isinstance(report, dict):
            reason = harness_error or "malformed_report"
            for eng in row_engines:
                if eng not in summary_cases[case]:
                    continue
                bucket = summary_cases[case][eng]
                bucket["attempts"] += 1
                bucket["aborted"] += 1
                bucket["abort_reasons"][reason] = bucket["abort_reasons"].get(reason, 0) + 1
            continue

        expected_map = report.get("expected")
        timing = report.get("ack_timing")
        ack_timing = timing.get("elapsed_ns") if isinstance(timing, dict) else None

        for eng in row_engines:
            if eng not in summary_cases[case]:
                continue
            bucket = summary_cases[case][eng]
            bucket["attempts"] += 1

            eng_report = expected_map.get(eng) if isinstance(expected_map, dict) else report
            if not isinstance(eng_report, dict):
                eng_report = {"reason": "malformed_report"}

            status = eng_report.get("status")
            reason = eng_report.get("reason")
            if status == "equivalent":
                bucket["completed"] += 1
                ns_list = ack_timing.get(eng, []) if isinstance(ack_timing, dict) else []
                for ns in ns_list:
                    ms = ns / 1_000_000.0
                    bucket["_latencies_ms"].append(ms)
                bucket["total_acks"] += len(ns_list)
            elif reason == "ack_timeout":
                bucket["ack_timeouts"] += 1
                bucket["timeout_events"].append(
                    {
                        "repeat": repeat,
                        "case": case,
                        "engine": eng,
                        "details": eng_report.get("ack_timeout") or {},
                    }
                )
            elif reason in BUILD_FAILURE_REASONS:
                bucket["build_failures"] += 1
            else:
                bucket["aborted"] += 1
                key = reason or f"status:{status}"
                bucket["abort_reasons"][key] = bucket["abort_reasons"].get(key, 0) + 1

    totals = {"attempts": 0, "completed": 0, "ack_timeouts": 0, "build_failures": 0, "aborted": 0, "total_acks": 0}
    for case_map in summary_cases.values():
        for bucket in case_map.values():
            lats = bucket.pop("_latencies_ms")
            if lats:
                bucket["max_ack_ms"] = round(max(lats), 3)
                bucket["p95_ack_ms"] = _percentile(lats, 95.0)
            for k in totals:
                totals[k] += bucket[k]

    return {
        "deadline_ms": deadline_ms,
        "host": f"{platform.system()}-{platform.machine()}",
        "engines": list(engines),
        "cases": summary_cases,
        "totals": totals,
    }


def _cold_start_targets(
    *,
    engines: tuple[str, ...],
    salus: pathlib.Path | None,
    processor: pathlib.Path | None,
    native_processor: pathlib.Path | None,
) -> dict[str, tuple[pathlib.Path, list[str]]]:
    targets: dict[str, tuple[pathlib.Path, list[str]]] = {}
    if salus is not None:
        targets["salus"] = (salus, ["--help"])
    elif any(eng in ("ast", "mir") for eng in engines) or ("native" in engines and native_processor is None):
        default_salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if default_salus.is_file():
            targets["salus"] = (default_salus, ["--help"])
    if processor is not None:
        targets["processor"] = (processor, [])
    if native_processor is not None:
        targets["native_processor"] = (native_processor, [])
    return targets


def probe_cold_start(
    targets: dict[str, tuple[pathlib.Path, list[str]]],
    *,
    timeout_s: float = 15.0,
) -> dict[str, dict[str, Any]]:
    """Measure fresh-copy execve latency (cold run 1 vs warm runs 2-3) without modifying originals."""
    report: dict[str, dict[str, Any]] = {}
    if not targets:
        return report
    with tempfile.TemporaryDirectory(prefix="ack-cold-probe-") as tmp:
        tmp_dir = pathlib.Path(tmp)
        for label, (binary, extra_args) in targets.items():
            if not binary.is_file():
                report[label] = {"available": False, "path": str(binary), "error": "not_found"}
                continue
            probe_bin = tmp_dir / f"{label}-probe"
            try:
                shutil.copy2(binary, probe_bin)
                samples: list[float] = []
                for _ in range(3):
                    started = time.perf_counter_ns()
                    subprocess.run(
                        [str(probe_bin), *extra_args],
                        stdin=subprocess.DEVNULL,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                        timeout=timeout_s,
                        check=False,
                    )
                    samples.append((time.perf_counter_ns() - started) / 1_000_000.0)
            except (OSError, subprocess.TimeoutExpired) as exc:
                report[label] = {"available": False, "path": str(binary), "error": str(exc)}
                continue
            cold_ms = round(samples[0], 3)
            warm_ms = round(statistics.median(samples[1:]), 3)
            warm_min_ms = round(min(samples[1:]), 3)
            report[label] = {
                "available": True,
                "path": str(binary),
                "samples_ms": [round(sample, 3) for sample in samples],
                "cold_ms": cold_ms,
                "warm_ms": warm_ms,
                "warm_min_ms": warm_min_ms,
                "delta_ms": round(cold_ms - warm_ms, 3),
            }
    return report


def run_trial(
    case: str,
    repeat: int,
    *,
    engines: tuple[str, ...],
    deadline_ms: int,
    timeout_s: float,
    salus: pathlib.Path | None,
    trace_receiver: bool = False,
    processor: pathlib.Path | None = None,
    native_processor: pathlib.Path | None = None,
    journal_root: pathlib.Path | None = None,
) -> dict[str, Any]:
    sys.path.insert(0, str(ROOT / "tests" / "m2"))
    from test_network import Fixture  # noqa: PLC0415

    fixture = Fixture()
    row: dict[str, Any] = {"repeat": repeat, "case": case, "engines": list(engines)}

    def launch(engine: str) -> subprocess.CompletedProcess[str]:
        cmd = [sys.executable, "-IB", str(HERE / "rehearse.py"), "--engine", engine, "--case", case,
               "--fhir-base", fixture.base, "--timeout", str(timeout_s), "--ack-deadline-ms", str(deadline_ms)]
        if trace_receiver:
            cmd.append("--trace-receiver")
        if salus is not None:
            cmd += ["--salus", str(salus.absolute())]
        if engine in ("all", "rust") and processor is not None:
            cmd += ["--processor", str(processor.absolute())]
        if engine in ("all", "native") and native_processor is not None:
            cmd += ["--native-processor", str(native_processor.absolute())]
        limit = max(60.0, timeout_s * (10 if engine == "all" else 4))
        if journal_root is not None:
            # Never reuse state between repetitions, even when a disk is dedicated to journals.
            with tempfile.TemporaryDirectory(prefix="a01-", dir=journal_root.absolute()) as state:
                return subprocess.run([*cmd, "--state-dir", state], capture_output=True, text=True,
                                      timeout=limit, cwd=ROOT)
        return subprocess.run(cmd, capture_output=True, text=True, timeout=limit, cwd=ROOT)

    try:
        if engines == ALL_ENGINES:
            proc = launch("all")
            row["exit_code"] = proc.returncode
            if proc.stderr:
                row["stderr"] = proc.stderr
            try:
                row["report"] = json.loads(proc.stdout)
            except json.JSONDecodeError:
                row["stdout"] = proc.stdout
        else:
            expected_map: dict[str, Any] = {}
            elapsed_ns: dict[str, list[int]] = {}
            phases: dict[str, Any] = {}
            validated: dict[str, list[int]] = {}
            exit_code = 0
            for eng in engines:
                proc = launch(eng)
                exit_code = max(exit_code, proc.returncode if proc.returncode >= 0 else 2)
                parsed = json.loads(proc.stdout)
                if not isinstance(parsed, dict):
                    row.update({"exit_code": None, "harness_error": "malformed_report"})
                    return row
                expected_map[eng] = parsed
                if proc.returncode == 0 and "validated_ack_ns" in parsed:
                    row.update({"exit_code": None, "harness_error": "unexpected_failure_diagnostics"})
                    return row
                if trace_receiver:
                    trace = parsed.pop("receiver_phases_ns", {})
                    prefix = parsed.pop("validated_ack_ns", {})
                    if not isinstance(trace, dict) or not isinstance(prefix, dict):
                        row.update({"exit_code": None, "harness_error": "malformed_report"})
                        return row
                    phases[eng] = trace.get(eng, [])
                    validated[eng] = prefix.get(eng, [])
                timing = parsed.get("ack_timing")
                elapsed = timing.get("elapsed_ns") if isinstance(timing, dict) else None
                if (isinstance(elapsed, dict) and timing.get("deadline_ms") == deadline_ms
                        and timing.get("transport") == "tcp"):
                    elapsed_ns[eng] = elapsed.get(eng, [])
            row["exit_code"] = exit_code
            row["report"] = {
                "status": "equivalent" if exit_code == 0 else "incomparable",
                "expected": expected_map,
                "ack_timing": {"deadline_ms": deadline_ms, "transport": "tcp", "elapsed_ns": elapsed_ns},
            }
            if trace_receiver:
                row["report"]["receiver_phases_ns"] = phases
                if exit_code != 0:
                    row["report"]["validated_ack_ns"] = {**validated, **elapsed_ns}
    except subprocess.TimeoutExpired as exc:
        row.update(
            {
                "exit_code": None,
                "harness_error": "launcher_timeout",
                "stdout": (exc.stdout or b"").decode(errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or ""),
                "stderr": (exc.stderr or b"").decode(errors="replace") if isinstance(exc.stderr, bytes) else (exc.stderr or ""),
            }
        )
    except (OSError, json.JSONDecodeError) as exc:
        row.update({"exit_code": None, "harness_error": f"launcher_{type(exc).__name__.lower()}", "stderr": str(exc)})
    finally:
        fixture.close()
    return row


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repeats", type=int, default=10, help="Number of repeats per case (default: 10)")
    parser.add_argument("--ack-deadline-ms", type=int, default=250, help="Per-ACK deadline in ms (default: 250)")
    parser.add_argument("--timeout", type=float, default=15.0, help="Per-scenario timeout in seconds (default: 15)")
    parser.add_argument(
        "--engines",
        default="all",
        help="Comma-separated engine list (rust,ast,mir,native) or 'all' (default: all)",
    )
    parser.add_argument("--salus", type=pathlib.Path, help="Optional path to salus compiler binary")
    parser.add_argument("--processor", type=pathlib.Path, help="Prebuilt Rust processor to reuse across trials")
    parser.add_argument("--native-processor", type=pathlib.Path, help="Prebuilt native admission.sal worker")
    parser.add_argument("--raw-jsonl", type=pathlib.Path, help="Write per-trial raw JSONL rows to this path")
    parser.add_argument("--trace-receiver", action="store_true",
                        help="Include TCP receiver phases and validated ACK durations on a timed failure")
    parser.add_argument("--journal-root", type=pathlib.Path,
                        help="Existing directory for fresh temporary SQLite journals, separate from other scratch files")
    parser.add_argument("--summary-out", type=pathlib.Path, help="Write summary JSON to this path")
    parser.add_argument("--probe-cold-start", action="store_true",
                        help="Probe fresh-inode cold vs warm execve latency on configured binaries")
    parser.add_argument("--fail-on-error", action="store_true", help="Exit non-zero if any timeout, build failure, or abort occurs")
    args = parser.parse_args(argv)

    if args.repeats < 1:
        parser.error("--repeats must be >= 1")
    if args.ack_deadline_ms <= 0 or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--ack-deadline-ms and --timeout must be positive and finite")
    engines = ALL_ENGINES if args.engines == "all" else tuple(e.strip() for e in args.engines.split(","))
    if not all(engines) or len(set(engines)) != len(engines):
        parser.error("--engines must contain distinct, non-empty engine names")
    for eng in engines:
        if eng not in ALL_ENGINES:
            parser.error(f"unknown engine: {eng}")
    if set(engines) == set(ALL_ENGINES):
        engines = ALL_ENGINES  # Use the paired Rust comparison regardless of input order.
    if args.processor and "rust" not in engines:
        parser.error("--processor requires the rust engine")
    if args.native_processor and "native" not in engines:
        parser.error("--native-processor requires the native engine")
    if args.journal_root is not None and not args.journal_root.is_dir():
        parser.error("--journal-root must be an existing directory")

    rows: list[dict[str, Any]] = []
    if args.raw_jsonl is not None:
        args.raw_jsonl.parent.mkdir(parents=True, exist_ok=True)
        args.raw_jsonl.write_text("", encoding="utf-8")

    for repeat in range(1, args.repeats + 1):
        for case in CASES:
            row = run_trial(
                case,
                repeat,
                engines=engines,
                deadline_ms=args.ack_deadline_ms,
                timeout_s=args.timeout,
                salus=args.salus,
                trace_receiver=args.trace_receiver,
                processor=args.processor,
                native_processor=args.native_processor,
                journal_root=args.journal_root,
            )
            rows.append(row)
            if args.raw_jsonl is not None:
                with args.raw_jsonl.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps(row) + "\n")

    summary = summarize_rows(rows, deadline_ms=args.ack_deadline_ms, engines=engines)
    if args.probe_cold_start:
        targets = _cold_start_targets(
            engines=engines,
            salus=args.salus,
            processor=args.processor,
            native_processor=args.native_processor,
        )
        summary["cold_start_probe"] = probe_cold_start(targets, timeout_s=args.timeout)
    summary_text = json.dumps(summary, indent=2, sort_keys=True)
    if args.summary_out is not None:
        args.summary_out.parent.mkdir(parents=True, exist_ok=True)
        args.summary_out.write_text(summary_text + "\n", encoding="utf-8")
    print(summary_text)

    if args.fail_on_error:
        t = summary["totals"]
        expected = args.repeats * len(CASES) * len(engines)
        if (t["attempts"] != expected or t["completed"] != expected
                or t["total_acks"] != args.repeats * sum(ACKS_PER_CASE.values()) * len(engines)
                or any(row.get("exit_code") != 0 for row in rows)):
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
