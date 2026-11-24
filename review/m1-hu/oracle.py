#!/usr/bin/env python3
"""Compare synthetic classic-CT inputs with fixed stored-value and HU results."""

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
    # Bound integer construction even for a syntactically valid DS exponent.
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
    """Use typed metadata and native 16-bit cells, without a DICOM file parser."""
    if meta["iod"] != "classic-ct" or meta["frames"] != 1:
        raise Rejected("outside-scope", "iod-or-frames")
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
        # Sign extension uses Bits Stored, not the width of the 16-bit container.
        stored = int.from_bytes(pixels[offset:offset + 2], "little") & (modulus - 1)
        if signed and stored & (modulus >> 1):
            stored -= modulus
        if padding and padding[0] <= stored <= padding[1]:
            samples.append([stored, None, None])
            continue
        # Compare the target's two binary64 roundings separately from the exact
        # rational value. A fused multiply-add would change the boundary cases.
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
