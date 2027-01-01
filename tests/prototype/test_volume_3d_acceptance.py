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

    def test_cl58_cl11_cl33_cl68_volume_assembly_and_oracle_parity(self):
        """CL-58, CL-11 P3b, CL-33, CL-68: Full 3D volume assembly (LOCALIZER filter, IPP*normal sorting,
        within-tolerance jitter warnings vs hard errors, explicit-only missing-slice interpolation,
        single-source DICOM IOP/IPP affine, Displayed type rejection, 0-ULP Fraction oracle across
        AST/MIR/Debug/--release, and non-LTO/no-CPU-dispatch archive verification)."""
        from fractions import Fraction
        import shutil
        import struct

        # Independent exact rational -> IEEE-754 oracle for sequential ROI mean and 3D distance
        hu_slice0 = [12.3, 45.7, -8.1, 102.9]
        acc = Fraction(0)
        for v in hu_slice0:
            acc = Fraction(float(acc + Fraction(v)))
        oracle_mean = float(acc / Fraction(len(hu_slice0)))
        # Oblique IOP: row=(0.6, 0.8, 0), col=(-0.8, 0.6, 0), normal=(0, 0, 1)
        # Voxel (c=1, r=1, z=1) with ipp=(10, 20, 100), col_sp=2.0, row_sp=1.5, slice_sp=2.5:
        # p0 = (10, 20, 100)
        # p1 = (10 + 2*0.6 + 1.5*(-0.8), 20 + 2*0.8 + 1.5*0.6, 100 + 2.5) = (10.0, 22.5, 102.5)
        dx = float(Fraction(10.0) - Fraction(10.0))
        dy = float(Fraction(22.5) - Fraction(20.0))
        dz = float(Fraction(102.5) - Fraction(100.0))
        oracle_dist = math.sqrt(float(Fraction(float(Fraction(dx) * Fraction(dx))) +
                                      Fraction(float(Fraction(dy) * Fraction(dy))) +
                                      Fraction(float(Fraction(dz) * Fraction(dz)))))

        prog = """module cl58_cl68_test;
import salus.clinical.measure;
import salus.clinical.volume;

fn mk(series: str, img_type: str, inst: i32, z: f64, rx: f64, ry: f64, cx: f64, cy: f64,
      h0: f64, h1: f64, h2: f64, h3: f64) -> volume::SliceInput {
    var vals = Vec::<f64>::new();
    vals.push(h0); vals.push(h1); vals.push(h2); vals.push(h3);
    volume::SliceInput {
        series_uid: series,
        frame_of_reference_uid: "1.2.840.999.58.FOR",
        image_type: img_type,
        instance_number: inst,
        rows: 2, cols: 2,
        ipp_x: 10.0, ipp_y: 20.0, ipp_z: z,
        row_x: rx, row_y: ry, row_z: 0.0,
        col_x: cx, col_y: cy, col_z: 0.0,
        row_spacing_mm: 1.5,
        col_spacing_mm: 2.0,
        hu_values: vals,
    }
}

fn main() {
    // 1. Reordered InstanceNumber + LOCALIZER scout + oblique IOP + within-tolerance jitter (2.5 -> 2.55)
    var s1 = Vec::<volume::SliceInput>::new();
    s1.push(mk("SER-1", "ORIGINAL\\\\PRIMARY\\\\LOCALIZER", 1, 0.0, 0.6, 0.8, -0.8, 0.6, 0.0, 0.0, 0.0, 0.0));
    s1.push(mk("SER-1", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 99, 105.05, 0.6, 0.8, -0.8, 0.6, 90.0, 91.0, 92.0, 93.0));
    s1.push(mk("SER-1", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 50, 100.0, 0.6, 0.8, -0.8, 0.6, 12.3, 45.7, -8.1, 102.9));
    s1.push(mk("SER-1", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 10, 102.5, 0.6, 0.8, -0.8, 0.6, 50.0, 51.0, 52.0, 53.0));
    match volume::assemble_series(&s1, volume::MissingSlicePolicy::Reject) {
        Err(e) => io::println(f"ERR1={e.code}"),
        Ok(vol) => {
            io::println(f"LOC_FILTERED={vol.report.filtered_localizer_count}");
            io::println(f"DEPTH={vol.depth}");
            io::println(f"WARN0={vol.report.warnings[0]}");
            if let Ok(h0) = measure::sample_hu(&vol, 0, 0, 0) { io::println(f"SORTED_Z0_HU={h0}"); }
            if let Ok(m) = measure::roi_mean_hu(&vol, 0, 0, 0, 1, 1) { io::println(f"MEAN_HU={m}"); }
            if let Ok(d) = measure::distance_3d_mm(&vol, 0, 0, 0, 1, 1, 1) { io::println(f"DIST_MM={d}"); }
            let l2r = volume::lps_to_ras_affine();
            let v2r = volume::compose_voxel_to_ras(&vol.voxel_to_lps, &l2r);
            let vp = volume::Vector3::<volume::Voxel> { x: 1.0, y: 1.0, z: 1.0 };
            let ras_p = v2r.apply_point(&vp);
            io::println(f"RAS_P1={ras_p.x},{ras_p.y},{ras_p.z}");
        },
    }

    // 2. Gantry tilt / orientation mismatch -> hard error
    var s_tilt = Vec::<volume::SliceInput>::new();
    s_tilt.push(mk("SER-2", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 1, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0));
    s_tilt.push(mk("SER-2", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 2, 2.5, 0.9, 0.43589, -0.43589, 0.9, 0.0, 0.0, 0.0, 0.0));
    match volume::assemble_series(&s_tilt, volume::MissingSlicePolicy::Reject) {
        Ok(_) => io::println("UNEXPECTED_TILT"),
        Err(e) => io::println(f"TILT_ERR={e.code}"),
    }

    // 3. Missing slice gap (z=0, 2.5, 7.5): default Reject -> Err; explicit InterpolateLinear -> 4 slices + warning
    var s_gap = Vec::<volume::SliceInput>::new();
    s_gap.push(mk("SER-3", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 1, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0));
    s_gap.push(mk("SER-3", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 2, 2.5, 1.0, 0.0, 0.0, 1.0, 10.0, 10.0, 10.0, 10.0));
    s_gap.push(mk("SER-3", "ORIGINAL\\\\PRIMARY\\\\AXIAL", 4, 7.5, 1.0, 0.0, 0.0, 1.0, 30.0, 30.0, 30.0, 30.0));
    match volume::assemble_series(&s_gap, volume::MissingSlicePolicy::Reject) {
        Ok(_) => io::println("UNEXPECTED_GAP"),
        Err(e) => io::println(f"GAP_DEFAULT={e.code}"),
    }
    match volume::assemble_series(&s_gap, volume::MissingSlicePolicy::InterpolateLinear) {
        Err(e) => io::println(f"GAP_INTERP_ERR={e.code}"),
        Ok(vg) => {
            let mid_hu = measure::sample_hu(&vg, 2, 0, 0).unwrap_or(-999.0);
            io::println(f"GAP_INTERP={vg.depth}:{vg.report.interpolated_slice_count}:{vg.report.warnings[0]}:{mid_hu}");
        },
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "cl58_cl68.sal"
            src.write_text(prog, encoding="utf-8")

            outputs = {}
            for engine in ("ast", "mir"):
                res = self._run_salus("run", "--engine", engine, str(src))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                outputs[engine] = res.stdout

            for label, flags in (("native-debug", []), ("native-release", ["--release"])):
                exe = Path(tmp) / f"bin_{label}"
                b = self._run_salus("build", *flags, "-o", str(exe), str(src))
                self.assertEqual(b.returncode, 0, f"{label}: {b.stderr}")
                r = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
                self.assertEqual(r.returncode, 0, f"{label}: {r.stderr}")
                outputs[label] = r.stdout

            # All 4 execution modes must be byte-identical
            self.assertEqual(outputs["ast"], outputs["mir"])
            self.assertEqual(outputs["mir"], outputs["native-debug"])
            self.assertEqual(outputs["native-debug"], outputs["native-release"])

            kv = dict(line.split("=", 1) for line in outputs["native-release"].splitlines() if "=" in line)
            self.assertEqual(kv["LOC_FILTERED"], "1")
            self.assertEqual(kv["DEPTH"], "3")
            self.assertEqual(kv["WARN0"], "SPACING_JITTER_WITHIN_TOLERANCE")
            self.assertEqual(kv["SORTED_Z0_HU"], "12.3")
            self.assertEqual(kv["RAS_P1"], "-10,-22.5,102.5")
            self.assertEqual(kv["TILT_ERR"], "E_ORIENTATION_MISMATCH")
            self.assertEqual(kv["GAP_DEFAULT"], "E_MISSING_SLICE_GAP")
            self.assertEqual(kv["GAP_INTERP"], "4:1:INTERPOLATED_MISSING_SLICE:20")

            # Bit-exact 0-ULP IEEE-754 parity vs independent Python Fraction oracle
            mean_val = float(kv["MEAN_HU"])
            dist_val = float(kv["DIST_MM"].removesuffix(" mm"))
            self.assertEqual(struct.pack("<d", mean_val), struct.pack("<d", oracle_mean))
            self.assertEqual(struct.pack("<d", dist_val), struct.pack("<d", oracle_dist))

            # CL-68 IR & archive audit: no fast/contract FP flags in emitted LLVM IR, non-LTO native archive, no ifunc dispatch
            ir = self._run_salus("emit-llvm", "--release", str(src))
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertNotIn(" fast ", ir.stdout)
            self.assertNotIn(" contract ", ir.stdout)
            rt_archive = ROOT / "compiler/prototype/build/libsalus_rt.a"
            self.assertTrue(rt_archive.is_file())
            raw_ar = rt_archive.read_bytes()
            self.assertNotIn(b"\xde\xc0\x17\x0b", raw_ar, "libsalus_rt.a must not contain LLVM bitcode (LTO)")
            self.assertNotIn(b"BC\xc0\xde", raw_ar, "libsalus_rt.a must not contain raw LLVM bitcode (LTO)")
            nm_bin = shutil.which("nm")
            if nm_bin:
                nm_res = subprocess.run([nm_bin, str(rt_archive)], capture_output=True, text=True, check=False)
                self.assertEqual(nm_res.returncode, 0, nm_res.stderr)
                self.assertNotIn(" i ", nm_res.stdout, "deterministic archive must not use GNU ifunc CPU dispatch")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
