#!/usr/bin/env python3
"""Tests for #40 (release hardening & strip) and #530 (PHI-free panics; retired symbols/signing)."""

import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler" / "prototype" / "build" / "salus"


class ReleaseSecurityTests(unittest.TestCase):
    SAMPLE = """module release_demo;

fn compute(x: i32) -> i32 {
    assert(x > 0);
    x * 2
}

fn main() {
    let secret_patient = Phi::new("SYNTHETIC_PHI_JOHN_DOE_9999");
    let _ = secret_patient;
    io::println(compute(21));
}
"""

    # --- #40: Release build hardening, strip, and no trace hooks (CL-01) ---

    def test_release_build_refuses_trace_and_sanitizer(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "demo.sal"
            out = Path(td) / "demo"
            src.write_text(self.SAMPLE, encoding="utf-8")

            r_trace = subprocess.run(
                [str(SALUS), "build", "--release", "--trace-mir", "-o", str(out), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_trace.returncode, 2, r_trace.stderr)
            self.assertIn("--release", r_trace.stderr)

            r_san = subprocess.run(
                [str(SALUS), "build", "--release", "--sanitize-native", "-o", str(out), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_san.returncode, 2, r_san.stderr)
            self.assertIn("--release", r_san.stderr)

            r_tr_res = subprocess.run(
                [str(SALUS), "build", "--release", "--trace-result", "-o", str(out), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_tr_res.returncode, 2, r_tr_res.stderr)
            self.assertIn("--release", r_tr_res.stderr)

            r_tr_tasks = subprocess.run(
                [str(SALUS), "build", "--release", "--trace-tasks", "-o", str(out), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_tr_tasks.returncode, 2, r_tr_tasks.stderr)
            self.assertIn("--release", r_tr_tasks.stderr)

    def test_release_binary_hardening_and_no_trace_hooks_vs_control(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "demo.sal"
            rel_bin = Path(td) / "demo_release"
            ctl_bin = Path(td) / "demo_traced"
            src.write_text(self.SAMPLE, encoding="utf-8")

            r_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)
            run_rel = subprocess.run([str(rel_bin)], capture_output=True, text=True)
            self.assertEqual(run_rel.returncode, 0, run_rel.stderr)
            self.assertEqual(run_rel.stdout, "42\n")

            # Control build with --trace-mir must contain trace hook symbols; release must NOT.
            r_ctl = subprocess.run(
                [str(SALUS), "build", "--trace-mir", "-o", str(ctl_bin), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_ctl.returncode, 0, r_ctl.stderr)

            rel_bytes = rel_bin.read_bytes()
            ctl_bytes = ctl_bin.read_bytes()
            self.assertNotIn(b"mir.call", rel_bytes)
            self.assertNotIn(b"salus_hit", rel_bytes)
            self.assertIn(b"mir.call", ctl_bytes)
            self.assertIn(b"salus_hit", ctl_bytes)

            if platform.system() == "Darwin":
                otool_hdr = subprocess.run(["otool", "-hv", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(otool_hdr.returncode, 0, otool_hdr.stderr)
                self.assertIn("PIE", otool_hdr.stdout)
                otool_load = subprocess.run(["otool", "-l", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(otool_load.returncode, 0, otool_load.stderr)
                self.assertNotIn("__DWARF", otool_load.stdout)
                nm_rel = subprocess.run(["nm", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(nm_rel.returncode, 0, nm_rel.stderr)
                self.assertNotIn("salus_hit", nm_rel.stdout)
                nm_ctl = subprocess.run(["nm", str(ctl_bin)], capture_output=True, text=True)
                self.assertEqual(nm_ctl.returncode, 0, nm_ctl.stderr)
                self.assertIn("salus_hit", nm_ctl.stdout)
            elif platform.system() == "Linux":
                readelf_l = subprocess.run(["readelf", "-l", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(readelf_l.returncode, 0, readelf_l.stderr)
                self.assertIn("GNU_RELRO", readelf_l.stdout)
                readelf_d = subprocess.run(["readelf", "-d", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(readelf_d.returncode, 0, readelf_d.stderr)
                self.assertIn("BIND_NOW", readelf_d.stdout)
                readelf_s = subprocess.run(["readelf", "-S", str(rel_bin)], capture_output=True, text=True)
                self.assertEqual(readelf_s.returncode, 0, readelf_s.stderr)
                self.assertNotIn(".debug_info", readelf_s.stdout)
                self.assertNotIn(".debug_line", readelf_s.stdout)
                nm_rel = subprocess.run(["nm", str(rel_bin)], capture_output=True, text=True)
                if nm_rel.returncode == 0:
                    self.assertNotIn("salus_hit", nm_rel.stdout)
                else:
                    self.assertIn("no symbols", nm_rel.stderr.lower(), nm_rel.stderr)
                nm_dyn = subprocess.run(["nm", "-D", str(rel_bin)], capture_output=True, text=True)
                self.assertNotIn("salus_hit", nm_dyn.stdout)
                nm_ctl = subprocess.run(["nm", str(ctl_bin)], capture_output=True, text=True)
                self.assertEqual(nm_ctl.returncode, 0, nm_ctl.stderr)
                self.assertIn("salus_hit", nm_ctl.stdout)

    def test_release_binary_excludes_recording_code_and_symbols(self):
        forbidden = (b"save_recording", b"RecordSession", b"SALNAT01", b"recording_file")
        cases = (
            ("basic_sync", self.SAMPLE, 0, "42\n"),
            (
                "owning_sync",
                """module owning_release;
struct Guard {
    label: str;
    ~Guard() { }
}
fn main() {
    let g = Guard { label: "ok" };
    io::println(g.label);
}
""",
                0,
                "ok\n",
            ),
            (
                "sync_result",
                """module sync_result_release;
fn main() -> Result<void> {
    io::println("result-ok");
    return Ok(());
}
""",
                0,
                "result-ok\n",
            ),
            (
                "async_main",
                """module async_release;
async fn worker() -> i32 { 7 }
async fn main() {
    let v = worker().await;
    io::println(v);
}
""",
                0,
                "7\n",
            ),
            (
                "async_result",
                """module async_result_release;
async fn main() -> Result<void> {
    io::println("async-result-ok");
    return Ok(());
}
""",
                0,
                "async-result-ok\n",
            ),
        )
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, code, expect_exit, expect_out in cases:
                with self.subTest(case=name):
                    src = root / f"{name}.sal"
                    rel_bin = root / f"{name}_release"
                    src.write_text(code, encoding="utf-8")

                    built = subprocess.run(
                        [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                        capture_output=True, text=True,
                    )
                    self.assertEqual(built.returncode, 0, built.stderr)

                    run = subprocess.run([str(rel_bin)], capture_output=True, text=True)
                    self.assertEqual(run.returncode, expect_exit, run.stderr)
                    self.assertEqual(run.stdout, expect_out)

                    denied_salrec = root / f"{name}_denied.salrec"
                    for flag in ("--record", "--embed-input"):
                        argv = [str(rel_bin), flag] + ([str(denied_salrec)] if flag == "--record" else [])
                        denied = subprocess.run(argv, capture_output=True, text=True)
                        self.assertEqual(denied.returncode, 2, f"{name} {flag}: {denied.stdout!r} {denied.stderr!r}")
                        self.assertEqual(denied.stdout, "", f"{name} {flag} ran program body unexpectedly")
                        self.assertTrue(
                            "--release" in denied.stderr or "usage:" in denied.stderr,
                            denied.stderr,
                        )
                        self.assertFalse(denied_salrec.exists(), f"{name} wrote unexpected .salrec")

                    raw = rel_bin.read_bytes()
                    for marker in forbidden:
                        self.assertNotIn(marker, raw, f"{marker!r} leaked into --release binary for {name}")

                    if shutil.which("nm"):
                        nm_text = ""
                        nm_rel = subprocess.run(["nm", str(rel_bin)], capture_output=True, text=True)
                        if nm_rel.returncode == 0:
                            nm_text += nm_rel.stdout
                        else:
                            self.assertIn("no symbols", nm_rel.stderr.lower(), nm_rel.stderr)
                        nm_dyn = subprocess.run(["nm", "-D", str(rel_bin)], capture_output=True, text=True)
                        if nm_dyn.returncode == 0:
                            nm_text += nm_dyn.stdout
                        for marker in (b"save_recording", b"RecordSession", b"recording_file"):
                            self.assertNotIn(marker.decode("ascii"), nm_text, f"{marker!r} symbol in {name}")

            # Debug build control must still embed recording template and support --record + replay.
            ctl_src = root / "ctl.sal"
            ctl_bin = root / "ctl_debug"
            salrec = root / "ctl.salrec"
            state_dir = root / "state"
            ctl_src.write_text(self.SAMPLE, encoding="utf-8")

            built_ctl = subprocess.run(
                [str(SALUS), "build", "-o", str(ctl_bin), str(ctl_src)],
                capture_output=True, text=True,
            )
            self.assertEqual(built_ctl.returncode, 0, built_ctl.stderr)
            self.assertIn(b"SALNAT01", ctl_bin.read_bytes())

            env = dict(os.environ, XDG_STATE_HOME=str(state_dir))
            rec_run = subprocess.run(
                [str(ctl_bin), "--record", str(salrec)],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(rec_run.returncode, 0, rec_run.stderr)
            self.assertEqual(rec_run.stdout, "42\n")
            self.assertTrue(salrec.is_file())

            rep_run = subprocess.run(
                [str(SALUS), "replay", str(salrec)],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(rep_run.returncode, 0, rep_run.stderr)
            self.assertEqual(rep_run.stdout, "42\n")

    # --- Release panic behavior & retirement of release_symbols/release_sign (#530) ---

    def test_release_panic_never_leaks_phi(self):
        self.assertFalse((ROOT / "tools/release_symbols.py").exists())
        self.assertFalse((ROOT / "tools/release_sign.py").exists())
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "demo.sal"
            rel_bin = Path(td) / "demo_release"
            panic_sample = self.SAMPLE.replace("io::println(compute(21));", "io::println(compute(0));")
            src.write_text(panic_sample, encoding="utf-8")

            r_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)

            # Execute actual panicking --release binary and verify PHI never appears in panic output.
            crash_run = subprocess.run([str(rel_bin)], capture_output=True, text=True)
            self.assertEqual(crash_run.returncode, 1, crash_run.stderr)
            self.assertEqual(crash_run.stdout, "")
            self.assertIn("[E_RUNTIME] assertion failed", crash_run.stderr)
            self.assertNotIn("SYNTHETIC_PHI", crash_run.stdout + crash_run.stderr)
            self.assertNotIn("JOHN_DOE", crash_run.stdout + crash_run.stderr)
            m_line = re.search(r":(\d+):\d+: \[E_RUNTIME\]", crash_run.stderr)
            self.assertIsNotNone(m_line, crash_run.stderr)

    def test_release_strips_source_directory_paths(self):
        with tempfile.TemporaryDirectory() as td:
            sub = Path(td) / "secret_build_host_dir"
            sub.mkdir()
            src = sub / "demo.sal"
            rel_bin = Path(td) / "demo_rel"
            src.write_text(self.SAMPLE.replace("compute(21)", "compute(0)"), encoding="utf-8")

            r_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)
            self.assertNotIn(b"secret_build_host_dir", rel_bin.read_bytes())

            crash = subprocess.run([str(rel_bin)], capture_output=True, text=True)
            self.assertEqual(crash.returncode, 1)
            self.assertNotIn("secret_build_host_dir", crash.stderr)
            self.assertIn("demo.sal:", crash.stderr)

            # Multi-file async task build under --release must also strip build-host paths
            helper = sub / "helper.sal"
            task_entry = sub / "async_entry.sal"
            async_bin = Path(td) / "async_rel"
            helper.write_text("module helper;\nexport fn trip() { assert(false); }\n", encoding="utf-8")
            task_entry.write_text(
                "module app;\nimport helper;\nasync fn main() { let _t = time::now(); helper::trip(); }\n",
                encoding="utf-8",
            )
            r_async = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(async_bin), str(task_entry)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_async.returncode, 0, r_async.stderr)
            self.assertNotIn(b"secret_build_host_dir", async_bin.read_bytes())

            async_crash = subprocess.run([str(async_bin)], capture_output=True, text=True)
            self.assertEqual(async_crash.returncode, 1)
            self.assertNotIn("secret_build_host_dir", async_crash.stderr)
            self.assertIn("helper.sal:", async_crash.stderr)

    # --- Release safety trap & unwind parity ---

    def _run_four_engines(self, source: str, name: str = "case.sal") -> dict[str, tuple[int, str, str]]:
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            (td_path / name).write_text(source, encoding="utf-8")

            chk = subprocess.run(
                [str(SALUS), "check", name],
                cwd=td, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual((chk.returncode, chk.stdout, chk.stderr), (0, "", ""), f"check failed:\n{chk.stderr}")

            ast = subprocess.run(
                [str(SALUS), "run", "--engine", "ast", name],
                cwd=td, capture_output=True, text=True, timeout=60,
            )
            mir = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", name],
                cwd=td, capture_output=True, text=True, timeout=60,
            )

            b_dbg = subprocess.run(
                [str(SALUS), "build", "-o", "dbg.out", name],
                cwd=td, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual((b_dbg.returncode, b_dbg.stdout, b_dbg.stderr), (0, "", ""), f"debug build failed:\n{b_dbg.stderr}")
            dbg = subprocess.run(["./dbg.out"], cwd=td, capture_output=True, text=True, timeout=60)

            b_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", "rel.out", name],
                cwd=td, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual((b_rel.returncode, b_rel.stdout, b_rel.stderr), (0, "", ""), f"release build failed:\n{b_rel.stderr}")
            rel = subprocess.run(["./rel.out"], cwd=td, capture_output=True, text=True, timeout=60)

            return {
                label: (proc.returncode, proc.stdout, proc.stderr)
                for label, proc in (("ast", ast), ("mir", mir), ("debug", dbg), ("release", rel))
            }

    def test_release_preserves_safety_traps_with_four_engine_parity(self):
        cases = [
            (
                "i32_add_overflow",
                'module m;\nfn main() {\n    let a: i32 = 2147483647;\n    io::println("before");\n    io::println(a + 1);\n    io::println("after");\n}\n',
                "i32 overflow in `+`",
            ),
            (
                "i32_min_div_neg1",
                'module m;\nfn main() {\n    let a: i32 = -2147483648;\n    let b: i32 = -1;\n    io::println("before");\n    io::println(a / b);\n    io::println("after");\n}\n',
                "i32 overflow in `/`",
            ),
            (
                "i32_div_zero",
                'module m;\nfn main() {\n    let a: i32 = 7;\n    let b: i32 = 0;\n    io::println("before");\n    io::println(a / b);\n    io::println("after");\n}\n',
                "i32 division by zero",
            ),
            (
                "i32_rem_zero",
                'module m;\nfn main() {\n    let a: i32 = 7;\n    let b: i32 = 0;\n    io::println("before");\n    io::println(a % b);\n    io::println("after");\n}\n',
                "i32 division by zero",
            ),
            (
                "i32_min_rem_neg1",
                'module m;\nfn main() {\n    let a: i32 = -2147483648;\n    let b: i32 = -1;\n    io::println("before");\n    io::println(a % b);\n    io::println("after");\n}\n',
                "i32 overflow in `%`",
            ),
            (
                "i64_add_overflow",
                'module m;\nfn main() {\n    let a: i64 = 9223372036854775807;\n    io::println("before");\n    io::println(a + 1);\n    io::println("after");\n}\n',
                "i64 overflow in `+`",
            ),
            (
                "u32_add_overflow",
                'module m;\nfn main() {\n    let a: u32 = 4294967295;\n    io::println("before");\n    io::println(a + 1);\n    io::println("after");\n}\n',
                "u32 overflow in `+`",
            ),
            (
                "u64_sub_underflow",
                'module m;\nfn main() {\n    let a: u64 = 0;\n    io::println("before");\n    io::println(a - 1);\n    io::println("after");\n}\n',
                "u64 overflow in `-`",
            ),
            (
                "i32_shift_oob",
                'module m;\nfn main() {\n    let a: i32 = 1;\n    let s: i32 = 32;\n    io::println("before");\n    io::println(a << s);\n    io::println("after");\n}\n',
                "i32 shift count out of range [0, 31]",
            ),
            (
                "array_oob_high",
                'module m;\nfn main() {\n    let xs = [10, 20, 30];\n    let i: i32 = 3;\n    io::println("before");\n    io::println(xs[i]);\n    io::println("after");\n}\n',
                "array index out of bounds",
            ),
            (
                "array_oob_neg",
                'module m;\nfn main() {\n    let xs = [10, 20, 30];\n    let i: i32 = -1;\n    io::println("before");\n    io::println(xs[i]);\n    io::println("after");\n}\n',
                "array index out of bounds",
            ),
            (
                "vec_oob",
                'module m;\nfn main() {\n    var v = Vec::<i32>::new();\n    v.push(1);\n    let i: i32 = 1;\n    io::println("before");\n    io::println(v[i]);\n    io::println("after");\n}\n',
                "Vec index out of bounds",
            ),
            (
                "assert_false",
                'module m;\nfn main() {\n    io::println("before");\n    assert(1 > 2);\n    io::println("after");\n}\n',
                "assertion failed",
            ),
            (
                "bounded_loop_exceeded",
                'module m;\nfn main() {\n    var i: i32 = 0;\n    io::println("before");\n    #[bounded(3)]\n    while i < 10 {\n        i += 1;\n    }\n    io::println("after");\n}\n',
                "bounded loop exceeded iteration limit 3",
            ),
            (
                "precondition_failed",
                'module m;\nfn guard_fn(x: i32) -> i32 pre(x > 0) { x }\nfn main() {\n    io::println("before");\n    io::println(guard_fn(0));\n    io::println("after");\n}\n',
                "precondition failed in `guard_fn`",
            ),
            (
                "postcondition_failed",
                'module m;\nfn post_fn(x: i32) -> i32 post(r: r > 0) { x }\nfn main() {\n    io::println("before");\n    io::println(post_fn(0));\n    io::println("after");\n}\n',
                "postcondition failed in `post_fn`",
            ),
            (
                "f64_overflow",
                'module m;\nfn main() {\n    let a = 1e300;\n    io::println("before");\n    io::println(a * a);\n    io::println("after");\n}\n',
                "numeric overflow: the result of `*` is not a finite f64",
            ),
            (
                "f64_zero_div_zero",
                'module m;\nfn main() {\n    let a = 0.0;\n    let b = 0.0;\n    io::println("before");\n    io::println(a / b);\n    io::println("after");\n}\n',
                "division by zero",
            ),
            (
                "f32_overflow",
                'module m;\nfn main() {\n    let a: f32 = 1e30;\n    io::println("before");\n    io::println(a * a);\n    io::println("after");\n}\n',
                "numeric overflow: the result of `*` is not a finite f32",
            ),
            (
                "duration_nan",
                'module m;\nfn main() {\n    io::println("before");\n    io::println(Duration::from_secs_f64(f64::NAN, round: Nearest));\n    io::println("after");\n}\n',
                "Duration conversion requires finite seconds",
            ),
            (
                "duration_overflow",
                'module m;\nfn main() {\n    io::println("before");\n    io::println(Duration::from_secs_f64(1e12, round: Nearest));\n    io::println("after");\n}\n',
                "Duration conversion is outside the signed 64-bit nanosecond range",
            ),
            (
                "i32_unit_overflow",
                'module m;\nfn main() {\n    let a: i32[kg] = 2147483647[kg];\n    io::println("before");\n    io::println(a as i32[mg]);\n    io::println("after");\n}\n',
                "i32 unit conversion overflow",
            ),
        ]
        for case_id, source, expected_msg in cases:
            with self.subTest(case=case_id):
                res = self._run_four_engines(source)
                rel_rc, rel_out, rel_err = res["release"]
                self.assertEqual(rel_rc, 1, f"release did not trap with rc=1: {res['release']}")
                self.assertEqual(rel_out, "before\n", f"release stdout mismatch: {rel_out!r}")
                self.assertIn(f"[E_RUNTIME] {expected_msg}", rel_err, rel_err)
                for engine in ("ast", "mir", "debug"):
                    self.assertEqual(
                        res[engine], res["release"],
                        f"{engine} differed from release on {case_id}: {res[engine]!r} vs {res['release']!r}",
                    )

    def test_release_preserves_unwind_drop_order_on_trap(self):
        cases = [
            (
                "unwind_on_i32_overflow",
                '''module unwind_ovf;
struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }
}
fn inner(x: i32) -> i32 {
    let g_in_1 = Guard { label: "in-1" };
    let g_in_2 = Guard { label: "in-2" };
    x + 1
}
fn main() {
    let g_main = Guard { label: "main" };
    io::println("before");
    io::println(inner(2147483647));
    io::println("after");
}
''',
                (1, "before\n", "audit:in-2\naudit:in-1\naudit:main\ncase.sal:9:7: [E_RUNTIME] i32 overflow in `+`\n"),
            ),
            (
                "unwind_on_array_oob",
                '''module unwind_oob;
struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }
}
fn inner(i: i32) -> i32 {
    let g_in_1 = Guard { label: "in-1" };
    let xs: [i32; 2] = [10, 20];
    let g_in_2 = Guard { label: "in-2" };
    xs[i]
}
fn main() {
    let g_main = Guard { label: "main" };
    io::println("before");
    io::println(inner(5));
    io::println("after");
}
''',
                (1, "before\n", "audit:in-2\naudit:in-1\naudit:main\ncase.sal:10:7: [E_RUNTIME] array index out of bounds\n"),
            ),
        ]
        for case_id, source, expected in cases:
            with self.subTest(case=case_id):
                res = self._run_four_engines(source)
                self.assertEqual(res["release"], expected)
                for engine in ("ast", "mir", "debug"):
                    self.assertEqual(
                        res[engine], res["release"],
                        f"{engine} differed from release on {case_id}: {res[engine]!r} vs {res['release']!r}",
                    )

    def test_release_phi_reveal_fails_closed_without_audit_log(self):
        import hashlib
        import json

        sync_src = '''module release_phi_audit;
fn main() {
    let p = Phi::new("SYNTHETIC_PHI_SECRET_42");
    let shown = p.reveal("clinical-review");
    io::println(shown);
}
'''
        async_src = '''module release_phi_audit_async;
async fn worker() -> str {
    let p = Phi::new("SYNTHETIC_PHI_SECRET_42");
    p.reveal("clinical-review")
}
async fn main() {
    let shown = worker().await;
    io::println(shown);
}
'''
        trace_only_src = '''module release_trace_only;
fn main() {
    trace::audit("step-ok");
    io::println("done");
}
'''
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            sync_sal = root / "sync_phi.sal"
            sync_bin = root / "sync_phi_rel"
            async_sal = root / "async_phi.sal"
            async_bin = root / "async_phi_rel"
            trace_sal = root / "trace_only.sal"
            trace_bin = root / "trace_only_rel"
            sync_sal.write_text(sync_src, encoding="utf-8")
            async_sal.write_text(async_src, encoding="utf-8")
            trace_sal.write_text(trace_only_src, encoding="utf-8")

            for src_path, bin_path in ((sync_sal, sync_bin), (async_sal, async_bin), (trace_sal, trace_bin)):
                bld = subprocess.run(
                    [str(SALUS), "build", "--release", "-o", str(bin_path), str(src_path)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(bld.returncode, 0, bld.stderr)

            base_env = dict(os.environ)
            base_env.pop("SALUS_AUDIT_LOG", None)
            base_env.pop("SALUS_AUDIT_REQUIRED", None)

            for kind, bin_path in (("sync", sync_bin), ("async", async_bin)):
                for log_val in (None, ""):
                    with self.subTest(kind=kind, log_val=log_val):
                        env = dict(base_env)
                        if log_val is not None:
                            env["SALUS_AUDIT_LOG"] = log_val
                        run = subprocess.run([str(bin_path)], env=env, capture_output=True, text=True, timeout=30)
                        self.assertEqual(run.returncode, 1, f"{kind}: {run.stdout!r} {run.stderr!r}")
                        self.assertEqual(run.stdout, "", f"{kind}: PHI leaked on stdout: {run.stdout!r}")
                        self.assertIn("[E_RUNTIME]", run.stderr)
                        self.assertIn("SALUS_AUDIT_LOG", run.stderr)
                        self.assertNotIn("SYNTHETIC_PHI_SECRET_42", run.stdout + run.stderr)
                        self.assertNotIn("audit:clinical-review", run.stderr)

                with self.subTest(kind=kind, audit_log="valid"):
                    log_path = root / f"{kind}_audit.jsonl"
                    env = dict(base_env, SALUS_AUDIT_LOG=str(log_path))
                    run = subprocess.run([str(bin_path)], env=env, capture_output=True, text=True, timeout=30)
                    self.assertEqual(run.returncode, 0, run.stderr)
                    self.assertEqual(run.stdout, "SYNTHETIC_PHI_SECRET_42\n")
                    self.assertIn("audit:clinical-review\n", run.stderr)
                    lines = log_path.read_text(encoding="utf-8").splitlines()
                    self.assertEqual(len(lines), 1)
                    rec = json.loads(lines[0])
                    self.assertEqual(rec["seq"], 1)
                    self.assertEqual(rec["event"], "phi_reveal")
                    self.assertEqual(rec["detail"], "clinical-review")
                    self.assertEqual(rec["prev"], "0" * 64)
                    core = json.dumps(
                        {"seq": rec["seq"], "event": rec["event"], "detail": rec["detail"], "prev": rec["prev"]},
                        separators=(",", ":"),
                    )
                    self.assertEqual(rec["hash"], hashlib.sha256(core.encode("utf-8")).hexdigest())

            # Non-PHI trace::audit in --release must continue working without SALUS_AUDIT_LOG.
            tr_run = subprocess.run([str(trace_bin)], env=base_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(tr_run.returncode, 0, tr_run.stderr)
            self.assertEqual(tr_run.stdout, "done\n")
            self.assertIn("audit:step-ok\n", tr_run.stderr)

    def test_release_anti_attach_flag_is_opt_in(self):
        cases = (
            ("sync", self.SAMPLE, "42\n"),
            (
                "async",
                """module async_anti_attach;
async fn worker() -> i32 { 7 }
async fn main() {
    io::println(worker().await);
}
""",
                "7\n",
            ),
            (
                "async_result",
                """module async_res_anti_attach;
async fn main() -> Result<void> {
    if env::arg_count() < 0 { return Err(Error::OutOfRange(0, 0, 1)); }
    io::println("async-res-ok");
    return Ok(());
}
""",
                "async-res-ok\n",
            ),
        )
        rt_free_src = """module rt_free_anti_attach;
fn main() {
    let x = 1 + 2;
    let _ = x;
}
"""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            sync_src = root / "sync.sal"
            sync_src.write_text(self.SAMPLE, encoding="utf-8")
            rt_free_sal = root / "rt_free.sal"
            rt_free_sal.write_text(rt_free_src, encoding="utf-8")

            bad_build = subprocess.run(
                [str(SALUS), "build", "--anti-attach", "-o", str(root / "bad_out"), str(sync_src)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(bad_build.returncode, 2, bad_build.stderr)
            self.assertIn("--release", bad_build.stderr)

            bad_emit = subprocess.run(
                [str(SALUS), "emit-llvm", "--anti-attach", str(sync_src)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(bad_emit.returncode, 2, bad_emit.stderr)
            self.assertIn("--release", bad_emit.stderr)

            bad_nort = subprocess.run(
                [str(SALUS), "emit-llvm", "--release", "--anti-attach", "--no-salus-runtime", str(rt_free_sal)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(bad_nort.returncode, 2, bad_nort.stderr)
            self.assertIn("--no-salus-runtime", bad_nort.stderr)

            for name, code, expect_out in cases:
                with self.subTest(case=name):
                    src = root / f"{name}.sal"
                    src.write_text(code, encoding="utf-8")

                    def_ir = subprocess.run(
                        [str(SALUS), "emit-llvm", "--release", str(src)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertEqual(def_ir.returncode, 0, def_ir.stderr)
                    self.assertNotIn("salus_release_harden_anti_attach", def_ir.stdout)

                    anti_ir = subprocess.run(
                        [str(SALUS), "emit-llvm", "--release", "--anti-attach", str(src)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertEqual(anti_ir.returncode, 0, anti_ir.stderr)
                    self.assertIn("call void @salus_release_harden_anti_attach()", anti_ir.stdout)

                    def_bin = root / f"{name}_rel"
                    anti_bin = root / f"{name}_rel_anti"
                    b_def = subprocess.run(
                        [str(SALUS), "build", "--release", "-o", str(def_bin), str(src)],
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(b_def.returncode, 0, b_def.stderr)
                    b_anti = subprocess.run(
                        [str(SALUS), "build", "--release", "--anti-attach", "-o", str(anti_bin), str(src)],
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(b_anti.returncode, 0, b_anti.stderr)

                    r_def = subprocess.run([str(def_bin)], capture_output=True, text=True, timeout=30)
                    self.assertEqual(r_def.returncode, 0, r_def.stderr)
                    self.assertEqual(r_def.stdout, expect_out)

                    r_anti = subprocess.run([str(anti_bin)], capture_output=True, text=True, timeout=30)
                    self.assertEqual(r_anti.returncode, 0, r_anti.stderr)
                    self.assertEqual(r_anti.stdout, expect_out)


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        SALUS = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"compiler binary not found: {sys.argv[1]}")
    unittest.main()
