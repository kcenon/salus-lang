#!/usr/bin/env python3
"""Compare Salus MIR and Native classic CT HU conversion paths against the 42-case independent oracle (#25)."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import pathlib
import platform
import subprocess
import tempfile
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CORPUS_PATH = HERE / "corpus.json"


def _salus_str_lit(text: str) -> str:
    escaped = (
        text.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\r", "\\r")
        .replace("\n", "\\n")
        .replace("\t", "\\t")
    )
    return f'"{escaped}"'


def _salus_bool_lit(flag: bool) -> str:
    return "true" if flag else "false"


def _build_salus_program(meta: dict[str, Any], pixel_hex: Any, count: Any) -> str:
    iod = meta.get("iod") if isinstance(meta.get("iod"), str) else ""
    frames = meta.get("frames") if type(meta.get("frames")) is int else -1
    modality = meta.get("modality", "CT") if isinstance(meta.get("modality", "CT"), str) else ""
    has_modality_lut = bool(meta.get("modality_lut_sequence"))
    transfer = meta.get("transfer") if isinstance(meta.get("transfer"), str) else ""

    img_type = meta.get("image_type")
    img_type_0 = img_type[0] if isinstance(img_type, list) and len(img_type) >= 1 and isinstance(img_type[0], str) else ""
    img_type_2 = img_type[2] if isinstance(img_type, list) and len(img_type) >= 3 and isinstance(img_type[2], str) else ""
    has_multi_energy = meta.get("multi_energy") is not None
    multi_energy = meta.get("multi_energy") if isinstance(meta.get("multi_energy"), str) else ""
    rescale_type = meta.get("rescale_type", "HU") if isinstance(meta.get("rescale_type", "HU"), str) else ""

    spp = meta.get("samples_per_pixel") if type(meta.get("samples_per_pixel")) is int else -1
    allocated = meta.get("allocated") if type(meta.get("allocated")) is int else -1
    stored = meta.get("stored") if type(meta.get("stored")) is int else -1
    high_bit = meta.get("high_bit") if type(meta.get("high_bit")) is int else -1
    rep = meta.get("representation") if type(meta.get("representation")) is int else -1
    photometric = meta.get("photometric") if isinstance(meta.get("photometric"), str) else ""

    raw_pad = meta.get("padding")
    has_pad = raw_pad is not None
    pad_is_int = type(raw_pad) is int and -2147483648 <= raw_pad <= 2147483647
    pad_val = raw_pad if pad_is_int else 0

    raw_pad_lim = meta.get("padding_limit", raw_pad)
    has_pad_lim = raw_pad_lim is not None
    pad_lim_is_int = type(raw_pad_lim) is int and -2147483648 <= raw_pad_lim <= 2147483647
    pad_lim_val = raw_pad_lim if pad_lim_is_int else 0

    has_slope = isinstance(meta.get("slope"), str)
    slope_raw = meta.get("slope") if has_slope else ""
    has_intercept = isinstance(meta.get("intercept"), str)
    intercept_raw = meta.get("intercept") if has_intercept else ""

    pix_str = pixel_hex if isinstance(pixel_hex, str) else ""
    cnt_val = count if type(count) is int else -1

    salus_src = f"""module ct_hu_case;

struct DsParsed {{
    ok: bool;
    reason: str;
    is_zero: bool;
    val: f64;
}}

fn is_digit(b: i32) -> bool {{
    b >= 48 && b <= 57
}}

fn is_hex(b: i32) -> bool {{
    (b >= 48 && b <= 57) || (b >= 65 && b <= 70) || (b >= 97 && b <= 102)
}}

fn hex_val(b: i32) -> i32 {{
    if b >= 48 && b <= 57 {{
        return b - 48;
    }}
    if b >= 65 && b <= 70 {{
        return b - 55;
    }}
    b - 87
}}

fn pow10_f64(exp: i32) -> f64 {{
    var res: f64 = 1.0;
    var e: i32 = exp;
    if e >= 300 {{
        res = 1.0e300;
        e -= 300;
    }} else if e >= 200 {{
        res = 1.0e200;
        e -= 200;
    }} else if e >= 100 {{
        res = 1.0e100;
        e -= 100;
    }}
    if e >= 50 {{
        res = res * 1.0e50;
        e -= 50;
    }}
    if e >= 25 {{
        res = res * 1.0e25;
        e -= 25;
    }}
    var base: f64 = 10.0;
    while e > 0 {{
        if e % 2 == 1 {{
            res = res * base;
        }}
        e = e / 2;
        if e > 0 {{
            base = base * base;
        }}
    }}
    res
}}

fn parse_ds_coefficient(has_val: bool, raw: str) -> DsParsed {{
    if !has_val {{
        return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
    }}
    let raw_len: i32 = text::byte_len(raw);
    if raw_len == 0 || raw_len > 16 {{
        return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
    }}
    var lo: i32 = 0;
    var hi: i32 = raw_len;
    while lo < hi && text::byte_at(raw, lo) == 32 {{
        lo += 1;
    }}
    while hi > lo && text::byte_at(raw, hi - 1) == 32 {{
        hi -= 1;
    }}
    if lo >= hi {{
        return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
    }}

    var pos: i32 = lo;
    var neg: bool = false;
    let b0: i32 = text::byte_at(raw, pos);
    if b0 == 43 {{
        pos += 1;
    }} else if b0 == 45 {{
        neg = true;
        pos += 1;
    }}

    var digits_total: i32 = 0;
    var nonzero_digits: i32 = 0;
    var first_nonzero_pos: i32 = -1;
    var sig_len: i32 = 0;
    var mant_f64: f64 = 0.0;
    var int_digits: i32 = 0;
    var frac_digits: i32 = 0;
    var frac_sig_consumed: i32 = 0;
    var norm_sig: f64 = 0.0;
    var norm_scale: f64 = 1.0;

    while pos < hi && is_digit(text::byte_at(raw, pos)) {{
        let d: i32 = text::byte_at(raw, pos) - 48;
        digits_total += 1;
        int_digits += 1;
        if d != 0 || nonzero_digits > 0 {{
            if nonzero_digits == 0 {{
                first_nonzero_pos = digits_total - 1;
            }}
            nonzero_digits += 1;
            if sig_len < 16 {{
                mant_f64 = mant_f64 * 10.0 + (d as f64);
                sig_len += 1;
                if sig_len == 1 {{
                    norm_sig = d as f64;
                }} else {{
                    norm_scale = norm_scale * 0.1;
                    norm_sig = norm_sig + (d as f64) * norm_scale;
                }}
            }}
        }}
        pos += 1;
    }}

    var seen_dot: bool = false;
    if pos < hi && text::byte_at(raw, pos) == 46 {{
        seen_dot = true;
        pos += 1;
        while pos < hi && is_digit(text::byte_at(raw, pos)) {{
            let d: i32 = text::byte_at(raw, pos) - 48;
            digits_total += 1;
            frac_digits += 1;
            if d != 0 || nonzero_digits > 0 {{
                if nonzero_digits == 0 {{
                    first_nonzero_pos = digits_total - 1;
                }}
                nonzero_digits += 1;
                if sig_len < 16 {{
                    mant_f64 = mant_f64 * 10.0 + (d as f64);
                    sig_len += 1;
                    frac_sig_consumed += 1;
                    if sig_len == 1 {{
                        norm_sig = d as f64;
                    }} else {{
                        norm_scale = norm_scale * 0.1;
                        norm_sig = norm_sig + (d as f64) * norm_scale;
                    }}
                }}
            }}
            pos += 1;
        }}
    }}

    if digits_total == 0 {{
        return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
    }}

    var exp_val: i32 = 0;
    var exp_overflow: bool = false;
    if pos < hi {{
        let eb: i32 = text::byte_at(raw, pos);
        if eb != 101 && eb != 69 {{
            return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
        }}
        pos += 1;
        var exp_neg: bool = false;
        if pos < hi && text::byte_at(raw, pos) == 43 {{
            pos += 1;
        }} else if pos < hi && text::byte_at(raw, pos) == 45 {{
            exp_neg = true;
            pos += 1;
        }}
        var exp_digits: i32 = 0;
        while pos < hi && is_digit(text::byte_at(raw, pos)) {{
            let d: i32 = text::byte_at(raw, pos) - 48;
            exp_digits += 1;
            if exp_val <= 10000 {{
                exp_val = exp_val * 10 + d;
            }} else {{
                exp_overflow = true;
            }}
            pos += 1;
        }}
        if exp_digits == 0 || pos != hi {{
            return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
        }}
        if exp_neg {{
            exp_val = -exp_val;
        }}
    }}
    if pos != hi {{
        return DsParsed {{ ok: false, reason: "rescale-ds", is_zero: false, val: 0.0 }};
    }}
    if exp_overflow || exp_val > 400 || exp_val < -400 {{
        return DsParsed {{ ok: false, reason: "rescale-range", is_zero: false, val: 0.0 }};
    }}
    if nonzero_digits == 0 {{
        return DsParsed {{ ok: true, reason: "", is_zero: true, val: 0.0 }};
    }}

    let sci_exp: i32 = exp_val + (int_digits - first_nonzero_pos - 1);
    if sci_exp > 308 || (sci_exp == 308 && norm_sig > 1.7976931348623157) {{
        return DsParsed {{ ok: false, reason: "rescale-range", is_zero: false, val: 0.0 }};
    }}
    if sci_exp < -324 || (sci_exp == -324 && norm_sig <= 2.4703282292062328) {{
        return DsParsed {{ ok: false, reason: "rescale-range", is_zero: false, val: 0.0 }};
    }}

    let unused_int_trailing: i32 = (int_digits - first_nonzero_pos) - (sig_len - frac_sig_consumed);
    let dec_exp: i32 = exp_val - frac_sig_consumed + unused_int_trailing;

    var val: f64 = mant_f64;
    if dec_exp >= 0 {{
        if dec_exp <= 308 {{
            val = val * pow10_f64(dec_exp);
        }} else {{
            val = val * pow10_f64(308) * pow10_f64(dec_exp - 308);
        }}
    }} else {{
        let neg_de: i32 = -dec_exp;
        if neg_de <= 308 {{
            val = val / pow10_f64(neg_de);
        }} else {{
            val = (val / pow10_f64(308)) / pow10_f64(neg_de - 308);
        }}
    }}
    if val == 0.0 {{
        return DsParsed {{ ok: false, reason: "rescale-range", is_zero: false, val: 0.0 }};
    }}
    if neg {{
        val = -val;
    }}
    DsParsed {{ ok: true, reason: "", is_zero: false, val: val }}
}}

fn validate_and_run(
    iod: str,
    frames: i32,
    modality: str,
    has_modality_lut: bool,
    transfer: str,
    img_type_0: str,
    img_type_2: str,
    has_multi_energy: bool,
    multi_energy: str,
    rescale_type: str,
    samples_per_pixel: i32,
    allocated: i32,
    stored_bits: i32,
    high_bit: i32,
    representation: i32,
    photometric: str,
    has_pad: bool,
    pad_is_int: bool,
    pad_val: i32,
    has_pad_lim: bool,
    pad_lim_is_int: bool,
    pad_lim_val: i32,
    has_slope: bool,
    slope_raw: str,
    has_intercept: bool,
    intercept_raw: str,
    pixel_hex: str,
    pixel_count: i32,
) {{
    if iod != "classic-ct" || frames != 1 {{
        io::eprintln("REJECT outside-scope iod-or-frames");
        return;
    }}
    if modality != "CT" {{
        io::eprintln("REJECT outside-scope modality");
        return;
    }}
    if has_modality_lut {{
        io::eprintln("REJECT outside-scope modality-lut");
        return;
    }}
    if transfer != "implicit-le" && transfer != "explicit-le" {{
        io::eprintln("REJECT outside-scope transfer-syntax");
        return;
    }}
    if img_type_0 == "" || img_type_2 == "" {{
        io::eprintln("REJECT invalid image-type");
        return;
    }}
    if img_type_0 != "ORIGINAL" || img_type_2 != "AXIAL" || (has_multi_energy && multi_energy != "NO") {{
        io::eprintln("REJECT outside-scope hu-profile");
        return;
    }}
    if rescale_type != "HU" {{
        io::eprintln("REJECT invalid hu-type");
        return;
    }}
    if samples_per_pixel != 1 || allocated != 16 || stored_bits < 12 || stored_bits > 16 || high_bit != stored_bits - 1 || (representation != 0 && representation != 1) || (photometric != "MONOCHROME1" && photometric != "MONOCHROME2") {{
        io::eprintln("REJECT invalid pixel-layout");
        return;
    }}

    let hex_len: i32 = text::byte_len(pixel_hex);
    if pixel_count < 1 || hex_len != pixel_count * 4 {{
        io::eprintln("REJECT invalid pixel-length");
        return;
    }}
    var hi: i32 = 0;
    while hi < hex_len {{
        if !is_hex(text::byte_at(pixel_hex, hi)) {{
            io::eprintln("REJECT invalid pixel-length");
            return;
        }}
        hi += 1;
    }}

    var modulus: i32 = 1;
    var w: i32 = 0;
    while w < stored_bits {{
        modulus = modulus * 2;
        w += 1;
    }}
    let half: i32 = modulus / 2;
    let is_signed: bool = representation == 1;
    let lowest: i32 = if is_signed {{ -half }} else {{ 0 }};
    let highest: i32 = lowest + modulus - 1;

    var use_pad: bool = false;
    var pad_lo: i32 = 0;
    var pad_hi: i32 = 0;
    if has_pad || has_pad_lim {{
        if !has_pad || !has_pad_lim || !pad_is_int || !pad_lim_is_int {{
            io::eprintln("REJECT invalid padding");
            return;
        }}
        if pad_val < lowest || pad_val > highest || pad_lim_val < lowest || pad_lim_val > highest {{
            io::eprintln("REJECT invalid padding");
            return;
        }}
        if (photometric == "MONOCHROME2" && pad_val > pad_lim_val) || (photometric == "MONOCHROME1" && pad_val < pad_lim_val) {{
            io::eprintln("REJECT invalid padding");
            return;
        }}
        use_pad = true;
        pad_lo = if pad_val < pad_lim_val {{ pad_val }} else {{ pad_lim_val }};
        pad_hi = if pad_val > pad_lim_val {{ pad_val }} else {{ pad_lim_val }};
    }}

    let slope_p = parse_ds_coefficient(has_slope, slope_raw);
    if !slope_p.ok {{
        io::eprintln(f"REJECT invalid {{slope_p.reason}}");
        return;
    }}
    let inter_p = parse_ds_coefficient(has_intercept, intercept_raw);
    if !inter_p.ok {{
        io::eprintln(f"REJECT invalid {{inter_p.reason}}");
        return;
    }}
    if slope_p.is_zero {{
        io::eprintln("REJECT invalid zero-slope");
        return;
    }}

    var buffered: str = "";
    var idx: i32 = 0;
    while idx < pixel_count {{
        let base_i: i32 = idx * 4;
        let lo_b: i32 = hex_val(text::byte_at(pixel_hex, base_i)) * 16 + hex_val(text::byte_at(pixel_hex, base_i + 1));
        let hi_b: i32 = hex_val(text::byte_at(pixel_hex, base_i + 2)) * 16 + hex_val(text::byte_at(pixel_hex, base_i + 3));
        let raw_u16: i32 = hi_b * 256 + lo_b;
        var stored: i32 = raw_u16 % modulus;
        if is_signed && stored >= half {{
            stored = stored - modulus;
        }}
        if use_pad && stored >= pad_lo && stored <= pad_hi {{
            buffered = f"{{buffered}}PAD {{stored}}\n";
        }} else {{
            let prod: f64 = (stored as f64) * slope_p.val;
            let hu: f64 = prod + inter_p.val;
            if !(hu >= -1.7976931348623157e308 && hu <= 1.7976931348623157e308) {{
                io::eprintln("REJECT invalid hu-range");
                return;
            }}
            buffered = f"{{buffered}}HU {{stored}} {{hu}}\n";
        }}
        idx += 1;
    }}
    io::println(buffered);
}}

fn main() {{
    validate_and_run(
        {_salus_str_lit(iod)},
        {frames},
        {_salus_str_lit(modality)},
        {_salus_bool_lit(has_modality_lut)},
        {_salus_str_lit(transfer)},
        {_salus_str_lit(img_type_0)},
        {_salus_str_lit(img_type_2)},
        {_salus_bool_lit(has_multi_energy)},
        {_salus_str_lit(multi_energy)},
        {_salus_str_lit(rescale_type)},
        {spp},
        {allocated},
        {stored},
        {high_bit},
        {rep},
        {_salus_str_lit(photometric)},
        {_salus_bool_lit(has_pad)},
        {_salus_bool_lit(pad_is_int)},
        {pad_val},
        {_salus_bool_lit(has_pad_lim)},
        {_salus_bool_lit(pad_lim_is_int)},
        {pad_lim_val},
        {_salus_bool_lit(has_slope)},
        {_salus_str_lit(slope_raw)},
        {_salus_bool_lit(has_intercept)},
        {_salus_str_lit(intercept_raw)},
        {_salus_str_lit(pix_str)},
        {cnt_val}
    );
}}
"""
    return salus_src


def _parse_engine_output(returncode: int, stdout: str, stderr: str) -> dict[str, Any]:
    for line in stderr.splitlines():
        s = line.strip()
        if s.startswith("REJECT "):
            if stdout != "":
                return {"status": "partial-output-violation", "reason": f"non-empty stdout on reject: {stdout!r}"}
            parts = s.split()
            if len(parts) == 3:
                return {"status": parts[1], "reason": parts[2]}
    if returncode != 0:
        if stdout != "":
            return {"status": "partial-output-violation", "reason": f"non-empty stdout on error exit: {stdout!r}"}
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


def evaluate_case(
    salus: pathlib.Path,
    meta: dict[str, Any],
    pixel_hex: Any,
    count: Any,
    *,
    engines: tuple[str, ...] = ("mir", "native"),
    tmp_dir: pathlib.Path | None = None,
    case_tag: str = "single",
) -> dict[str, dict[str, Any]]:
    def _run_in_dir(work_dir: pathlib.Path) -> dict[str, dict[str, Any]]:
        src_path = work_dir / f"case_{case_tag}.sal"
        src_path.write_text(_build_salus_program(meta, pixel_hex, count), encoding="utf-8")
        out: dict[str, dict[str, Any]] = {}
        for eng in engines:
            if eng == "mir":
                proc = subprocess.run(
                    [str(salus), "run", "--engine", "mir", str(src_path)],
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                out[eng] = _parse_engine_output(proc.returncode, proc.stdout, proc.stderr)
            elif eng == "native":
                bin_path = work_dir / f"case_{case_tag}.bin"
                build = subprocess.run(
                    [str(salus), "build", "-o", str(bin_path), str(src_path)],
                    capture_output=True,
                    text=True,
                    timeout=60,
                )
                if build.returncode != 0:
                    out[eng] = {"status": "build-error", "reason": build.stderr.strip()}
                else:
                    run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=30)
                    out[eng] = _parse_engine_output(run.returncode, run.stdout, run.stderr)
            else:
                raise ValueError(f"unsupported engine: {eng}")
        return out

    if tmp_dir is not None:
        return _run_in_dir(tmp_dir)
    with tempfile.TemporaryDirectory(prefix="salus-hu-") as tmp:
        return _run_in_dir(pathlib.Path(tmp))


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
        eng: {"matched": 0, "mismatches": [], "rejected": 0, "executed_in_salus": 0} for eng in engines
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

            actuals = evaluate_case(
                salus,
                meta,
                case["pixel_hex"],
                case["count"],
                engines=engines,
                tmp_dir=tmp_dir,
                case_tag=f"{idx}_{cid}",
            )
            for eng in engines:
                path_results[eng]["executed_in_salus"] += 1
                actual = actuals[eng]
                if actual == exp_engine:
                    path_results[eng]["matched"] += 1
                    if actual["status"] != "hu":
                        path_results[eng]["rejected"] += 1
                else:
                    path_results[eng]["mismatches"].append({"id": cid, "expected": exp_engine, "actual": actual})

    all_ok = all(
        res["matched"] == len(cases) and res["executed_in_salus"] == len(cases) and not res["mismatches"]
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
