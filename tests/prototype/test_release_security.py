#!/usr/bin/env python3
"""Tests for #40 (release hardening & trace removal), #41 (crash symbols), and #42 (release-only signing)."""

import json
import platform
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler" / "prototype" / "build" / "salus"
REL_SYMBOLS = ROOT / "tools" / "release_symbols.py"
REL_SIGN = ROOT / "tools" / "release_sign.py"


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

    # --- #41: Offline crash signature and release-symbols resolution ---

    def test_offline_release_symbols_resolve_and_reject_mismatched_build(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "demo.sal"
            rel_bin = Path(td) / "demo_release"
            sym_file = Path(td) / "release-symbols.json"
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
            panic_line = int(m_line.group(1))

            gen = subprocess.run(
                [sys.executable, "-IB", str(REL_SYMBOLS), "generate",
                 "--binary", str(rel_bin), "--source", str(src), "--output", str(sym_file)],
                capture_output=True, text=True,
            )
            self.assertEqual(gen.returncode, 0, gen.stderr)
            sym_raw = sym_file.read_text(encoding="utf-8")
            self.assertNotIn("SYNTHETIC_PHI", sym_raw)
            self.assertNotIn("JOHN_DOE", sym_raw)
            sym_data = json.loads(sym_raw)
            build_id = sym_data["build_id"]
            sig = f"SALUS-CRASH:{build_id}:S{panic_line:04d}"

            res = subprocess.run(
                [sys.executable, "-IB", str(REL_SYMBOLS), "resolve",
                 "--symbols", str(sym_file), "--signature", sig],
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            resolved = json.loads(res.stdout)
            self.assertEqual(resolved["file"], "demo.sal")
            self.assertEqual(resolved["line"], panic_line)
            self.assertEqual(resolved["function"], "compute")

            # Different build_id, unknown site, and invalid signature format must be rejected
            for bad_sig, expected_err in (
                (f"SALUS-CRASH:0000000000000000:S{panic_line:04d}", "build_id mismatch"),
                (f"SALUS-CRASH:{build_id}:S9999", "unknown"),
                ("NOT-A-VALID-CRASH-SIG", "invalid"),
            ):
                bad = subprocess.run(
                    [sys.executable, "-IB", str(REL_SYMBOLS), "resolve",
                     "--symbols", str(sym_file), "--signature", bad_sig],
                    capture_output=True, text=True,
                )
                self.assertEqual(bad.returncode, 1, f"{bad_sig}: {bad.stderr}")
                self.assertIn(expected_err, bad.stderr)

    # --- #42: Release-only signing and verification workflow ---

    def test_release_only_signing_and_tamper_blocking(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "demo.sal"
            rel_bin = Path(td) / "demo_release"
            priv = Path(td) / "test.key"
            pub = Path(td) / "test.pub"
            sig_file = Path(td) / "demo_release.sig.json"
            src.write_text(self.SAMPLE, encoding="utf-8")

            r_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                capture_output=True, text=True,
            )
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)

            # Generate ephemeral ECDSA P-256 test keypair
            kgen = subprocess.run(
                ["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(priv)],
                capture_output=True, text=True,
            )
            self.assertEqual(kgen.returncode, 0, kgen.stderr)
            pgen = subprocess.run(
                ["openssl", "ec", "-in", str(priv), "-pubout", "-out", str(pub)],
                capture_output=True, text=True,
            )
            self.assertEqual(pgen.returncode, 0, pgen.stderr)

            # Non-release profiles must be refused
            for bad_profile in ("debug", "demo"):
                refuse = subprocess.run(
                    [sys.executable, "-IB", str(REL_SIGN), "sign",
                     "--profile", bad_profile, "--artifact", str(rel_bin),
                     "--key", str(priv), "--output", str(sig_file)],
                    capture_output=True, text=True,
                )
                self.assertEqual(refuse.returncode, 2)
                self.assertIn("refusing to sign non-release profile", refuse.stderr)

            # Release profile signs and verifies cleanly
            sign = subprocess.run(
                [sys.executable, "-IB", str(REL_SIGN), "sign",
                 "--profile", "release", "--artifact", str(rel_bin),
                 "--key", str(priv), "--output", str(sig_file)],
                capture_output=True, text=True,
            )
            self.assertEqual(sign.returncode, 0, sign.stderr)

            verify_ok = subprocess.run(
                [sys.executable, "-IB", str(REL_SIGN), "verify",
                 "--artifact", str(rel_bin), "--signature", str(sig_file), "--pubkey", str(pub)],
                capture_output=True, text=True,
            )
            self.assertEqual(verify_ok.returncode, 0, verify_ok.stderr)

            # Tampering with 1 byte of the artifact must fail verification
            with rel_bin.open("ab") as f:
                f.write(b"\x00")
            verify_bad = subprocess.run(
                [sys.executable, "-IB", str(REL_SIGN), "verify",
                 "--artifact", str(rel_bin), "--signature", str(sig_file), "--pubkey", str(pub)],
                capture_output=True, text=True,
            )
            self.assertEqual(verify_bad.returncode, 1)
            self.assertIn("SHA-256 mismatch", verify_bad.stderr)

            # Renaming artifact must fail filename verification (PT-F02)
            rel_bin2 = Path(td) / "renamed_release"
            rel_bin2.write_bytes(rel_bin.read_bytes())
            verify_renamed = subprocess.run(
                [sys.executable, "-IB", str(REL_SIGN), "verify",
                 "--artifact", str(rel_bin2), "--signature", str(sig_file), "--pubkey", str(pub)],
                capture_output=True, text=True,
            )
            self.assertEqual(verify_renamed.returncode, 1)
            self.assertIn("filename mismatch", verify_renamed.stderr)

            # Sign with mismatched provenance must fail
            bad_prov = Path(td) / "bad.prov.json"
            bad_prov.write_text(json.dumps({
                "schema": "salus.provenance.v1",
                "profile": "release",
                "reproducible": False,
                "host_release_comparison": "mismatch",
                "binary_digest": "0" * 64,
            }), encoding="utf-8")
            refuse_prov = subprocess.run(
                [sys.executable, "-IB", str(REL_SIGN), "sign",
                 "--profile", "release", "--provenance", str(bad_prov),
                 "--artifact", str(rel_bin), "--key", str(priv), "--output", str(sig_file)],
                capture_output=True, text=True,
            )
            self.assertEqual(refuse_prov.returncode, 2)

    def test_release_strips_source_directory_paths_and_refuses_trace_flags(self):
        with tempfile.TemporaryDirectory() as td:
            sub = Path(td) / "secret_build_host_dir"
            sub.mkdir()
            src = sub / "demo.sal"
            rel_bin = Path(td) / "demo_rel"
            src.write_text(self.SAMPLE.replace("compute(21)", "compute(0)"), encoding="utf-8")

            for bad_flag in ("--trace-result", "--trace-tasks"):
                r_bad = subprocess.run(
                    [str(SALUS), "build", "--release", bad_flag, "-o", str(rel_bin), str(src)],
                    capture_output=True, text=True,
                )
                self.assertEqual(r_bad.returncode, 2, r_bad.stderr)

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


if __name__ == "__main__":
    unittest.main()
