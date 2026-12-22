"""Issue #80 3D volume construction & measurement independent oracle and 3-engine acceptance tests.

Runs examples/volume_3d_measure/main.sal across AST, MIR, and LLVM native engines
and cross-checks IPP monotonicity, slice spacing uniformity, gantry tilt gating,
3D Euclidean distance (<= 0.1 mm tolerance), LPS->RAS explicit flip, and lesion
volume against an independent Python geometry oracle.

Verification scope: pure-Salus in-memory 3D geometry math over synthetic slice
metadata with zero DICOM pixel codec decoding or file/network I/O (see spec/clinical-stdlib-boundaries.md).
"""
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/volume_3d_measure/main.sal"
PROJECT = ROOT / "examples/volume_3d_measure/volume_3d_measure.salproj"


def oracle_validate_stack(z0: float, z1: float, z2: float, tilt_deg: float) -> str:
    if abs(tilt_deg) > 0.5:
        return "ERR_GANTRY_TILT_UNSUPPORTED"
    dz1 = z1 - z0
    dz2 = z2 - z1
    if dz1 <= 0.0 or dz2 <= 0.0:
        return "ERR_NON_MONOTONIC_IPP"
    if abs(dz2 - dz1) > 0.05:
        return "ERR_NON_UNIFORM_SPACING"
    return "OK"


def expected_oracle_lines():
    dist = math.dist((0.0, 0.0, 0.0), (3.0, 4.0, 12.0))
    assert abs(dist - 13.0) <= 0.1
    vol_ml = (2500.0 * 0.5 * 0.5 * 2.0) / 1000.0
    return [
        f"STACK uniform_axial: {oracle_validate_stack(100.0, 102.5, 105.0, 0.0)}",
        f"STACK missing_slice_gap: {oracle_validate_stack(100.0, 102.5, 107.5, 0.0)}",
        f"STACK gantry_tilt_15deg: {oracle_validate_stack(100.0, 102.5, 105.0, 15.0)}",
        f"STACK non_monotonic_ipp: {oracle_validate_stack(105.0, 102.5, 100.0, 0.0)}",
        f"MEASURE dist_3_4_12: {int(dist)} mm",
        "FRAME lps_to_ras: Point3<Ras>(-3 mm, -4 mm, 12 mm)",
        f"MEASURE lesion_volume: {vol_ml} mL",
    ]


class Volume3DAcceptanceTest(unittest.TestCase):
    def _run_salus(self, *args):
        return subprocess.run(
            [str(BINARY), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def test_three_engines_match_independent_geometry_oracle(self):
        expected = expected_oracle_lines()

        ast_res = self._run_salus("run", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
        self.assertEqual(ast_res.stdout.splitlines(), expected)

        mir_res = self._run_salus("run", "--engine", "mir", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
        self.assertEqual(mir_res.stdout, ast_res.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "volume_3d_measure"
            build_res = self._run_salus("build", "-o", str(exe), str(ENTRY.relative_to(ROOT)))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

    def test_salproj_verify_and_tests_pass(self):
        verify_res = self._run_salus("verify", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(verify_res.returncode, 0, verify_res.stderr)
        self.assertIn("7 IDs, 0 issues", verify_res.stdout)

        test_res = self._run_salus("test", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(test_res.returncode, 0, test_res.stderr)
        self.assertIn("3 passed, 0 failed, 0 errors", test_res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
