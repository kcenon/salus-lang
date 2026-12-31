#!/usr/bin/env python3
"""Differential verification of Salus MIR and Native classic CT HU paths against the 42-case oracle (#25)."""

from __future__ import annotations

import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m1-hu"))
import compare_engines  # noqa: E402


class ClassicCtHuTwoPathsTests(unittest.TestCase):
    def test_mir_and_native_match_all_42_classic_ct_hu_cases(self) -> None:
        salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus.is_file():
            self.skipTest("salus prototype binary not built")
        report = compare_engines.run_comparison(salus, engines=("mir", "native"))
        self.assertEqual(report["status"], "pass", report)
        self.assertEqual(report["total"], 42)
        for eng in ("mir", "native"):
            self.assertEqual(report["paths"][eng]["matched"], 42)
            self.assertEqual(report["paths"][eng]["executed_in_salus"], 42)
            self.assertEqual(report["paths"][eng]["mismatches"], [])
            self.assertEqual(report["paths"][eng]["rejected"], 23)

    def test_salus_engines_reject_non_ct_modality_lut_and_overflow_without_partial_stdout(self) -> None:
        import json

        salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus.is_file():
            self.skipTest("salus prototype binary not built")
        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]

        for extra, pixel_hex, count, expected in (
            ({"modality": "MR"}, "0100", 1, {"status": "outside-scope", "reason": "modality"}),
            ({"modality_lut_sequence": [{"LUTDescriptor": [256, 0, 16]}]}, "0100", 1, {"status": "outside-scope", "reason": "modality-lut"}),
            ({"slope": "1e308"}, "0000ffff", 2, {"status": "invalid", "reason": "hu-range"}),
        ):
            res = compare_engines.evaluate_case(salus, defaults | extra, pixel_hex, count, engines=("mir", "native"))
            for eng in ("mir", "native"):
                self.assertEqual(res[eng], expected, f"{eng}: {extra}")

    def test_archived_linux_x86_64_two_path_evidence(self) -> None:
        import hashlib
        import json

        ev_dir = ROOT / "review" / "m1-hu" / "evidence" / "5fd1439-linux-x86-64"
        env_text = (ev_dir / "env.txt").read_text(encoding="utf-8")
        self.assertIn("arch=x86_64", env_text)
        report = json.loads((ev_dir / "hu-two-paths-42.json").read_text(encoding="utf-8"))
        corpus_sha = hashlib.sha256((ROOT / "review" / "m1-hu" / "corpus.json").read_bytes()).hexdigest()
        self.assertEqual(report["status"], "pass")
        self.assertEqual(report["host"], "Linux-x86_64")
        self.assertEqual(report["corpus_sha256"], corpus_sha)
        self.assertEqual(report["total"], 42)
        for eng in ("mir", "native"):
            self.assertEqual(report["paths"][eng]["matched"], 42)
            self.assertEqual(report["paths"][eng]["mismatches"], [])
            self.assertEqual(report["paths"][eng]["rejected"], 23)

    def test_salus_dicom_classic_ct_hu_matches_all_42_oracle_cases(self) -> None:
        """CL-77: verify stdlib salus.dicom::classic_ct_hu_from_meta across all 42 oracle cases on MIR and Native."""
        import json
        import math
        import subprocess
        import tempfile

        salus = ROOT / "compiler" / "prototype" / "build" / "salus"
        if not salus.is_file():
            self.skipTest("salus prototype binary not built")
        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]
        cases = corpus["cases"]

        def lit(s: str) -> str:
            return compare_engines._salus_str_lit(s)

        lines = [
            "module ct_hu_stdlib_all;",
            "import salus.dicom;",
            "fn run_one(cid: str, meta: &dicom::CtHuMeta, phex: str, pcnt: i32) {",
            "    match dicom::classic_ct_hu_from_meta(meta, phex, pcnt) {",
            "        Err(e) => io::println(f\"CASE {cid} ERR {e.status} {e.reason}\"),",
            "        Ok(samples) => {",
            "            io::println(f\"CASE {cid} OK {samples.len()}\");",
            "            var i: i32 = 0;",
            "            while i < samples.len() {",
            "                let s = &samples[i];",
            "                if s.is_padding {",
            "                    io::println(f\"S {s.stored} PAD\");",
            "                } else {",
            "                    io::println(f\"S {s.stored} {s.hu}\");",
            "                }",
            "                i += 1;",
            "            }",
            "        },",
            "    }",
            "}",
            "fn main() {",
        ]
        for idx, case in enumerate(cases):
            meta = defaults | case.get("metadata", {})
            iod = meta.get("iod") if isinstance(meta.get("iod"), str) else ""
            frames = meta.get("frames") if type(meta.get("frames")) is int else -1
            modality = meta.get("modality", "CT") if isinstance(meta.get("modality", "CT"), str) else ""
            has_lut = "true" if bool(meta.get("modality_lut_sequence")) else "false"
            transfer = meta.get("transfer") if isinstance(meta.get("transfer"), str) else ""
            img = meta.get("image_type")
            img0 = img[0] if isinstance(img, list) and len(img) >= 1 and isinstance(img[0], str) else ""
            img2 = img[2] if isinstance(img, list) and len(img) >= 3 and isinstance(img[2], str) else ""
            has_me = "true" if meta.get("multi_energy") is not None else "false"
            me = meta.get("multi_energy") if isinstance(meta.get("multi_energy"), str) else ""
            rtype = meta.get("rescale_type", "HU") if isinstance(meta.get("rescale_type", "HU"), str) else ""
            spp = meta.get("samples_per_pixel") if type(meta.get("samples_per_pixel")) is int else -1
            alloc = meta.get("allocated") if type(meta.get("allocated")) is int else -1
            stored = meta.get("stored") if type(meta.get("stored")) is int else -1
            hbit = meta.get("high_bit") if type(meta.get("high_bit")) is int else -1
            rep = meta.get("representation") if type(meta.get("representation")) is int else -1
            photo = meta.get("photometric") if isinstance(meta.get("photometric"), str) else ""
            raw_pad = meta.get("padding")
            has_pad = "true" if raw_pad is not None else "false"
            pad_ok = type(raw_pad) is int and -2147483648 <= raw_pad <= 2147483647
            pad_val = raw_pad if pad_ok else 0
            raw_plim = meta.get("padding_limit", raw_pad)
            has_plim = "true" if raw_plim is not None else "false"
            plim_ok = type(raw_plim) is int and -2147483648 <= raw_plim <= 2147483647
            plim_val = raw_plim if plim_ok else 0
            has_sl = isinstance(meta.get("slope"), str)
            sl_raw = meta.get("slope") if has_sl else ""
            has_in = isinstance(meta.get("intercept"), str)
            in_raw = meta.get("intercept") if has_in else ""
            phex = case["pixel_hex"] if isinstance(case["pixel_hex"], str) else ""
            pcnt = case["count"] if type(case["count"]) is int else -1
            lines.append(
                f"    let m{idx} = dicom::CtHuMeta {{ iod: {lit(iod)}, frames: {frames}, modality: {lit(modality)}, "
                f"has_modality_lut: {has_lut}, transfer: {lit(transfer)}, image_type_0: {lit(img0)}, "
                f"image_type_2: {lit(img2)}, has_multi_energy: {has_me}, multi_energy: {lit(me)}, "
                f"rescale_type: {lit(rtype)}, samples_per_pixel: {spp}, allocated: {alloc}, stored_bits: {stored}, "
                f"high_bit: {hbit}, representation: {rep}, photometric: {lit(photo)}, has_pad: {has_pad}, "
                f"pad_is_int: {'true' if pad_ok else 'false'}, pad_val: {pad_val}, has_pad_lim: {has_plim}, "
                f"pad_lim_is_int: {'true' if plim_ok else 'false'}, pad_lim_val: {plim_val}, "
                f"has_slope: {'true' if has_sl else 'false'}, slope_raw: {lit(sl_raw)}, "
                f"has_intercept: {'true' if has_in else 'false'}, intercept_raw: {lit(in_raw)} }};"
            )
            lines.append(f"    run_one({lit(case['id'])}, &m{idx}, {lit(phex)}, {pcnt});")
        lines.append("}")
        src = "\n".join(lines) + "\n"

        def parse_batch(stdout: str) -> dict[str, dict[str, object]]:
            parsed: dict[str, dict[str, object]] = {}
            cur_id: str | None = None
            cur_samples: list[list[object]] = []
            cur_expect_n = 0
            for raw in stdout.splitlines():
                parts = raw.strip().split()
                if not parts:
                    continue
                if parts[0] == "CASE":
                    cid = parts[1]
                    if parts[2] == "ERR":
                        parsed[cid] = {"status": parts[3], "reason": parts[4]}
                        cur_id = None
                    else:
                        cur_id = cid
                        cur_expect_n = int(parts[3])
                        cur_samples = []
                        parsed[cid] = {"status": "hu", "samples": cur_samples}
                elif parts[0] == "S" and cur_id is not None:
                    st = int(parts[1])
                    if parts[2] == "PAD":
                        cur_samples.append([st, None])
                    else:
                        val = float(parts[2])
                        self.assertTrue(math.isfinite(val))
                        if val == 0.0:
                            val = 0.0
                        cur_samples.append([st, val.hex()])
                    self.assertLessEqual(len(cur_samples), cur_expect_n)
            return parsed

        with tempfile.TemporaryDirectory(prefix="salus-hu-stdlib-") as td:
            src_path = pathlib.Path(td) / "all42.sal"
            src_path.write_text(src, encoding="utf-8")
            mir = subprocess.run([str(salus), "run", "--engine", "mir", str(src_path)], capture_output=True, text=True, timeout=60)
            self.assertEqual(mir.returncode, 0, mir.stderr)
            nat = subprocess.run([str(salus), "run", "--engine", "native", str(src_path)], capture_output=True, text=True, timeout=60)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            for eng, out in (("mir", mir.stdout), ("native", nat.stdout)):
                got = parse_batch(out)
                self.assertEqual(len(got), 42, eng)
                for case in cases:
                    exp = compare_engines._expected_for_engine(case["expected"])
                    self.assertEqual(got[case["id"]], exp, f"{eng}:{case['id']}")


if __name__ == "__main__":
    unittest.main()
