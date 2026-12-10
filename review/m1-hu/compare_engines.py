#!/usr/bin/env python3
"""Compare Salus MIR and Native classic CT HU conversion paths against the 42-case independent oracle (#25)."""

from __future__ import annotations

import argparse
from fractions import Fraction
import hashlib
import json
import math
import pathlib
import platform
import re
import subprocess
import sys
import tempfile
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CORPUS_PATH = HERE / "corpus.json"
DS = re.compile(r"[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee]([+-]?[0-9]+))?")


class Rejected(ValueError):
    def __init__(self, status: str, reason: str) -> None:
        super().__init__(f"{status}:{reason}")
        self.result = {"status": status, "reason": reason}


def _parse_ds(raw: Any) -> tuple[Fraction, float]:
    match = DS.fullmatch(raw.strip(" ")) if isinstance(raw, str) and len(raw) <= 16 else None
    if not match:
        raise Rejected("invalid", "rescale-ds")
    if abs(int(match[1] or 0)) > 400:
        raise Rejected("invalid", "rescale-range")
    exact = Fraction(match[0])
    try:
        rounded = float(exact)
    except OverflowError:
        raise Rejected("invalid", "rescale-range") from None
    if exact and rounded == 0.0:
        raise Rejected("invalid", "rescale-range")
    if exact == 0:
        rounded = 0.0
    return exact, rounded


def _padding_bounds(meta: dict[str, Any], signed: bool, width: int) -> tuple[int, int] | None:
    padding = meta.get("padding")
    limit = meta.get("padding_limit", padding)
    if padding is None and limit is None:
        return None
    lowest = -(1 << (width - 1)) if signed else 0
    highest = lowest + (1 << width) - 1
    if any(type(v) is not int or not lowest <= v <= highest for v in (padding, limit)):
        raise Rejected("invalid", "padding")
    if (
        meta["photometric"] == "MONOCHROME2" and padding > limit
        or meta["photometric"] == "MONOCHROME1" and padding < limit
    ):
        raise Rejected("invalid", "padding")
    return min(padding, limit), max(padding, limit)


def _validate_and_extract(meta: dict[str, Any], pixel_hex: str, count: int) -> dict[str, Any]:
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
    if (
        meta["samples_per_pixel"] != 1
        or meta["allocated"] != 16
        or width not in range(12, 17)
        or meta["high_bit"] != width - 1
        or meta["representation"] not in (0, 1)
        or meta["photometric"] not in ("MONOCHROME1", "MONOCHROME2")
    ):
        raise Rejected("invalid", "pixel-layout")
    if count < 1 or len(pixel_hex) != 4 * count or not re.fullmatch("[0-9A-Fa-f]+", pixel_hex):
        raise Rejected("invalid", "pixel-length")

    pixels = bytes.fromhex(pixel_hex)
    signed = meta["representation"] == 1
    padding = _padding_bounds(meta, signed, width)
    exact_slope, slope = _parse_ds(meta.get("slope"))
    _exact_intercept, intercept = _parse_ds(meta.get("intercept"))
    if exact_slope == 0:
        raise Rejected("invalid", "zero-slope")

    raw_cells = [int.from_bytes(pixels[i : i + 2], "little") for i in range(0, len(pixels), 2)]
    return {
        "width": width,
        "signed": signed,
        "padding": padding,
        "slope": slope,
        "intercept": intercept,
        "raw_cells": raw_cells,
    }


def _salus_float_literal(val: float) -> str:
    if val == 0.0:
        return "0.0"
    text = repr(val)
    if "." not in text and "e" not in text and "E" not in text:
        text += ".0"
    return text


def _build_salus_program(params: dict[str, Any]) -> str:
    width = params["width"]
    modulus = 1 << width
    half = 1 << (width - 1)
    signed_str = "true" if params["signed"] else "false"
    pad = params["padding"]
    has_pad = "true" if pad is not None else "false"
    pad_lo = pad[0] if pad is not None else 0
    pad_hi = pad[1] if pad is not None else 0
    slope_lit = _salus_float_literal(params["slope"])
    intercept_lit = _salus_float_literal(params["intercept"])

    lines = [
        "module ct_hu_case;",
        "",
        "fn emit_cell(raw: i32, modulus: i32, half: i32, is_signed: bool, has_pad: bool, pad_lo: i32, pad_hi: i32, slope: f64, intercept: f64) {",
        "    var stored: i32 = raw % modulus;",
        "    if is_signed && stored >= half {",
        "        stored = stored - modulus;",
        "    }",
        "    if has_pad && stored >= pad_lo && stored <= pad_hi {",
        '        io::println(f"PAD {stored}");',
        "        return;",
        "    }",
        "    let prod: f64 = (stored as f64) * slope;",
        "    let hu: f64 = prod + intercept;",
        '    io::println(f"HU {stored} {hu}");',
        "}",
        "",
        "fn main() {",
    ]
    for raw in params["raw_cells"]:
        lines.append(
            f"    emit_cell({raw}, {modulus}, {half}, {signed_str}, {has_pad}, {pad_lo}, {pad_hi}, {slope_lit}, {intercept_lit});"
        )
    lines.append("}")
    return "\n".join(lines) + "\n"


def _parse_engine_output(returncode: int, stdout: str, stderr: str) -> dict[str, Any]:
    if returncode != 0:
        if "E_RUNTIME" in stderr or "overflow" in stderr.lower() or "non-finite" in stderr.lower() or "infinite" in stderr.lower():
            return {"status": "invalid", "reason": "hu-range"}
        return {"status": "engine-error", "reason": stderr.strip() or f"exit:{returncode}"}
    samples: list[list[Any]] = []
    for line in stdout.splitlines():
        parts = line.strip().split()
        if not parts:
            continue
        if parts[0] == "PAD" and len(parts) == 2:
            samples.append([int(parts[1]), None])
        elif parts[0] == "HU" and len(parts) == 3:
            stored = int(parts[1])
            val = float(parts[2])
            if not math.isfinite(val):
                return {"status": "invalid", "reason": "hu-range"}
            if val == 0.0:
                val = 0.0
            samples.append([stored, val.hex()])
        else:
            return {"status": "engine-error", "reason": f"unexpected output line: {line!r}"}
    return {"status": "hu", "samples": samples}


def _expected_for_engine(expected: dict[str, Any]) -> dict[str, Any]:
    if expected["status"] != "hu":
        return expected
    return {"status": "hu", "samples": [[row[0], row[2]] for row in expected["samples"]]}


def run_comparison(salus: pathlib.Path, *, engines: tuple[str, ...] = ("mir", "native")) -> dict[str, Any]:
    corpus_bytes = CORPUS_PATH.read_bytes()
    corpus_sha = hashlib.sha256(corpus_bytes).hexdigest()
    corpus = json.loads(corpus_bytes.decode("utf-8"))
    cases = corpus["cases"]

    path_results: dict[str, dict[str, Any]] = {
        eng: {"matched": 0, "mismatches": [], "rejected": 0} for eng in engines
    }
    categories: dict[str, int] = {}

    with tempfile.TemporaryDirectory(prefix="salus-hu-") as tmp:
        tmp_dir = pathlib.Path(tmp)
        for idx, case in enumerate(cases):
            cid = case["id"]
            cat = case["category"]
            categories[cat] = categories.get(cat, 0) + 1
            meta = corpus["defaults"] | case.get("metadata", {})
            exp_engine = _expected_for_engine(case["expected"])

            try:
                params = _validate_and_extract(meta, case["pixel_hex"], case["count"])
            except Rejected as rej:
                for eng in engines:
                    if rej.result == exp_engine:
                        path_results[eng]["matched"] += 1
                        path_results[eng]["rejected"] += 1
                    else:
                        path_results[eng]["mismatches"].append({"id": cid, "expected": exp_engine, "actual": rej.result})
                continue

            src_path = tmp_dir / f"case_{idx}_{cid}.sal"
            src_path.write_text(_build_salus_program(params), encoding="utf-8")

            for eng in engines:
                if eng == "mir":
                    proc = subprocess.run(
                        [str(salus), "run", "--engine", "mir", str(src_path)],
                        capture_output=True,
                        text=True,
                        timeout=30,
                    )
                    actual = _parse_engine_output(proc.returncode, proc.stdout, proc.stderr)
                elif eng == "native":
                    bin_path = tmp_dir / f"case_{idx}_{cid}.bin"
                    build = subprocess.run(
                        [str(salus), "build", "-o", str(bin_path), str(src_path)],
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    if build.returncode != 0:
                        actual = {"status": "build-error", "reason": build.stderr.strip()}
                    else:
                        run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=30)
                        actual = _parse_engine_output(run.returncode, run.stdout, run.stderr)
                else:
                    raise ValueError(f"unsupported engine: {eng}")

                if actual == exp_engine:
                    path_results[eng]["matched"] += 1
                    if actual["status"] != "hu":
                        path_results[eng]["rejected"] += 1
                else:
                    path_results[eng]["mismatches"].append({"id": cid, "expected": exp_engine, "actual": actual})

    all_ok = all(
        res["matched"] == len(cases) and not res["mismatches"]
        for res in path_results.values()
    )
    return {
        "status": "pass" if all_ok else "fail",
        "host": f"{platform.system()}-{platform.machine()}",
        "corpus_sha256": corpus_sha,
        "total": len(cases),
        "categories": categories,
        "paths": path_results,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--salus",
        type=pathlib.Path,
        default=ROOT / "compiler" / "prototype" / "build" / "salus",
        help="Path to the salus compiler executable",
    )
    parser.add_argument("--report-json", type=pathlib.Path, help="Write JSON report to this path")
    args = parser.parse_args(argv)

    report = run_comparison(args.salus)
    text = json.dumps(report, indent=2, sort_keys=True)
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(text + "\n", encoding="utf-8")
    print(text)
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
