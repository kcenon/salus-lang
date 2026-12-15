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
import json
import os
import platform
import re
import statistics
import subprocess
import tempfile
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
JOB_STATS_RE = re.compile(
    r"job-pool workers=(\d+) dispatched=(\d+) peak-active=(\d+) peak-pending=(\d+) peak-capture-bytes=(\d+)"
)


def git_head() -> str:
    proc = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True, text=True)
    return proc.stdout.strip() if proc.returncode == 0 else "unknown"


def summarize(samples_ms: list[float]) -> dict[str, float]:
    ordered = sorted(samples_ms)
    p95_idx = min(len(ordered) - 1, max(0, int(round(0.95 * (len(ordered) - 1)))))
    return {
        "min_ms": round(ordered[0], 2),
        "median_ms": round(statistics.median(ordered), 2),
        "p95_ms": round(ordered[p95_idx], 2),
    }


def timed_run(argv: list[str], *, expected_stdout: str | None = None, timeout: float = 60.0) -> tuple[float, str, str]:
    t0 = time.perf_counter()
    proc = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        raise RuntimeError(f"command failed ({proc.returncode}): {' '.join(argv)}\n{proc.stderr}")
    out = proc.stdout.strip()
    if expected_stdout is not None and out != expected_stdout:
        raise RuntimeError(f"output mismatch for {' '.join(argv)}: expected {expected_stdout!r}, got {out!r}")
    return elapsed_ms, out, proc.stderr


def bench_engines(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    results: dict[str, Any] = {}
    for name, filename, expected in ENGINE_WORKLOADS:
        src = BENCH_DIR / filename
        entry: dict[str, Any] = {}
        for eng in ("ast", "mir"):
            # 1회 warmup
            timed_run([str(compiler), "run", "--engine", eng, str(src)], expected_stdout=expected)
            samples = [
                timed_run([str(compiler), "run", "--engine", eng, str(src)], expected_stdout=expected)[0]
                for _ in range(runs)
            ]
            entry[eng] = summarize(samples)

        exe = td / f"{name}_bin"
        build_ms, _, _ = timed_run([str(compiler), "build", "-o", str(exe), str(src)])
        # 네이티브 warmup (macOS 첫 실행 서명 검사 배제)
        timed_run([str(exe)], expected_stdout=expected)
        nat_samples = [timed_run([str(exe)], expected_stdout=expected)[0] for _ in range(runs)]
        entry["native"] = summarize(nat_samples)
        entry["native_build_ms"] = round(build_ms, 2)
        nat_med = entry["native"]["median_ms"]
        if nat_med > 0:
            entry["mir_vs_native_x"] = round(entry["mir"]["median_ms"] / nat_med, 2)
            entry["ast_vs_native_x"] = round(entry["ast"]["median_ms"] / nat_med, 2)
        results[name] = entry
    return results


def bench_parallel(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    name, filename = PARALLEL_WORKLOAD
    src = BENCH_DIR / filename
    exe = td / f"{name}_bin"
    build_ms, _, _ = timed_run([str(compiler), "build", "-o", str(exe), str(src)])
    _, expected, _ = timed_run([str(exe), "--job-workers", "1"])

    worker_counts = [1, 2]
    if (os.cpu_count() or 1) >= 4:
        worker_counts.append(4)

    by_workers: dict[str, Any] = {}
    base_median: float | None = None
    for w in worker_counts:
        samples: list[float] = []
        last_stats: dict[str, int] = {}
        for _ in range(runs):
            ms, _, err = timed_run(
                [str(exe), "--job-workers", str(w), "--job-stats"],
                expected_stdout=expected,
            )
            samples.append(ms)
            m = JOB_STATS_RE.search(err)
            if m:
                last_stats = {
                    "workers": int(m.group(1)),
                    "dispatched": int(m.group(2)),
                    "peak_active": int(m.group(3)),
                    "peak_pending": int(m.group(4)),
                    "peak_capture_bytes": int(m.group(5)),
                }
        summary = summarize(samples)
        if base_median is None:
            base_median = summary["median_ms"]
        summary["speedup_vs_1w"] = round(base_median / summary["median_ms"], 2) if summary["median_ms"] > 0 else 0.0
        summary["stats"] = last_stats
        by_workers[str(w)] = summary
    return {"build_ms": round(build_ms, 2), "by_workers": by_workers}


def bench_compiler(compiler: Path, runs: int, td: Path) -> dict[str, Any]:
    # 500함수 합성 모듈로 check / emit-llvm / build 처리량을 측정한다.
    src_path = td / "synth_500.sal"
    lines = ["module bench.synth;"]
    lines.extend(f"fn f{i}(x: i32) -> i32 {{ x + {i} }}" for i in range(500))
    lines.append("fn main() { let _ = f499(1); }")
    src_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    out: dict[str, Any] = {"functions": 500, "source_lines": len(lines)}
    for cmd_name, argv in (
        ("check", [str(compiler), "check", str(src_path)]),
        ("emit_llvm", [str(compiler), "emit-llvm", str(src_path)]),
    ):
        timed_run(argv)
        samples = [timed_run(argv)[0] for _ in range(runs)]
        out[cmd_name] = summarize(samples)
    return out


def print_report(report: dict[str, Any], baseline: dict[str, Any] | None = None) -> None:
    meta = report["meta"]
    print(f"Salus Benchmark Report (commit={meta['git_head']}, {meta['platform']}, cpus={meta['cpu_count']}, runs={meta['runs']})")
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
        f"check={comp['check']['median_ms']:.2f}ms, emit-llvm={comp['emit_llvm']['median_ms']:.2f}ms"
    )

    if baseline is not None:
        print()
        print("4. Comparison vs Baseline (negative % = faster)")
        for name, data in report["engines"].items():
            base_w = baseline.get("engines", {}).get(name)
            if not base_w:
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
    args = parser.parse_args(argv)

    runs = 3 if args.quick else max(1, args.runs)
    compiler = args.compiler.resolve()
    if not compiler.is_file():
        raise SystemExit(f"salus binary not found: {compiler} (run `make -C compiler/prototype`)")

    with tempfile.TemporaryDirectory(prefix="salus-bench-") as tmp:
        td = Path(tmp)
        report: dict[str, Any] = {
            "meta": {
                "git_head": git_head(),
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
