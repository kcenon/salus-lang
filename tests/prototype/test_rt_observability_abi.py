#!/usr/bin/env python3
"""Unit R5 tests: separated tamper-evident audit channel, PHI-redacting operational log,
and metrics C ABI (salus_rt_audit_*, salus_rt_log_*, salus_rt_metric_*), plus guarded
kcenon::logger + kcenon::monitoring adapter syntax.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SHIM_C = ROOT / "stdlib/salus/observability_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_logger_monitoring_adapter.cpp"


def find_cc():
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


OBS_PROGRAM = """
module obs_test;
import salus.audit;
import salus.log as opslog;
import salus.env;

export fn main() -> i32 {
    if audit::backend_name() != "standalone-obs" { return 10; }
    let audit_path: str = env::arg(0);
    let log_path: str = env::arg(1);

    let ah: i32 = audit::open(audit_path);
    if ah < 1 { return 11; }

    // Channel separation (CL-10): opening operational log or duplicate audit handle on active audit path must fail closed (-3).
    if opslog::open(audit_path) != -3 { return 12; }
    if audit::open(audit_path) != -3 { return 36; }

    let lh: i32 = opslog::open(log_path);
    if lh < 1 { return 13; }

    if audit::append(ah, "gateway-svc", "FHIR_CREATE", "Patient/pat-01", 1000) != 0 { return 14; }
    if audit::append(ah, "gateway-svc", "DICOM_STORE", "SOP/1.2.3", 1005) != 0 { return 15; }
    if audit::close(ah) != 0 { return 16; }

    // H3 regression (#241): reopen existing audit log, append, and verify full chain across restart.
    let ah2: i32 = audit::open(audit_path);
    if ah2 < 1 { return 32; }
    if audit::append(ah2, "gateway-svc", "DICOM_QUERY", "SOP/1.2.4", 1010) != 0 { return 33; }
    if audit::close(ah2) != 0 { return 34; }

    if audit::verify_chain(audit_path) != 0 { return 17; }

    // Operational logs: clean message + JSON-injection attempt + 3 sensitive patterns must be safely handled.
    if opslog::write(lh, opslog::level_info(), "gateway", "accepted request id=req-1") != 0 { return 18; }
    if opslog::write(lh, opslog::level_info(), "gw\\"comp", "line1\\n\\"injected\\":true") != 0 { return 35; }
    if opslog::write(lh, opslog::level_warn(), "gateway", "PHI:HongGilDong") != 0 { return 19; }
    if opslog::write(lh, opslog::level_warn(), "gateway", "patient ssn=123-45-6789") != 0 { return 20; }
    if opslog::write(lh, opslog::level_error(), "auth", "header Bearer secret-jwt-xyz") != 0 { return 21; }

    if opslog::redaction_count(lh) != 3 { return 22; }
    if opslog::close(lh) != 0 { return 23; }

    // Metrics channel: counters and latency histograms.
    if opslog::counter_inc("mllp.ack.total", 1) != 0 { return 24; }
    if opslog::counter_inc("mllp.ack.total", 4) != 0 { return 25; }
    if opslog::counter_get("mllp.ack.total") != 5 { return 26; }

    if opslog::hist_observe_ms("mllp.ack.latency", 12) != 0 { return 27; }
    if opslog::hist_observe_ms("mllp.ack.latency", 47) != 0 { return 28; }
    if opslog::hist_observe_ms("mllp.ack.latency", 19) != 0 { return 29; }
    if opslog::hist_count("mllp.ack.latency") != 3 { return 30; }
    if opslog::hist_max_ms("mllp.ack.latency") != 47 { return 31; }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""

VERIFY_ONLY_PROGRAM = """
module audit_verify_only;
import salus.audit;
import salus.env;

export fn main() -> i32 {
    let audit_path: str = env::arg(0);
    let rc: i32 = audit::verify_chain(audit_path);
    if rc == -4 {
        io::println("SALUS_TEST_OK");
        return 0;
    }
    return 50;
}
"""


class TestRtObservabilityAbi(unittest.TestCase):
    def test_separated_channels_phi_redaction_and_tamper_detection(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "obs_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, f"obs shim compile failed:\n{comp.stderr}")

            obs_src = tmpdir / "obs.sal"
            obs_bin = tmpdir / "obs"
            ver_src = tmpdir / "verify.sal"
            ver_bin = tmpdir / "verify"
            obs_src.write_text(OBS_PROGRAM, encoding="utf-8")
            ver_src.write_text(VERIFY_ONLY_PROGRAM, encoding="utf-8")

            for src, out in ((obs_src, obs_bin), (ver_src, ver_bin)):
                build = subprocess.run(
                    [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(out), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            audit_file = tmpdir / "audit.log"
            log_file = tmpdir / "ops.jsonl"
            run = subprocess.run([str(obs_bin), str(audit_file), str(log_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"obs run failed rc={run.returncode}: {run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"obs assertions failed:\n{run.stdout}\n{run.stderr}")
            if os.name == "posix":
                self.assertEqual(audit_file.stat().st_mode & 0o777, 0o600, "audit log must be 0600")
                self.assertEqual(log_file.stat().st_mode & 0o777, 0o600, "operational log must be 0600")

            # Verify zero plaintext PHI/credentials and valid JSON per line in operational log file (CL-04 / Q4).
            import json as _json
            log_text = log_file.read_text(encoding="utf-8")
            parsed_lines = [_json.loads(line) for line in log_text.splitlines() if line.strip()]
            self.assertEqual(len(parsed_lines), 5)
            self.assertEqual(parsed_lines[1]["component"], 'gw"comp')
            self.assertIn('"injected":true', parsed_lines[1]["msg"])
            self.assertIn("accepted request id=req-1", log_text)
            self.assertNotIn("HongGilDong", log_text)
            self.assertNotIn("123-45-6789", log_text)
            self.assertNotIn("secret-jwt-xyz", log_text)
            self.assertEqual(log_text.count("[REDACTED]"), 3)

            # Tamper 1 byte in audit log and confirm verify_chain detects it (-4).
            audit_orig = audit_file.read_text(encoding="utf-8")
            self.assertTrue(audit_orig.startswith("#SALUS_AUDIT_V2\n"))
            # Confirm hash fields are 64-hex SHA-256 digests (not 16-hex FNV-1a).
            data_lines = [ln for ln in audit_orig.splitlines() if ln and not ln.startswith("#")]
            self.assertGreaterEqual(len(data_lines), 3)
            self.assertEqual(len(data_lines[0].split("|")[-1]), 64)

            tampered = audit_orig.replace("Patient/pat-01", "Patient/pat-99")
            audit_file.write_text(tampered, encoding="utf-8")
            ver = subprocess.run([str(ver_bin), str(audit_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(ver.returncode, 0, f"tamper detection failed rc={ver.returncode}: {ver.stderr}")
            self.assertIn("SALUS_TEST_OK", ver.stdout, f"tamper assertions failed:\n{ver.stdout}\n{ver.stderr}")

            # Blank-line injection must fail verify_chain (-4).
            blank_inj = audit_orig + "\n"
            audit_file.write_text(blank_inj, encoding="utf-8")
            ver_blank = subprocess.run([str(ver_bin), str(audit_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(ver_blank.returncode, 0, f"blank-line tamper check failed: {ver_blank.stderr}")
            audit_file.write_text(audit_orig, encoding="utf-8")

    def test_kcenon_logger_monitoring_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        res = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"logger/monitoring adapter syntax check failed:\n{res.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
