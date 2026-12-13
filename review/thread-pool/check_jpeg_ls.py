"""전체 JPEG-LS 측정 CSV를 공개된 기준 래스터와 대조해 검사한다."""
import argparse
from collections import Counter
import csv
import hashlib
import math
from pathlib import Path
import struct
import sys


FILES = {
    "test16.pgm": "1eb2001a0fe66c9d44776b40a35aaa3b68a4fe74cb749e6271d96523378149d2",
    "t16e0.jls": "0169aab6eb839925cc781016e3c3ed19d323fadee99d9747375e787b88e4d23f",
}
FIELDS = ("frames frames_per_job jobs backend workers encoded_bytes bright_pixels peak_active runs "
          "p50_ms p95_ms low_start_p95_ms normal_start_p95_ms high_start_p95_ms").split()
WORKERS = {"direct": (0,), "salus": (0, 1, 2, 4), "salus-ordered": (1, 2, 4), "upstream-typed": (1, 2, 4)}


# 원본 파일의 SHA-256을 확인한 뒤 PGM 픽셀 분포에서 프레임별 기대값을 구한다. 병렬 구현과 독립적으로 계산한 값이다.
def reference(corpus):
    data = {name: (corpus / name).read_bytes() for name in FILES}
    for name, expected in FILES.items():
        if hashlib.sha256(data[name]).hexdigest() != expected:
            raise ValueError(f"{name} differs from the pinned conformance file")
    raster = data["test16.pgm"].split(b"\n", 3)[3]
    counts = Counter(value for (value,) in struct.iter_unpack(">H", raster))
    # 공간 좌표를 회전해도 히스토그램은 보존된다. 인코더나 C++ 픽셀 계수 함수를 쓰지 않고
    # 원본 PGM 분포를 기준으로 작업한다.
    bright = [sum(n for value, n in counts.items() if (value + 19 * frame) % 4096 >= 2048)
              for frame in range(65)]
    return {size: sum(bright[:size]) for size in (9, 65)}


# 프레임 수·픽셀 검산값과 측정 조합의 완전성을 함께 확인한다. 빠진 조합을 평균 속도에 섞지 않는다.
def check_report(path, expected):
    remaining = {(size, grain, mode, n) for size in expected for grain in (1, 8)
                 for mode, workers in WORKERS.items() for n in workers}
    byte_counts = {size: set() for size in expected}
    repeats = set()
    with path.open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != FIELDS:
            raise ValueError(f"{path}: unexpected CSV header")
        for row in reader:
            size, grain, jobs, workers = (int(row[k]) for k in ("frames", "frames_per_job", "jobs", "workers"))
            case = (size, grain, row["backend"], workers)
            if case not in remaining:
                raise ValueError(f"{path}: duplicate or unknown configuration {case}")
            remaining.remove(case)

            def require(condition, label):
                if not condition:
                    raise ValueError(f"{path}: invalid {label} in {case}")

            require(None not in row and jobs == (size + grain - 1) // grain, "job count or field count")
            require(int(row["bright_pixels"]) == expected[size], "decoded pixel count")
            require(1 <= int(row["peak_active"]) <= min(jobs, max(1, workers)), "peak activity")
            p50, p95 = float(row["p50_ms"]), float(row["p95_ms"])
            require(0 < p50 <= p95 and math.isfinite(p95), "batch time")
            for i, key in enumerate(("low_start_p95_ms", "normal_start_p95_ms", "high_start_p95_ms")):
                value = row[key]
                if i < jobs:
                    delay = float(value)
                    require(math.isfinite(delay) and delay >= 0, key)
                else:
                    require(value == "", key)
            byte_counts[size].add(int(row["encoded_bytes"]))
            repeats.add(int(row["runs"]))
    if remaining or len(repeats) != 1 or min(repeats) < 1:
        raise ValueError(f"{path}: missing configurations or inconsistent repetition counts")
    if any(len(values) != 1 for values in byte_counts.values()) or not 60_077 < min(byte_counts[9]) < min(byte_counts[65]):
        raise ValueError(f"{path}: inconsistent compressed inputs")
    print(f"{path}: 44 configurations, {min(repeats)} runs each; bright pixels {expected[9]} / {expected[65]}")
    return {size: next(iter(counts)) for size, counts in byte_counts.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("corpus", type=Path, help="CharLS test/conformance directory")
    parser.add_argument("csv", type=Path, nargs="+")
    args = parser.parse_args()
    try:
        expected = reference(args.corpus)
        prior_sizes = None
        for report in args.csv:
            sizes = check_report(report, expected)
            if prior_sizes is not None and sizes != prior_sizes:
                raise ValueError(f"{report}: compressed input sizes differ between reports")
            prior_sizes = sizes
    except (OSError, ValueError, TypeError, csv.Error) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
