#!/usr/bin/env python3
"""합성한 classic CT 입력을 고정된 저장값 및 HU 결과와 대조한다."""

import json
import math
import re
from fractions import Fraction
from pathlib import Path

DS = re.compile(r"[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee]([+-]?[0-9]+))?")


class Rejected(ValueError):
    def __init__(self, status, reason):
        self.result = {"status": status, "reason": reason}


def decimal_coefficient(raw):
    match = DS.fullmatch(raw.strip(" ")) if isinstance(raw, str) and len(raw) <= 16 else None
    if not match:
        raise Rejected("invalid", "rescale-ds")
    # 구문상 유효한 DS 지수도 정수를 만들기 전에 범위를 제한한다.
    if abs(int(match[1] or 0)) > 400:
        raise Rejected("invalid", "rescale-range")
    exact = Fraction(match[0])
    try:
        rounded = float(exact)
    except OverflowError:
        raise Rejected("invalid", "rescale-range") from None
    if exact and rounded == 0:
        raise Rejected("invalid", "rescale-range")
    return exact, rounded


def padding_bounds(meta, signed, width):
    padding = meta.get("padding")
    limit = meta.get("padding_limit", padding)
    if padding is None and limit is None:
        return None
    lowest = -(1 << (width - 1)) if signed else 0
    highest = lowest + (1 << width) - 1
    if any(type(value) is not int or not lowest <= value <= highest
           for value in (padding, limit)):
        raise Rejected("invalid", "padding")
    if (meta["photometric"] == "MONOCHROME2" and padding > limit
            or meta["photometric"] == "MONOCHROME1" and padding < limit):
        raise Rejected("invalid", "padding")
    return min(padding, limit), max(padding, limit)


def convert(meta, pixel_hex, count):
    """DICOM 파일을 파싱하는 대신 타입이 정해진 메타데이터와 16비트 저장 칸을 사용한다."""
    if meta["iod"] != "classic-ct" or meta["frames"] != 1:
        raise Rejected("outside-scope", "iod-or-frames")
    if meta.get("modality", "CT") != "CT":
        raise Rejected("outside-scope", "modality")
    if meta.get("modality_lut_sequence"):
        raise Rejected("outside-scope", "modality-lut")
    if meta["transfer"] not in ("implicit-le", "explicit-le"):
        raise Rejected("outside-scope", "transfer-syntax")
    first, _, third, *_ = meta["image_type"] + [None, None, None]
    if not first or not third:
        raise Rejected("invalid", "image-type")
    if first != "ORIGINAL" or third != "AXIAL" or meta.get("multi_energy") not in (None, "NO"):
        raise Rejected("outside-scope", "hu-profile")
    if meta.get("rescale_type", "HU") != "HU":
        raise Rejected("invalid", "hu-type")

    width = meta["stored"]
    if (meta["samples_per_pixel"] != 1 or meta["allocated"] != 16
            or width not in range(12, 17) or meta["high_bit"] != width - 1
            or meta["representation"] not in (0, 1)
            or meta["photometric"] not in ("MONOCHROME1", "MONOCHROME2")):
        raise Rejected("invalid", "pixel-layout")
    if count < 1 or len(pixel_hex) != 4 * count or not re.fullmatch("[0-9A-Fa-f]+", pixel_hex):
        raise Rejected("invalid", "pixel-length")
    pixels = bytes.fromhex(pixel_hex)
    signed = meta["representation"] == 1
    padding = padding_bounds(meta, signed, width)
    exact_slope, slope = decimal_coefficient(meta.get("slope"))
    exact_intercept, intercept = decimal_coefficient(meta.get("intercept"))
    if exact_slope == 0:
        raise Rejected("invalid", "zero-slope")

    modulus = 1 << width
    samples = []
    for offset in range(0, len(pixels), 2):
        # 부호 확장 기준은 16비트 저장 칸의 폭이 아니라 Bits Stored 값이다.
        stored = int.from_bytes(pixels[offset:offset + 2], "little") & (modulus - 1)
        if signed and stored & (modulus >> 1):
            stored -= modulus
        if padding and padding[0] <= stored <= padding[1]:
            samples.append([stored, None, None])
            continue
        # 정확한 유리수 값과 별도로 대상의 binary64 반올림 두 번을 대조한다.
        # 곱셈과 덧셈을 한 번에 반올림하면 경계 사례의 결과가 달라진다.
        product = float(stored) * slope
        value = product + intercept
        if not math.isfinite(value):
            raise Rejected("invalid", "hu-range")
        exact = stored * exact_slope + exact_intercept
        samples.append([stored, str(exact), value.hex()])
    return {"status": "hu", "samples": samples}


def main():
    corpus = json.loads(Path(__file__).with_name("corpus.json").read_text(encoding="utf-8"))
    cells = corpus["cases"]
    failures = []
    counts = {}
    ids = set()
    for case in cells:
        case_id = case["id"]
        if case_id in ids:
            raise ValueError(f"duplicate case ID: {case_id}")
        ids.add(case_id)
        meta = corpus["defaults"] | case.get("metadata", {})
        try:
            actual = convert(meta, case["pixel_hex"], case["count"])
        except Rejected as error:
            actual = error.result
        expected = case["expected"]
        if actual != expected:
            failures.append(case_id)
            print(f"{case_id}: expected {expected!r}; got {actual!r}")
        category = case["category"]
        counts[category] = counts.get(category, 0) + 1
    print(f"{len(cells) - len(failures)}/{len(cells)} matched: "
          + ", ".join(f"{category}={count}" for category, count in counts.items()))
    return int(bool(failures))


if __name__ == "__main__":
    raise SystemExit(main())
