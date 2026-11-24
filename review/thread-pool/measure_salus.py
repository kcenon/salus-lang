"""Salus 타일 픽스처를 한 번 빌드하고 네이티브 프로그램 전체 실행을 비교한다."""
import argparse
import csv
import math
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


HERE = Path(__file__).resolve().parent
SIZES = {"small": (512, 256), "large": (4096, 1024)}
LAYOUTS = {"coarse": 16, "fine": 128}
LEVELS = ("Low", "Normal", "High")


# 실행 파일의 출력과 독립적으로 합성 타일의 정답을 구한다. 시각 측정 전에 모든 배정 방식이 같은 픽셀 수를 세야 한다.
def expected_pixels(height, width):
    total = 0
    for row in range(height):
        pixel = (row * 31 + 17) % 4093
        for _ in range(width):
            pixel = (pixel * 257 + 73) % 4093
            total += pixel >= 2500
    return total


def percentile(samples, fraction):
    return sorted(samples)[math.ceil(len(samples) * fraction) - 1]


# 같은 입력에 분할 방식과 워커 수만 바꿔 실행하고 결과를 먼저 검사한다. 실행 시간과 워커 통계의 출력 경로도 분리한다.
def measure(program, repeats):
    expected = {size: expected_pixels(*shape) for size, shape in SIZES.items()}

    def invoke(case, stats=False):
        size, layout, workers = case
        mode = "direct" if workers == "direct" else "jobs"
        command = [program, "--job-workers", "0" if mode == "direct" else str(workers)]
        if stats:
            command.append("--job-stats")
        inputs = f"{size}\n{layout}\n{mode}\n"
        start = time.perf_counter_ns()
        run = subprocess.run(command, input=inputs, text=True, capture_output=True, check=True, timeout=120)
        elapsed_ms = (time.perf_counter_ns() - start) / 1_000_000
        if run.stdout != f"{expected[size]}\n" or (not stats and run.stderr):
            raise ValueError(f"{case}: invalid result {run.stdout!r} or diagnostic {run.stderr!r}")
        return elapsed_ms, run.stderr

    cases = []
    for size in SIZES:
        cases.append((size, "whole", "direct"))
        cases.extend((size, layout, str(workers)) for layout in LAYOUTS for workers in (0, 1, 2, 4))
    samples = {case: [] for case in cases}
    for case in cases:
        invoke(case)
    for iteration in range(repeats):
        offset = iteration % len(cases)
        for case in cases[offset:] + cases[:offset]:
            elapsed, _ = invoke(case)
            samples[case].append(elapsed)

    for case in cases:
        size, layout, workers = case
        jobs = LAYOUTS.get(layout, 0)
        _, trace = invoke(case, stats=True)  # 작업별 계측은 시간 측정 실행 밖에 둔다.
        summary = re.search(r"^job-pool workers=(\d+) dispatched=(\d+) peak-active=(\d+) "
                            r"peak-pending=(\d+) peak-capture-bytes=(\d+)$", trace, re.MULTILINE)
        if not summary:
            raise ValueError(f"{case}: missing pool statistics")
        actual_workers, started, active, pending, captured = map(int, summary.groups())
        delays = {level: [] for level in LEVELS}
        for level, ns in re.findall(r"^job-sample task=\d+ priority=(Low|Normal|High) wait-ns=(\d+)$", trace, re.MULTILINE):
            delays[level].append(int(ns) / 1000)
        if actual_workers != (0 if workers == "direct" else int(workers)) or started != jobs:
            raise ValueError(f"{case}: wrong workers or job count")
        if any(len(delays[level]) != (jobs + 2 - i) // 3 for i, level in enumerate(LEVELS)):
            raise ValueError(f"{case}: missing or misclassified job samples")
        row = dict(size=size, rows_per_job=SIZES[size][0] // (jobs or 1), workers=workers, jobs=jobs,
                   bright_pixels=expected[size], runs=repeats, peak_active=active, peak_pending=pending,
                   peak_capture_bytes=captured)
        for quantile in (50, 95, 99):
            row[f"batch_p{quantile}_ms"] = f"{percentile(samples[case], quantile / 100):.3f}"
        for level in LEVELS:
            for quantile in (50, 95, 99):
                row[f"{level.lower()}_wait_p{quantile}_us"] = (
                    f"{percentile(delays[level], quantile / 100):.1f}" if delays[level] else "")
        yield row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, default=HERE.parents[1] / "compiler/prototype/build/salus")
    parser.add_argument("--repeat", type=int, default=11)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    with tempfile.TemporaryDirectory(prefix="salus-tiles-") as scratch:
        executable = Path(scratch) / "tiles"
        subprocess.run([args.salus.resolve(), "build", "-o", executable, HERE / "tile_jobs.sal"], check=True)
        rows = list(measure(executable, args.repeat))
        writer = csv.DictWriter(sys.stdout, fieldnames=rows[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    main()
