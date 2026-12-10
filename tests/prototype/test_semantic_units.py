#!/usr/bin/env python3
"""Regression tests for #39: distinguishing same-dimension quantities by semantic kind."""

import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler" / "prototype" / "build" / "salus"


def run_all(code: str) -> dict[str, subprocess.CompletedProcess]:
    out = {}
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "units_kind.sal"
        src.write_text(code, encoding="utf-8")
        out["check"] = subprocess.run([str(SALUS), "check", str(src)], capture_output=True, text=True)
        out["ast"] = subprocess.run([str(SALUS), "run", "--engine", "ast", str(src)], capture_output=True, text=True)
        out["mir"] = subprocess.run([str(SALUS), "run", "--engine", "mir", str(src)], capture_output=True, text=True)
        bin_path = Path(td) / "prog"
        build = subprocess.run([str(SALUS), "build", "-o", str(bin_path), str(src)], capture_output=True, text=True)
        out["build"] = build
        if build.returncode == 0 and bin_path.exists():
            out["native"] = subprocess.run([str(bin_path)], capture_output=True, text=True)
    return out


class SemanticUnitsTests(unittest.TestCase):
    def test_valid_same_kind_and_explicit_weighting_factor_conversion(self):
        code = """module semantic_units_ok;

fn main() {
    let absorbed = 1.0[Gy] + (500.0[mGy] as f64[Gy]);
    let wr = 20.0[Sv/Gy];
    let equiv = absorbed * wr;
    let equiv_msv = equiv as f64[mSv];
    let act = 1.5[kBq] as f64[Bq];
    let freq = 2.0[kHz] as f64[Hz];
    let hu = 100.0[HU] + 25.0[HU];
    io::println(absorbed);
    io::println(equiv_msv);
    io::println(act);
    io::println(freq);
    io::println(hu);
}
"""
        res = run_all(code)
        self.assertEqual(res["check"].returncode, 0, res["check"].stderr)
        expected = "1.5 Gy\n30000 mSv\n1500 Bq\n2000 Hz\n125 HU\n"
        for eng in ("ast", "mir", "native"):
            self.assertEqual(res[eng].returncode, 0, f"{eng}: {res[eng].stderr}")
            self.assertEqual(res[eng].stdout, expected, f"{eng} mismatch")

    def test_reject_gy_and_sv_mix(self):
        for expr in ("1.0[Gy] + 1.0[Sv]", "1.0[Gy] as f64[Sv]", "1.0[mGy] as f64[mSv]"):
            code = f"module bad;\nfn main() {{ let x = {expr}; io::println(x); }}\n"
            res = run_all(code)
            self.assertEqual(res["check"].returncode, 1, f"expected E_UNIT for {expr}")
            self.assertIn("[E_UNIT]", res["check"].stderr)
            self.assertIn("absorbed_dose", res["check"].stderr)
            self.assertIn("equivalent_dose", res["check"].stderr)

    def test_reject_bq_and_hz_mix(self):
        for expr in ("10.0[Bq] + 10.0[Hz]", "1.0[kBq] as f64[kHz]"):
            code = f"module bad;\nfn main() {{ let x = {expr}; io::println(x); }}\n"
            res = run_all(code)
            self.assertEqual(res["check"].returncode, 1, f"expected E_UNIT for {expr}")
            self.assertIn("[E_UNIT]", res["check"].stderr)
            self.assertIn("activity", res["check"].stderr)
            self.assertIn("frequency", res["check"].stderr)

    def test_reject_hu_and_dimensionless_mix(self):
        for expr in ("100.0[HU] + 50.0[%]", "100.0[HU] as f64[%]", "100.0[HU] as f64[1]"):
            code = f"module bad;\nfn main() {{ let x = {expr}; io::println(x); }}\n"
            res = run_all(code)
            self.assertEqual(res["check"].returncode, 1, f"expected E_UNIT for {expr}")
            self.assertIn("[E_UNIT]", res["check"].stderr)
            self.assertIn("hounsfield", res["check"].stderr)


if __name__ == "__main__":
    unittest.main()
