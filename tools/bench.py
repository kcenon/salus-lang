#!/usr/bin/env python3
"""Salus 3-엔진(AST·MIR·Native), 병렬 워커 풀, 컴파일러 처리량 벤치마크 하네스.

사용 예:
    python3 -IB tools/bench.py
    python3 -IB tools/bench.py --runs 5 --json /tmp/salus-bench.json
    python3 -IB tools/bench.py --compare /tmp/salus-bench.json

모든 네이티브 측정은 warmup 1회를 별도 실행해 macOS 첫 실행 서명 검사 잡음을 배제한다.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import platform
import re
import statistics
import subprocess
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_COMPILER = ROOT / "compiler/prototype/build/salus"
BENCH_DIR = ROOT / "tests/bench"

ENGINE_WORKLOADS: tuple[tuple[str, str, str], ...] = (
    ("unit_loop", "unit_loop.sal", "250000 mg"),
    ("int_arith", "int_arith.sal", "799980"),
    ("call_loop", "call_loop.sal", "20"),
    ("range_deserialize", "range_deserialize.sal", "ok=10000,err=10000"),
    ("array_write", "array_write.sal", "total=8192,initial=0"),
)

PARALLEL_WORKLOAD = ("parallel_cpu_jobs", "parallel_cpu_jobs.sal")
# 15,000,000 iterations contain complete groups of 0..6 followed by a partial group.
# The four independent accumulators start at 1..4. Do not use a warmup as the oracle.
_GROUPS, _TAIL = divmod(15_000_000, 7)
_SUM = _GROUPS * sum(range(7)) + sum(range(_TAIL))
PARALLEL_EXPECTED = str(sum((_SUM + seed) % 1_000_003 for seed in range(1, 5)))
JOB_STATS_RE = re.compile(
    r"job-pool workers=(\d+) dispatched=(\d+) peak-active=(\d+) peak-pending=(\d+) peak-capture-bytes=(\d+)"
)

PERF_CEILINGS: dict[str, Any] = {
    "engines": {
        "ast_median_ms": 3000.0,
        "mir_median_ms": 1000.0,
        "native_median_ms": 500.0,
        "native_build_ms": 10000.0,
        "ast_peak_rss_kib": 262144.0,
        "mir_peak_rss_kib": 262144.0,
        "native_peak_rss_kib": 65536.0,
        "min_ast_vs_native_compute_x": 1.5,
        "compute_workloads": ("unit_loop", "int_arith"),
    },
    "parallel": {
        "1w_median_ms": 5000.0,
        "2w_median_ms": 4000.0,
        "peak_rss_kib": 131072.0,
        "min_2w_speedup": 1.15,
    },
    "compiler": {
        "check_median_ms": 1000.0,
        "emit_llvm_median_ms": 2000.0,
        "check_peak_rss_kib": 262144.0,
        "emit_llvm_peak_rss_kib": 262144.0,
    },
}

_ORIG_SUBPROCESS_RUN = subprocess.run
_LAST_PEAK_RSS_KIB: float | None = None


def git_head() -> str:
    if not (ROOT / ".git").exists():
        return "unknown"
    try:
        proc = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True,
                              text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return "unknown"
    return proc.stdout.strip() if proc.returncode == 0 else "unknown"


def file_digest(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def summarize(samples_ms: list[float], rss_samples_kib: list[float | None] | None = None) -> dict[str, Any]:
    ordered = sorted(samples_ms)
    # Nearest rank, matching the M2 measurement harness.
    p95_idx = math.ceil(0.95 * len(ordered)) - 1
    out: dict[str, Any] = {
        "samples_ms": samples_ms,
        "min_ms": round(ordered[0], 2),
        "median_ms": round(statistics.median(ordered), 2),
        "p95_ms": round(ordered[p95_idx], 2),
    }
    if rss_samples_kib and all(x is not None and x > 0 for x in rss_samples_kib):
        clean_rss = [round(float(x), 2) for x in rss_samples_kib if x is not None]
        out["samples_rss_kib"] = clean_rss
        out["peak_rss_kib"] = round(max(clean_rss), 2)
    return out


def _waitstatus_to_exitcode(status: int) -> int:
    if hasattr(os, "waitstatus_to_exitcode"):
        return os.waitstatus_to_exitcode(status)
    if os.WIFEXITED(status):
        return os.WEXITSTATUS(status)
    if os.WIFSIGNALED(status):
        return -os.WTERMSIG(status)
    return status


def _run_with_rusage(argv: list[str], timeout: float) -> tuple[int, str, str, float, float | None]:
    t0 = time.perf_counter()
    if subprocess.run is not _ORIG_SUBPROCESS_RUN or not hasattr(os, "wait4"):
        proc = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        return proc.returncode, proc.stdout, proc.stderr, elapsed_ms, None

    with tempfile.TemporaryFile(mode="w+b") as out_f, tempfile.TemporaryFile(mode="w+b") as err_f:
        proc = subprocess.Popen(argv, stdout=out_f, stderr=err_f)
        timed_out = threading.Event()

        def _kill_on_timeout() -> None:
            timed_out.set()
            try:
                proc.kill()
            except OSError:
                pass

        timer = threading.Timer(timeout, _kill_on_timeout)
        timer.daemon = True
        timer.start()
        try:
            while True:
                try:
                    _, status, rusage = os.wait4(proc.pid, 0)
                    break
                except InterruptedError:
                    continue
        finally:
            timer.cancel()

        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        rc = _waitstatus_to_exitcode(status)
        proc.returncode = rc
        out_f.seek(0)
        err_f.seek(0)
        stdout = out_f.read().decode("utf-8", errors="replace")
        stderr = err_f.read().decode("utf-8", errors="replace")
        if timed_out.is_set():
            raise subprocess.TimeoutExpired(argv, timeout, output=stdout, stderr=stderr)
        raw_maxrss = float(getattr(rusage, "ru_maxrss", 0))
        rss_kib = (raw_maxrss / 1024.0) if platform.system() == "Darwin" else raw_maxrss
        return rc, stdout, stderr, elapsed_ms, (rss_kib if rss_kib > 0 else None)


def timed_run(argv: list[str], *, expected_stdout: str | None = None, timeout: float = 60.0) -> tuple[float, str, str]:
    global _LAST_PEAK_RSS_KIB
    _LAST_PEAK_RSS_KIB = None
    rc, stdout, stderr, elapsed_ms, rss_kib = _run_with_rusage(argv, timeout)
    _LAST_PEAK_RSS_KIB = rss_kib
    if rc != 0:
        raise RuntimeError(f"command failed ({rc}): {' '.join(argv)}\n{stderr}")
    out = stdout.strip()
    if expected_stdout is not None and out != expected_stdout:
        raise RuntimeError(f"output mismatch for {' '.join(argv)}: expected {expected_stdout!r}, got {out!r}")
    return elapsed_ms, out, stderr


def _run_timed_sample(
    argv: list[str],
    *,
    expected_stdout: str | None = None,
    timeout: float = 60.0,
) -> tuple[float, str, str, float | None]:
    global _LAST_PEAK_RSS_KIB
    _LAST_PEAK_RSS_KIB = None
    ms, out, stderr = timed_run(argv, expected_stdout=expected_stdout, timeout=timeout)
    return ms, out, stderr, _LAST_PEAK_RSS_KIB


def bench_engines(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    results: dict[str, Any] = {}
    for name, filename, expected in ENGINE_WORKLOADS:
        src = BENCH_DIR / filename
        entry: dict[str, Any] = {"source_sha256": file_digest(src)}
        for eng in ("ast", "mir"):
            # 1회 warmup
            _run_timed_sample([str(compiler), "run", "--engine", eng, str(src)], expected_stdout=expected)
            samples: list[float] = []
            rss_samples: list[float | None] = []
            for _ in range(runs):
                ms, _, _, rss_kib = _run_timed_sample(
                    [str(compiler), "run", "--engine", eng, str(src)], expected_stdout=expected
                )
                samples.append(ms)
                rss_samples.append(rss_kib)
            entry[eng] = summarize(samples, rss_samples)

        exe = td / f"{name}_bin"
        build_ms, _, _, _ = _run_timed_sample([str(compiler), "build", "-o", str(exe), str(src)])
        # 네이티브 warmup (macOS 첫 실행 서명 검사 배제)
        _run_timed_sample([str(exe)], expected_stdout=expected)
        nat_samples: list[float] = []
        nat_rss: list[float | None] = []
        for _ in range(runs):
            ms, _, _, rss_kib = _run_timed_sample([str(exe)], expected_stdout=expected)
            nat_samples.append(ms)
            nat_rss.append(rss_kib)
        entry["native"] = summarize(nat_samples, nat_rss)
        entry["native_build_ms"] = round(build_ms, 2)
        nat_med = entry["native"]["median_ms"]
        if nat_med > 0:
            entry["mir_vs_native_x"] = round(entry["mir"]["median_ms"] / nat_med, 2)
            entry["ast_vs_native_x"] = round(entry["ast"]["median_ms"] / nat_med, 2)
        results[name] = entry
    return results


def job_stats(stderr: str, workers: int) -> dict[str, int]:
    lines = [line for line in stderr.splitlines() if line.startswith("job-pool")]
    match = JOB_STATS_RE.fullmatch(lines[0]) if len(lines) == 1 else None
    if not match:
        raise RuntimeError(f"expected one job-pool summary, got {lines!r}")
    actual, dispatched, active, pending, captured = map(int, match.groups())
    if (actual != workers or dispatched != 4 or not 1 <= active <= workers or not 1 <= pending <= 4
            or not 1 <= captured <= 64 * 1024 * 1024):
        raise RuntimeError(f"invalid job statistics for {workers} workers: {lines[0]}")
    return {"workers": actual, "dispatched": dispatched, "peak_active": active,
            "peak_pending": pending, "peak_capture_bytes": captured}


def bench_parallel(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    name, filename = PARALLEL_WORKLOAD
    src = BENCH_DIR / filename
    exe = td / f"{name}_bin"
    build_ms, _, _ = timed_run([str(compiler), "build", "-o", str(exe), str(src)])

    worker_counts = [1, 2]
    if (os.cpu_count() or 1) >= 4:
        worker_counts.append(4)

    by_workers: dict[str, Any] = {}
    base_median: float | None = None
    for w in worker_counts:
        command = [str(exe), "--job-workers", str(w), "--job-stats"]
        _, _, warmup, _ = _run_timed_sample(command, expected_stdout=PARALLEL_EXPECTED)
        job_stats(warmup, w)
        samples: list[float] = []
        rss_samples: list[float | None] = []
        stats: list[dict[str, int]] = []
        for _ in range(runs):
            ms, _, err, rss_kib = _run_timed_sample(command, expected_stdout=PARALLEL_EXPECTED)
            stats.append(job_stats(err, w))
            samples.append(ms)
            rss_samples.append(rss_kib)
        summary = summarize(samples, rss_samples)
        if base_median is None:
            base_median = summary["median_ms"]
        summary["speedup_vs_1w"] = round(base_median / summary["median_ms"], 2) if summary["median_ms"] > 0 else 0.0
        summary["stats"] = {key: max(row[key] for row in stats) for key in stats[0]}
        summary["sample_stats"] = stats
        by_workers[str(w)] = summary
    return {"source_sha256": file_digest(src), "build_ms": round(build_ms, 2), "by_workers": by_workers}


def bench_compiler(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    # 500함수 합성 모듈로 check / emit-llvm 처리량을 측정한다.
    src_path = td / "synth_500.sal"
    lines = ["module bench.synth;"]
    lines.extend(f"fn f{i}(x: i32) -> i32 {{ x + {i} }}" for i in range(500))
    lines.append("fn main() { let _ = f499(1); }")
    src_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    # A successful check has no output. Confirm rejection of a known type error outside the timer.
    invalid = td / "invalid.sal"
    invalid.write_text("module bench.invalid;\nfn bad() -> i32 { true }\nfn main() {}\n", encoding="utf-8")
    rejected = subprocess.run([str(compiler), "check", str(invalid)], capture_output=True, text=True, timeout=60)
    if rejected.returncode != 1 or "[E_TYPE]" not in rejected.stderr:
        raise RuntimeError("check did not reject the benchmark's invalid input")

    out: dict[str, Any] = {"functions": 500, "source_lines": len(lines), "source_sha256": file_digest(src_path)}
    expected = {"entry", *(f"fn.{i}" for i in range(501))}
    for cmd_name, argv in (
        ("check", [str(compiler), "check", str(src_path)]),
        ("emit_llvm", [str(compiler), "emit-llvm", str(src_path)]),
    ):
        samples: list[float] = []
        rss_samples: list[float | None] = []
        for i in range(runs + 1):
            ms, stdout, _, rss_kib = _run_timed_sample(argv)
            if cmd_name == "emit_llvm":
                names = re.findall(r"^define [^\n]*?@salus\.(entry|fn\.\d+)\(", stdout, re.MULTILINE)
                if len(names) != len(expected) or set(names) != expected:
                    raise RuntimeError("incomplete LLVM output for the 500-function benchmark")
            if i:
                samples.append(ms)
                rss_samples.append(rss_kib)
        out[cmd_name] = summarize(samples, rss_samples)
    return out


def check_perf_ceilings(report: dict[str, Any], ceilings: dict[str, Any] = PERF_CEILINGS) -> list[str]:
    violations: list[str] = []
    posix_rss_required = platform.system() in ("Linux", "Darwin")

    eng_cfg = ceilings["engines"]
    for name, data in report.get("engines", {}).items():
        if data.get("native_build_ms", 0.0) > eng_cfg["native_build_ms"]:
            violations.append(
                f"engines.{name}.native_build_ms={data['native_build_ms']} > {eng_cfg['native_build_ms']}"
            )
        for eng in ("ast", "mir", "native"):
            sub = data.get(eng, {})
            med = sub.get("median_ms")
            max_ms = eng_cfg[f"{eng}_median_ms"]
            if med is None or med > max_ms:
                violations.append(f"engines.{name}.{eng}.median_ms={med} > {max_ms}")
            rss = sub.get("peak_rss_kib")
            max_rss = eng_cfg[f"{eng}_peak_rss_kib"]
            if posix_rss_required and (rss is None or rss <= 0):
                violations.append(f"engines.{name}.{eng}.peak_rss_kib missing or non-positive: {rss}")
            elif rss is not None and rss > max_rss:
                violations.append(f"engines.{name}.{eng}.peak_rss_kib={rss} > {max_rss}")
        if name in eng_cfg.get("compute_workloads", ()):
            ratio = data.get("ast_vs_native_x", 0.0)
            if ratio < eng_cfg["min_ast_vs_native_compute_x"]:
                violations.append(
                    f"engines.{name}.ast_vs_native_x={ratio} < {eng_cfg['min_ast_vs_native_compute_x']}"
                )

    par_cfg = ceilings["parallel"]
    by_w = report.get("parallel", {}).get("by_workers", {})
    for wk, limit_key in (("1", "1w_median_ms"), ("2", "2w_median_ms")):
        if wk in by_w:
            sub = by_w[wk]
            if sub.get("median_ms", 0.0) > par_cfg[limit_key]:
                violations.append(f"parallel.by_workers.{wk}.median_ms={sub.get('median_ms')} > {par_cfg[limit_key]}")
            rss = sub.get("peak_rss_kib")
            if posix_rss_required and (rss is None or rss <= 0):
                violations.append(f"parallel.by_workers.{wk}.peak_rss_kib missing or non-positive: {rss}")
            elif rss is not None and rss > par_cfg["peak_rss_kib"]:
                violations.append(f"parallel.by_workers.{wk}.peak_rss_kib={rss} > {par_cfg['peak_rss_kib']}")
    cpu_count = int(report.get("meta", {}).get("cpu_count", 1))
    if cpu_count >= 2 and "2" in by_w:
        spd = by_w["2"].get("speedup_vs_1w", 0.0)
        if spd < par_cfg["min_2w_speedup"]:
            violations.append(f"parallel.by_workers.2.speedup_vs_1w={spd} < {par_cfg['min_2w_speedup']}")

    comp_cfg = ceilings["compiler"]
    comp = report.get("compiler", {})
    for cmd_name in ("check", "emit_llvm"):
        sub = comp.get(cmd_name, {})
        med = sub.get("median_ms")
        max_ms = comp_cfg[f"{cmd_name}_median_ms"]
        if med is None or med > max_ms:
            violations.append(f"compiler.{cmd_name}.median_ms={med} > {max_ms}")
        rss = sub.get("peak_rss_kib")
        max_rss = comp_cfg[f"{cmd_name}_peak_rss_kib"]
        if posix_rss_required and (rss is None or rss <= 0):
            violations.append(f"compiler.{cmd_name}.peak_rss_kib missing or non-positive: {rss}")
        elif rss is not None and rss > max_rss:
            violations.append(f"compiler.{cmd_name}.peak_rss_kib={rss} > {max_rss}")

    return violations


def print_report(report: dict[str, Any], baseline: dict[str, Any] | None = None) -> None:
    meta = report["meta"]
    print(f"Salus Benchmark Report (checkout={meta['git_head']}, {meta['platform']}, cpus={meta['cpu_count']}, runs={meta['runs']})")
    print(f"Compiler SHA-256 {meta['compiler_sha256']}")
    print()
    print("1. 3-Engine Execution (median ms, warmup excluded)")
    print(f"   {'workload':20s} | {'AST':>9s} | {'MIR':>9s} | {'Native':>9s} | {'MIR/Nat':>7s} | {'AST/Nat':>7s}")
    print("   " + "-" * 74)
    for name, data in report["engines"].items():
        ast_ms = data["ast"]["median_ms"]
        mir_ms = data["mir"]["median_ms"]
        nat_ms = data["native"]["median_ms"]
        print(
            f"   {name:20s} | {ast_ms:7.2f}ms | {mir_ms:7.2f}ms | {nat_ms:7.2f}ms | "
            f"{data.get('mir_vs_native_x', 0):6.2f}x | {data.get('ast_vs_native_x', 0):6.2f}x"
        )

    print()
    print("2. Native Parallel Worker Scaling (s.spawn_parallel, 4 CPU jobs)")
    print(f"   {'workers':>7s} | {'median':>9s} | {'p95':>9s} | {'speedup':>8s} | {'peak-active':>11s}")
    print("   " + "-" * 56)
    for w, data in report["parallel"]["by_workers"].items():
        peak = data["stats"].get("peak_active", 0)
        print(f"   {w:>7s} | {data['median_ms']:7.2f}ms | {data['p95_ms']:7.2f}ms | {data['speedup_vs_1w']:7.2f}x | {peak:>11d}")

    print()
    comp = report["compiler"]
    print(
        f"3. Compiler Throughput ({comp['functions']} functions): "
        f"check={comp['check']['median_ms']:.2f}ms (rss={comp['check'].get('peak_rss_kib', 0):.0f}KiB), "
        f"emit-llvm={comp['emit_llvm']['median_ms']:.2f}ms (rss={comp['emit_llvm'].get('peak_rss_kib', 0):.0f}KiB)"
    )

    if baseline is not None:
        print()
        print("4. Comparison vs Baseline (negative % = faster)")
        for name, data in report["engines"].items():
            base_w = baseline.get("engines", {}).get(name)
            if not base_w:
                continue
            if "source_sha256" in base_w and base_w["source_sha256"] != data["source_sha256"]:
                print(f"   {name:20s}: omitted (different workload source)")
                continue
            deltas = []
            for eng in ("ast", "mir", "native"):
                cur = data[eng]["median_ms"]
                old = base_w[eng]["median_ms"]
                pct = ((cur - old) / old) * 100.0 if old > 0 else 0.0
                deltas.append(f"{eng}:{pct:+.1f}%")
            print(f"   {name:20s}: " + ", ".join(deltas))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run Salus performance benchmarks.")
    parser.add_argument("--compiler", type=Path, default=DEFAULT_COMPILER, help="Path to salus binary")
    parser.add_argument("--runs", type=int, default=5, help="Measured runs per case (after 1 warmup)")
    parser.add_argument("--quick", action="store_true", help="Shorthand for --runs 3")
    parser.add_argument("--json", type=Path, default=None, help="Write JSON report to this path")
    parser.add_argument("--compare", type=Path, default=None, help="Compare against a previous JSON report")
    parser.add_argument("--enforce-ceilings", action="store_true",
                        help="Exit non-zero if latency, RSS, or scaling regresses beyond PERF_CEILINGS")
    args = parser.parse_args(argv)

    if args.runs < 1:
        parser.error("--runs must be positive")
    runs = 3 if args.quick else args.runs
    compiler = args.compiler.resolve()
    if not compiler.is_file():
        raise SystemExit(f"salus binary not found: {compiler} (run `make -C compiler/prototype`)")

    runtime = compiler.with_name("libsalus_rt.a")
    with tempfile.TemporaryDirectory(prefix="salus-bench-") as tmp:
        td = Path(tmp)
        report: dict[str, Any] = {
            "meta": {
                "git_head": git_head(),
                "harness_sha256": file_digest(Path(__file__)),
                "compiler_sha256": file_digest(compiler),
                "runtime_sha256": file_digest(runtime) if runtime.is_file() else None,
                "platform": f"{platform.system()} {platform.machine()}",
                "cpu_count": os.cpu_count() or 1,
                "runs": runs,
            },
            "engines": bench_engines(compiler, runs, td),
            "parallel": bench_parallel(compiler, runs, td),
            "compiler": bench_compiler(compiler, runs, td),
        }

    baseline = json.loads(args.compare.read_text(encoding="utf-8")) if args.compare else None
    print_report(report, baseline)
    if args.json is not None:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if args.enforce_ceilings:
        violations = check_perf_ceilings(report)
        if violations:
            print("Performance ceiling regressions detected:\n  - " + "\n  - ".join(violations))
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
