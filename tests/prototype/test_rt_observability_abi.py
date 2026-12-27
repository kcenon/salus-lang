#!/usr/bin/env python3
"""Unit R5 tests: separated tamper-evident audit channel, PHI-redacting operational log,
and metrics C ABI (salus_rt_audit_*, salus_rt_log_*, salus_rt_metric_*), plus guarded
kcenon::logger + kcenon::monitoring adapter syntax.
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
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
import salus.strings;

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
    // Audit channel must refuse raw PHI, credential tokens, SSN/RRN, and record delimiters (-1).
    if audit::append(ah, "gateway-svc", "PHI_TEST", "PHI:HongGilDong", 1006) != -1 { return 37; }
    if audit::append(ah, "gateway-svc", "PHI_TEST", "PatientName=Kim", 1006) != -1 { return 38; }
    if audit::append(ah, "gateway-svc", "PHI_TEST", "patient_name=Kim", 1006) != -1 { return 39; }
    if audit::append(ah, "gateway-svc", "PHI_TEST", "123-45-6789", 1006) != -1 { return 40; }
    if audit::append(ah, "gateway-svc", "PHI_TEST", "9001011234567", 1006) != -1 { return 41; }
    if audit::append(ah, "gateway-svc", "PHI_TEST", "Bearer secret-token", 1006) != -1 { return 42; }
    if audit::append(ah, "PHI:Actor", "READ", "Study/1", 1006) != -1 { return 43; }
    if audit::append(ah, "gateway-svc", "BAD\\nACT", "Study/1", 1006) != -1 { return 44; }
    if audit::append(ah, "gateway-svc", "BAD|ACT", "Study/1", 1006) != -1 { return 45; }
    if audit::append(ah, "gateway-svc", "BAD_RES", "Study\\r1", 1006) != -1 { return 46; }
    if audit::append(ah, "gateway-svc", "BAD_RES", "Study|1", 1006) != -1 { return 47; }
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


FOUR_RECORD_WRITER_PROGRAM = """
module audit_four_writer;
import salus.audit;
import salus.env;

export fn main() -> i32 {
    let audit_path: str = env::arg(0);
    let ah: i32 = audit::open(audit_path);
    if ah < 1 { return 11; }
    if audit::append(ah, "gw", "INGEST", "Study/1", 1000) != 0 { return 12; }
    if audit::append(ah, "gw", "LINK", "Study/2", 1001) != 0 { return 13; }
    if audit::append(ah, "gw", "STORE", "Study/3", 1002) != 0 { return 14; }
    if audit::append(ah, "gw", "REGISTER", "Study/4", 1003) != 0 { return 15; }
    if audit::close(ah) != 0 { return 16; }
    if audit::verify_chain(audit_path) != 0 { return 17; }
    io::println("FOUR_WRITTEN_OK");
    return 0;
}
"""

CHAIN_RC_PROGRAM = """
module audit_chain_rc;
import salus.audit;
import salus.env;

export fn main() -> i32 {
    let audit_path: str = env::arg(0);
    let rc: i32 = audit::verify_chain(audit_path);
    io::println(rc);
    return 0;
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
            audit_text = audit_file.read_text(encoding="utf-8")
            for forbidden_secret in ("HongGilDong", "PatientName", "123-45-6789", "9001011234567", "secret-token"):
                self.assertNotIn(forbidden_secret, audit_text)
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
            self.assertIn("[REDACTED_PHI]", log_text)
            self.assertIn("patient ssn=[REDACTED_SSN]", log_text)
            self.assertIn("header Bearer [REDACTED_TOKEN]", log_text)
            self.assertEqual(
                log_text.count("[REDACTED_PHI]")
                + log_text.count("[REDACTED_SSN]")
                + log_text.count("[REDACTED_TOKEN]"),
                3,
            )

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

    def test_audit_chain_deletion_reordering_and_checkpoint_truncation(self):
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

            writer_src = tmpdir / "writer4.sal"
            rc_src = tmpdir / "chain_rc.sal"
            writer_bin = tmpdir / "writer4"
            rc_bin = tmpdir / "chain_rc"
            writer_src.write_text(FOUR_RECORD_WRITER_PROGRAM, encoding="utf-8")
            rc_src.write_text(CHAIN_RC_PROGRAM, encoding="utf-8")
            for src, out in ((writer_src, writer_bin), (rc_src, rc_bin)):
                build = subprocess.run(
                    [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(out), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            audit_file = tmpdir / "audit4.log"
            wr = subprocess.run([str(writer_bin), str(audit_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(wr.returncode, 0, wr.stderr)
            self.assertIn("FOUR_WRITTEN_OK", wr.stdout)

            raw_lines = audit_file.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(raw_lines), 5)
            hdr, recs = raw_lines[0], raw_lines[1:]

            def run_verify(lines):
                audit_file.write_text("\n".join(lines) + "\n", encoding="utf-8")
                res = subprocess.run([str(rc_bin), str(audit_file)], capture_output=True, text=True, timeout=15)
                self.assertEqual(res.returncode, 0, res.stderr)
                return int(res.stdout.strip())

            # Baseline full 4-record chain is valid (0).
            self.assertEqual(run_verify([hdr, *recs]), 0)

            # 1. Mid-chain deletion (drop record 2) -> -4 (SALUS_OBS_ERR_TAMPERED).
            self.assertEqual(run_verify([hdr, recs[0], recs[2], recs[3]]), -4)

            # 2. Record reordering (swap records 2 and 3) -> -4.
            self.assertEqual(run_verify([hdr, recs[0], recs[2], recs[1], recs[3]]), -4)

            # External checkpoint anchored at seq=3: (seq=3, head_hash=recs[2].split("|")[-1]).
            checkpoint_seq = int(recs[2].split("|")[0])
            checkpoint_hash = recs[2].split("|")[-1]
            self.assertEqual(checkpoint_seq, 3)
            self.assertEqual(len(checkpoint_hash), 64)

            def verify_with_checkpoint(lines):
                rc = run_verify(lines)
                if rc != 0:
                    return False, "CHAIN_TAMPERED"
                data = [ln for ln in lines if ln and not ln.startswith("#")]
                if not data:
                    return False, "MISSING_CHECKPOINT"
                last_seq = int(data[-1].split("|")[0])
                # Retained prefix must contain checkpoint_seq with matching hash.
                seq_map = {int(ln.split("|")[0]): ln.split("|")[-1] for ln in data}
                if checkpoint_seq not in seq_map or seq_map[checkpoint_seq] != checkpoint_hash:
                    return False, f"CHECKPOINT_TAIL_TRUNCATED (last_seq={last_seq})"
                return True, f"OK (last_seq={last_seq})"

            # 3. Tail truncation before external checkpoint (drop recs 3 & 4): hash chain alone
            # returns 0 on the retained prefix, while external checkpoint detects truncation.
            ok_pre, msg_pre = verify_with_checkpoint([hdr, recs[0], recs[1]])
            self.assertFalse(ok_pre, msg_pre)
            self.assertIn("CHECKPOINT_TAIL_TRUNCATED", msg_pre)

            # 4. Scope boundary reproduction (CL-54): truncation strictly after the external
            # checkpoint (dropping recs[3] after seq=3) cannot be detected by seq=3 checkpoint.
            ok_post, msg_post = verify_with_checkpoint([hdr, recs[0], recs[1], recs[2]])
            self.assertTrue(ok_post, msg_post)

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

    def test_signed_audit_checkpoints_and_collision_tamper_detection(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        prog = """
module audit_cp_test;
import salus.audit;
import salus.log as opslog;
import salus.crypto;
import salus.env;

export fn main() -> i32 {
    let mode: str = env::arg(0);
    let audit_path: str = env::arg(1);
    let cp_path: str = env::arg(2);
    let log_path: str = env::arg(3);
    let key_hex: str = env::arg(4);

    if mode == "setup" {
        let ah: i32 = audit::open(audit_path);
        if ah < 1 { return 10; }
        let lh: i32 = opslog::open(log_path);
        if lh < 1 { return 11; }
        if audit::append(ah, "gw", "INGEST", "Study/1", 1000) != 0 { return 12; }
        if audit::append(ah, "gw", "LINK", "Study/2", 1001) != 0 { return 13; }
        if audit::append(ah, "gw", "STORE", "Study/3", 1002) != 0 { return 14; }
        if audit::close(ah) != 0 { return 15; }

        if audit::write_checkpoint(audit_path, audit_path, key_hex) != -3 { return 16; }
        if audit::write_checkpoint(audit_path, log_path, key_hex) != -3 { return 17; }
        if audit::write_checkpoint(audit_path, cp_path, "short") != -1 { return 18; }
        if audit::write_checkpoint(audit_path, cp_path, key_hex) != 0 { return 19; }
        if opslog::close(lh) != 0 { return 20; }
        if audit::verify_with_checkpoint(audit_path, cp_path, key_hex) != 0 { return 21; }

        let ah2: i32 = audit::open(audit_path);
        if ah2 < 1 { return 22; }
        if audit::append(ah2, "gw", "REGISTER", "Study/4", 1003) != 0 { return 23; }
        if audit::close(ah2) != 0 { return 24; }
        if audit::verify_with_checkpoint(audit_path, cp_path, key_hex) != 0 { return 25; }

        let bad_key: str = crypto::random_bytes_hex(32);
        if audit::verify_with_checkpoint(audit_path, cp_path, bad_key) != -4 { return 26; }
        io::println("CHECKPOINT_SETUP_OK");
        return 0;
    }

    if mode == "verify" {
        let rc: i32 = audit::verify_with_checkpoint(audit_path, cp_path, key_hex);
        io::println(rc);
        return 0;
    }
    return 99;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "obs_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, f"obs shim compile failed:\n{comp.stderr}")

            src = tmpdir / "cp_test.sal"
            exe = tmpdir / "cp_test"
            src.write_text(prog, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(exe), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            audit_file = tmpdir / "audit.log"
            cp_file = tmpdir / "audit.cp"
            log_file = tmpdir / "ops.log"
            key_hex = "0123456789abcdef" * 4

            res = subprocess.run(
                [str(exe), "setup", str(audit_file), str(cp_file), str(log_file), key_hex],
                capture_output=True, text=True, timeout=15,
            )
            self.assertEqual(res.returncode, 0, f"setup failed rc={res.returncode}: {res.stderr}")
            self.assertIn("CHECKPOINT_SETUP_OK", res.stdout)
            if os.name == "posix":
                self.assertEqual(cp_file.stat().st_mode & 0o777, 0o600, "checkpoint must be 0600")

            cp_orig = cp_file.read_text(encoding="utf-8")
            self.assertTrue(cp_orig.startswith("#SALUS_AUDIT_CHECKPOINT_V1\n"))
            audit_orig = audit_file.read_text(encoding="utf-8")
            audit_lines = audit_orig.splitlines()
            self.assertEqual(len(audit_lines), 5)

            def verify_rc():
                r = subprocess.run(
                    [str(exe), "verify", str(audit_file), str(cp_file), str(log_file), key_hex],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(r.returncode, 0, r.stderr)
                return int(r.stdout.strip())

            # Tail truncation prior to checkpoint seq=3 -> -4.
            audit_file.write_text("\n".join(audit_lines[:3]) + "\n", encoding="utf-8")
            self.assertEqual(verify_rc(), -4)

            # History rewrite prior to checkpoint -> -4.
            rewritten = "\n".join(audit_lines[:3] + [audit_lines[3].replace("Study/3", "Study/X")]) + "\n"
            audit_file.write_text(rewritten, encoding="utf-8")
            self.assertEqual(verify_rc(), -4)

            # Restore valid audit log and verify checkpoint tampering (MAC/seq/extra-line) -> -4.
            audit_file.write_text(audit_orig, encoding="utf-8")
            self.assertEqual(verify_rc(), 0)
            cp_lines = cp_orig.splitlines()
            bad_mac_char = "0" if not cp_lines[1].endswith("0") else "1"
            cp_file.write_text(cp_lines[0] + "\n" + cp_lines[1][:-1] + bad_mac_char + "\n", encoding="utf-8")
            self.assertEqual(verify_rc(), -4)
            cp_file.write_text(cp_orig + "extra\n", encoding="utf-8")
            self.assertEqual(verify_rc(), -4)

    def test_multiword_phi_redaction_and_atomic_checkpoint_cleanup(self):
        cc = find_cc()
        if not cc or not BINARY.is_file():
            self.skipTest("no C compiler or prototype binary found")
        prog = r"""
module obs_multiword_ckpt;
import salus.audit;
import salus.log as opslog;
import salus.env;
import salus.strings;

export fn main() -> i32 {
    let audit_path: str = env::arg(0);
    let cp_path: str = env::arg(1);
    let log_path: str = env::arg(2);
    let sym_cp_path: str = env::arg(3);
    let key_hex: str = env::arg(4);

    let lh: i32 = opslog::open(log_path);
    if lh < 1 { return 11; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=Kim Min Su, mrn=42") != 0 { return 12; }
    if opslog::write(lh, opslog::level_info(), "gw", "PatientName=John Doe id=7") != 0 { return 13; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Alice Mary Doe; ok") != 0 { return 14; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI: 900101-1234567 Hong Gildong") != 0 { return 25; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=Kim 123-45-6789 Min Su, mrn=42") != 0 { return 26; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jane 123-45-6789Smith;") != 0 { return 27; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jane 123-45-6789 PID|1||TEST-ID||Example^Person") != 0 { return 28; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Sean O'Brien, id=9") != 0 { return 29; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\"Jane Smith\", mrn=43") != 0 { return 30; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Alicia Keys', id=10") != 0 { return 31; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jean D'Éon, id=11") != 0 { return 32; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:D'Ángelo, id=12") != 0 { return 33; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name= \" Jane Smith\", mrn=44") != 0 { return 34; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Jean D\\'Arc', id=13") != 0 { return 35; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'D''Arc', id=14") != 0 { return 36; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John \"Jack\" Doe, id=15") != 0 { return 37; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John 'Jack' Doe, id=16") != 0 { return 38; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'''Jane Smith''', id=17") != 0 { return 39; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:James' Smith, id=18") != 0 { return 40; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\\"Jane Smith\\\", mrn=45") != 0 { return 41; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\"note\":\"PHI:John \\\"Jack\\\" Doe\"}") != 0 { return 42; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:\"\"Jane Smith\"\", id=1") != 0 { return 43; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:''Jane Smith'', id=2") != 0 { return 44; }
    if opslog::write(lh, opslog::level_info(), "gw", "\"PHI:\"\"Jane Smith\"\", id=1\"") != 0 { return 45; }
    if opslog::write(lh, opslog::level_info(), "gw", "'PHI:Sean O'Brien', id=9") != 0 { return 46; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI: \"Jane Smith") != 0 { return 47; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John \"Jack Doe") != 0 { return 48; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:\"Jane\" Smith, id=1") != 0 { return 49; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\\"Smith, Jane\\\", mrn=45") != 0 { return 50; }
    if opslog::write(lh, opslog::level_info(), "gw", "\"PHI:John \"\"Jack\"\" Doe\"") != 0 { return 51; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:O'Brien, id=1, note='x'") != 0 { return 52; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\"Smith \"\"Jack\"\", Jane\", mrn=45") != 0 { return 53; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Smith ''Jack'', Jane', id=3") != 0 { return 54; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PHI:\"Smith, Jane\", id=1\"") != 0 { return 55; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45") != 0 { return 56; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PHI:\"Smith \"\"Jack\"\", Jane\", id=1\"") != 0 { return 57; }
    if opslog::write(lh, opslog::level_info(), "gw", "\"PHI:\"\"\"\"\"\"Jack\"\"\"\" Smith, Jane\"\", id=1\"") != 0 { return 58; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Loaded PHI:Smith\" patient_name=\"Doe, Jane\"") != 0 { return 59; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Loaded PHI:Smith\" level=\"info\" patient_name=\"Doe, Jane\"") != 0 { return 60; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg='Loaded PHI:Smith 3' patient_name='Doe, Jane'") != 0 { return 61; }
    if opslog::write(lh, opslog::level_info(), "gw", "path=\"C:\\patient_name=Alice\"") != 0 { return 62; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PHI:\"\"\"Jack\"\" Smith, Jane\", id=1\"") != 0 { return 63; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Bearer tok\" patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45") != 0 { return 64; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PHI:\"Smith (\"\"Jack\"\"), Jane\", id=1\"") != 0 { return 65; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Bearer tok\" patient_name=\"Smith (\"\"Jack\"\"), Jane\", mrn=45") != 0 { return 66; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Basic dXNlcjpwYXNz\" id=\"ssn=123-45-6789\" k=\"rrn=900101-1234567\" patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45") != 0 { return 67; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Bearer \"abc123\"\"") != 0 { return 69; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\"123456789\"") != 0 { return 70; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Bearer abc\"def\"") != 0 { return 71; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Bearer \"abc123\"\" patient_name=\"Doe, Jane\"") != 0 { return 72; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\"123456789\" patient_name=\"Doe, Jane\"") != 0 { return 73; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"Bearer abc\"def\" patient_name=\"Doe, Jane\"") != 0 { return 74; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Bearer tok\" ok patient_name=\"\"\"Jack\"\" Smith, Jane\", mrn=45") != 0 { return 75; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Bearer  abc123\"") != 0 { return 76; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Basic  dXNlcjpwYXNz\"") != 0 { return 77; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\"Basic  YWRtaW46cGFzcw==\"") != 0 { return 78; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn= \"123456789\"") != 0 { return 79; }
    if opslog::write(lh, opslog::level_info(), "gw", "rrn= \"900101-1234567\"") != 0 { return 80; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok,patient_name=\"Jane Smith\"") != 0 { return 81; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok,patient_name=Kim Min Su") != 0 { return 82; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=123456789|patient_name=Kim Min Su") != 0 { return 83; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||TEST-ID||Example^Person\"") != 0 { return 84; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg='NK1|1|Smith^Jane|SPO' patient_name='Doe, John'") != 0 { return 85; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\"hl7\":\"PID|1||TEST-ID||Example^Person\",\"ok\":true}") != 0 { return 86; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||\"TEST-ID\"||Example^Person\" ok=1") != 0 { return 87; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer Basic YWRtaW46cGFzcw==") != 0 { return 88; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer\tBasic\tYWRtaW46cGFzcw==") != 0 { return 89; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer patient_name=Kim Min Su") != 0 { return 90; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer\tpatient_name=Kim Min Su") != 0 { return 91; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer PID|1||TEST-ID||Example^Person") != 0 { return 92; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok|PID|1||TEST-ID||Example^Person") != 0 { return 93; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||\"TEST-ID\" ||Example^Person\" ok=1") != 0 { return 94; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||MRN1||DOE^JOHN \"\"JACK\"\" SMITH||19700101|M\" ok=1") != 0 { return 95; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||MRN1||SMITH \"\"JACK\"\", JANE||19700101|M\" ok=1") != 0 { return 96; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||MRN1||SMITH \"JACK\", JANE||19700101|M\" ok=1") != 0 { return 97; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\"hl7\":\"MSH|1\\rPID|1||TEST-ID||Example^Person\",\"ok\":true}") != 0 { return 98; }
    if (opslog::write(lh, opslog::level_info(), "gw", "msg=\"ssn='123 45 6789'\"") != 0) { return 99; }
    if (opslog::write(lh, opslog::level_info(), "gw", "msg=\"Bearer 'Basic YWRtaW46cGFzcw=='\"") != 0) { return 100; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"ssn=\\\"123 45 6789\\\"\"}") != 0) { return 101; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"ssn=\"\"123 45 6789\"\"\"") != 0) { return 102; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\"123 45 6789\"") != 0) { return 103; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\rPID|1||TEST-ID||Example^Person\",\"ok\":true}") != 0) { return 104; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"patient_name=Kim\\nNK1|1|Smith^Jane|SPO\"}") != 0) { return 105; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\npatient_name=Kim Min Su\"}") != 0) { return 106; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"PHI:John\\nPID|1||MRN1||DOE^JOHN\"}") != 0) { return 107; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"hl7\":\"PID|1||TEST-ID||Example^Person\" , \"ok\":true}") != 0) { return 108; }
    if (opslog::write(lh, opslog::level_info(), "gw", "msg=\"PID|1||MRN1||SMITH \"JACK\" , JANE||19700101|M\" ok=1") != 0) { return 109; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"{\\\"auth\\\":\\\"Bearer tok\\\\rPID|1||TEST-ID||Example^Person\\\"}\"}") != 0) { return 110; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\tPID|1||TEST-ID||Example^Person\"}") != 0) { return 111; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\r\\n\\tPID|1||TEST-ID||Example^Person\"}") != 0) { return 112; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"patient_name=Kim\\n\\tNK1|1|Smith^Jane|SPO\"}") != 0) { return 113; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\n\\tpatient_name=Kim Min Su\"}") != 0) { return 114; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"PHI:John\\\\nPID|1||MRN1||DOE^JOHN\"}") != 0) { return 115; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"ssn=\"\" 123 45 6789\"\"\"") != 0) { return 116; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"ssn=\"\" 123456789\"\"\"") != 0) { return 117; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"ssn=\"\"\t123 45 6789\"\"\"") != 0) { return 118; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"{\\\"id\\\":\\\"ssn=\\\\\\\"123 45 6789\\\\\\\"\\\"}\"}") != 0) { return 119; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Bearer Rapid|ok") != 0) { return 120; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok(PID|1||TEST-ID||Example^Person)\"}") != 0) { return 121; }
    let esc_pad: str = strings::repeat("\\r\\n", 2000);
    if (opslog::write(lh, opslog::level_info(), "gw", f"Bearer {esc_pad}esc_tail_secret") != 0) { return 122; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"ssn=\\\"\\\"123456789\\\"\\\"\\\"\"}") != 0) { return 123; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"Bearer \\\"\\\"abc123\\\"\\\"\\\"\"}") != 0) { return 124; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"note\nssn=\"\"123456789\"\" ok\"") != 0) { return 125; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\"123456789\"\", id=1") != 0) { return 126; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\"123456789\"\"") != 0) { return 127; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\" 123 45 6789\"\"") != 0) { return 128; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\"\t123 45 6789\"\"") != 0) { return 129; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=''123456789''") != 0) { return 130; }
    if (opslog::write(lh, opslog::level_info(), "gw", "rrn=''900101-1234567''") != 0) { return 131; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Bearer ''abc123''") != 0) { return 132; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Basic '' YWRtaW46cGFzcw==''") != 0) { return 133; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"Basic \"\" YWRtaW46cGFzcw==\"\"\"") != 0) { return 134; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"Basic \"\"\tYWRtaW46cGFzcw==\"\"\"") != 0) { return 135; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"Basic \"\" dXNlcjpwYXNz=\"\"\"") != 0) { return 136; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"Bearer \"\" YWRtaW46cGFzcw==\"\"\"") != 0) { return 137; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\" 123 45 6789\"") != 0) { return 138; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\" 123456789\"") != 0) { return 139; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\"\t123 45 6789\"") != 0) { return 140; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"{\"\"m\"\":\"\"ssn=\\\"\" 123 45 6789\\\"\"\"\"}\"") != 0) { return 141; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\u000dPID|1||TEST-ID||Example^Person\"}") != 0) { return 142; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\u000aPID|1||TEST-ID||Example^Person\"}") != 0) { return 143; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"msg\":\"Bearer tok\\u0009PID|1||TEST-ID||Example^Person\"}") != 0) { return 144; }
    let qpad: str = strings::repeat("\"", 4000);
    if (opslog::write(lh, opslog::level_info(), "gw", f"msg=\"ssn=\\\"{qpad}qrun_secret\\\"\"") != 0) { return 145; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"PHI:\\\"\\\"Doe, Alice\\\"\\\"\\\"\"}") != 0) { return 146; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"patient_name=\\\"\\\"Doe, Alice\\\"\\\"\\\"\"}") != 0) { return 147; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"7,\\\"patientname=\\\"\\\"Doe; Alice\\\"\\\"\\\",ok\"}") != 0) { return 148; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"PHI:\\\"\\\"Alice Mary Doe\\\"\\\"\\\"\"}") != 0) { return 149; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYXNz=''.") != 0) { return 150; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" Basic \" dXNlcjpwYXNz=\".") != 0) { return 151; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Basic \\\" dXNlcjpwYXNz=\\\".\"}") != 0) { return 152; }
    if (opslog::write(lh, opslog::level_info(), "gw", "msg=\"Basic \\\" dXNlcjpwYXNz=\\\"?\"") != 0) { return 153; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\t 123456789\"}") != 0) { return 154; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\u0009 123456789\"}") != 0) { return 155; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Basic \\t YWRtaW46cGFzcw==\"}") != 0) { return 156; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer\\tTOKSECRET99\"}") != 0) { return 157; }
    if (opslog::write(lh, opslog::level_info(), "gw", "tube 5\" ssn=\" 123456789") != 0) { return 158; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\" 123 45 6789") != 0) { return 159; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Basic '' YWRtaW46cGFzcw==") != 0) { return 160; }
    if (opslog::write(lh, opslog::level_info(), "gw", "msg=\"ssn=\" ok=1 level=\"info\"") != 0) { return 161; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=123 45 6789, id=1") != 0) { return 162; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"PHI:\\t'Doe, Alice'\"}") != 0) { return 163; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patientname=\\t'Doe; Alice' ok\"}") != 0) { return 164; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\t' Doe | Alice'\"}") != 0) { return 165; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"PHI:\\t'Doe, Alice', id=1\"}") != 0) { return 166; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"PHI:\\n'Doe, Alice'\"}") != 0) { return 167; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"PHI:\\n ok=1\"}") != 0) { return 168; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"Doe \\\"\\\"Alice\\\"\\\" Smith\\\"\"}") != 0) { return 169; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"Doe \\\"\\\"Alice\\\"\\\" Smith\\\" ok=1\"}") != 0) { return 170; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"PHI:\\\"\\\"Doe \\\"\\\"\\\"\\\"Alice\\\"\\\"\\\"\\\" Smith\\\"\\\"\\\"\"}") != 0) { return 171; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer \\\"tok\\\"\\\"midsec\\\"\\\"end\\\"\"}") != 0) { return 172; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer 'tok''midsec''end'\"}") != 0) { return 173; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"{'m': 'ssn=\\\\' 123456789\\\\''}\"}") != 0) { return 174; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"{'m': 'Basic \\\\' dXNlcjpwYXNz=\\\\''}\"}") != 0) { return 175; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"{'m': 'PHI:\\\\'Doe, Alice\\\\''}\"}") != 0) { return 176; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYWE=.") != 0) { return 177; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Basic '' dXNlcjpwYWE=.\"}") != 0) { return 178; }
    if (opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYWE=., id=1") != 0) { return 179; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\" ratio=.5") != 0) { return 180; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\n 123456789\"}") != 0) { return 181; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\u000c 123456789\"}") != 0) { return 182; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer \\r TOKSECRET99\"}") != 0) { return 183; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\n ok=1\"}") != 0) { return 184; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer \\\"tok\\\\\\\"midsec\\\\\\\"end\\\"\"}") != 0) { return 185; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=\\\"123\\\\\\\"456789\\\"\"}") != 0) { return 186; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"rrn=\\\"900101\\\\\\\"1234567\\\"\"}") != 0) { return 187; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Basic \\\"dXNl\\\\\\\"cjpwYXNz\\\"\"}") != 0) { return 188; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"Doe \\\\\\\"Al\\\\\\\", Smith\\\"\"}") != 0) { return 189; }
    if (opslog::write(lh, opslog::level_info(), "gw", "1,\"PHI:\"\"Doe \"\"\"\"Al\"\"\"\", Smith\"\"\",7") != 0) { return 190; }
    if (opslog::write(lh, opslog::level_info(), "gw", "1,\"patient_name=\"\"Doe \"\"\"\"Al\"\"\"\", Smith\"\"\",7") != 0) { return 191; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"Doe \\\"\\\"Al\\\"\\\", Smith\\\"\"}") != 0) { return 192; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"Doe \\\"\\\"Al\\\"\\\". Jr\\\"\"}") != 0) { return 193; }
    if (opslog::write(lh, opslog::level_info(), "gw", "1,\"patient_name=\"\"Doe \\\"\"Al\\\"\", Smith\"\"\",7") != 0) { return 194; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"{\"\"m\"\":\"\"patient_name=\\\"\"Doe \\\\\\\"\"Al\\\\\\\"\", Smith\\\"\"\"\"}\"") != 0) { return 195; }
    if (opslog::write(lh, opslog::level_info(), "gw", "1,\"Bearer \"\"tok\\\"\" end\"\"\",7") != 0) { return 196; }
    if (opslog::write(lh, opslog::level_info(), "gw", "1,\"Bearer \"\"tok\"\"\"\"mid\"\"\"\" end\"\"\",7") != 0) { return 197; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer \\\"tok\\\"\\\"mid\\\"\\\". end\\\"\"}") != 0) { return 198; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"7,\\\"patientname=\\\"\\\"Doe \\\"\\\"\\\"\\\"Al\\\"\\\"\\\"\\\", Smith\\\"\\\"\\\",ok\"}") != 0) { return 199; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"PHI:\"\"\"\"Doe \"\"\"\"\"\"\"\"Al\"\"\"\"\"\"\"\", Smith\"\"\"\", id=1\"") != 0) { return 200; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"ssn='123\"\"456789' ok=1\"") != 0) { return 201; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"rrn='900101\"\"1234567' ok=1\"") != 0) { return 202; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"Bearer 'tok\"\"mid\"\"end' ok=1\"") != 0) { return 203; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"patient_name='Doe \"\"Al\"\", Smith' ok=1\"") != 0) { return 204; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn='123\\\\'456789' ok=1\"}") != 0) { return 205; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"Bearer 'tok\\\\'midsec\\\\'end', id=1\"}") != 0) { return 206; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name='O\\\\'Brien, Alice', id=1\"}") != 0) { return 207; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{'m': 'ssn=\"123\\\\\"456789\" ok=1'}") != 0) { return 208; }
    if (opslog::write(lh, opslog::level_info(), "gw", "patient_name='Kim\\\\', id=1") != 0) { return 209; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=\"\"\"BBBB\"\"DDDD\" ok=1") != 0) { return 210; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"PHI:\\\"Jane\\\" Smith, id=1\"}") != 0) { return 211; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\", Alice\\\"\"}") != 0) { return 212; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"row\":\"\\\"PHI:\\\"\\\", Alice\\\"\\\"\\\"\"}") != 0) { return 213; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"patient_name=\"\", Alice\"\"\"") != 0) { return 214; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"patient_name=\\\"\\\", id=1\"}") != 0) { return 215; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=123  45 6789, id=1") != 0) { return 216; }
    if (opslog::write(lh, opslog::level_info(), "gw", "ssn=123\t45\t6789, id=1") != 0) { return 217; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"ssn=123\\t45\\t6789\"}") != 0) { return 218; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"patient_name\":\"Jane Smith\",\"ssn\":\"123456789\"}") != 0) { return 219; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"patient_name\":\"Jane \\\"Jack\\\" Doe\",\"rrn\":\"9001011234567\",\"ok\":1}") != 0) { return 220; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{'patient_name': \"O'Brien, Alice\", 'ssn': '123456789'}") != 0) { return 221; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"m\":\"{\\\"patient_name\\\":\\\"Jane Smith\\\",\\\"ssn\\\":\\\"123456789\\\"}\"}") != 0) { return 222; }
    if (opslog::write(lh, opslog::level_info(), "gw", "\"{\"\"patient_name\"\":\"\"Jane Smith\"\",\"\"ssn\"\":\"\"123456789\"\"}\"") != 0) { return 223; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"patient_name\":{\"first\":\"Jane\",\"last\":\"Smith\"},\"ok\":1}") != 0) { return 224; }
    if (opslog::write(lh, opslog::level_info(), "gw", "{\"ssn\":123456789,\"ok\":1}") != 0) { return 225; }
    if (opslog::redaction_count(lh) != 249) { return 15; }

    let ah: i32 = audit::open(audit_path);
    if ah < 1 { return 17; }
    if audit::append(ah, "gw", "READ", "Study/1", 1000) != 0 { return 18; }
    if audit::append(ah, "gw", "READ", "path=\"C:\\patient_name=Alice\"", 1001) != -1 { return 68; }
    if audit::append(ah, "gw", "READ", "{\"patient_name\":\"Jane Smith\",\"ssn\":\"123456789\"}", 1002) != -1 { return 226; }
    if audit::append(ah, "gw", "READ", "{\"ssn\":123456789}", 1003) != -1 { return 227; }
    if audit::append(ah, "gw", "READ", "{\"m\":\"{\\\"patient_name\\\":\\\"Jane Smith\\\"}\"}", 1004) != -1 { return 228; }
    if audit::append(ah, "gw", "READ", "{\"patient_name\"                                 :\"Jane\"}", 1004) != -1 { return 230; }
    if audit::append(ah, "gw", "READ", "{\"patient\\u005fname\":\"Jane\"}", 1004) != -1 { return 231; }
    if audit::append(ah, "gw", "READ", "{\"ok\":true,\"status\":200}", 1005) != 0 { return 229; }
    if audit::close(ah) != 0 { return 19; }

    if audit::write_checkpoint(audit_path, cp_path, key_hex) != 0 { return 20; }
    if audit::write_checkpoint(audit_path, cp_path, key_hex) != 0 { return 21; }
    if audit::verify_with_checkpoint(audit_path, cp_path, key_hex) != 0 { return 22; }
    if audit::write_checkpoint(audit_path, sym_cp_path, key_hex) >= 0 { return 23; }
    // Colliding against an active operational log sink must return SALUS_OBS_ERR_CHANNEL_COLLISION (-3).
    if audit::write_checkpoint(audit_path, log_path, key_hex) != -3 { return 24; }
    if opslog::close(lh) != 0 { return 16; }
    io::println("MULTIWORD_CKPT_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "obs_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            src = tmpdir / "mw.sal"
            exe = tmpdir / "mw"
            src.write_text(prog, encoding="utf-8")
            bld = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(exe), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld.returncode, 0, bld.stderr)
            audit_file = tmpdir / "audit.log"
            cp_file = tmpdir / "audit.cp"
            log_file = tmpdir / "ops.jsonl"
            sym_target = tmpdir / "sym_target.txt"
            sym_target.write_text("KEEP", encoding="utf-8")
            sym_cp = tmpdir / "sym.cp"
            os.symlink(sym_target, sym_cp)
            key_hex = "0123456789abcdef" * 4
            res = subprocess.run(
                [str(exe), str(audit_file), str(cp_file), str(log_file), str(sym_cp), key_hex],
                capture_output=True, text=True, timeout=15,
            )
            self.assertEqual(res.returncode, 0, f"rc={res.returncode} err={res.stderr}")
            self.assertIn("MULTIWORD_CKPT_OK", res.stdout)
            log_text = log_file.read_text(encoding="utf-8")
            for leaked in ("Kim", "Min", "Su", "John", "Doe", "Alice", "Mary",
                           "Hong", "Gildong", "900101-1234567", "123-45-6789", "Jane", "Smith",
                           "TEST-ID", "Example", "Person", "Sean", "Brien",
                           "Alicia", "Keys", "Jean", "Éon", "Ángelo", "Arc", "Jack", "James",
                           "MRN1", "DOE", "JOHN", "JACK", "SMITH", "JANE", "19700101", "45 6789",
                           "tok", "dXNlcjpwYXNz", "YWRtaW46cGFzcw", "abc123", "123456789", "def",
                           "Rapid", "esc_tail_secret", "qrun_secret", "TOKSECRET99",
                           "dXNlcjpwYWE", "midsec", "900101", "dXNl", "cjpwYXNz", ", Smith", "Jr",
                           "BBBB", "DDDD", "45\t6789", "last"):
                self.assertNotIn(leaked, log_text)
            self.assertNotIn('Al\\"', log_text)
            self.assertNotIn('Al""', log_text)
            self.assertIn("[REDACTED_PHI], mrn=42", log_text)
            self.assertIn("[REDACTED_PHI] id=7", log_text)
            self.assertIn("[REDACTED_PHI]; ok", log_text)
            self.assertIn("[REDACTED_PHI] [REDACTED_RRN]", log_text)
            self.assertIn("[REDACTED_PHI] [REDACTED_SSN], mrn=42", log_text)
            self.assertIn("[REDACTED_PHI];", log_text)
            self.assertIn("[REDACTED_PHI] [REDACTED_SSN] [REDACTED_PHI]", log_text)
            self.assertIn("[REDACTED_PHI], id=9", log_text)
            self.assertIn("[REDACTED_PHI], id=10", log_text)
            self.assertIn("[REDACTED_PHI], id=11", log_text)
            self.assertIn("[REDACTED_PHI], id=12", log_text)
            self.assertIn("[REDACTED_PHI], mrn=43", log_text)
            self.assertIn("[REDACTED_PHI], mrn=44", log_text)
            self.assertIn("[REDACTED_PHI], id=13", log_text)
            self.assertIn("[REDACTED_PHI], id=14", log_text)
            self.assertIn("[REDACTED_PHI], id=15", log_text)
            self.assertIn("[REDACTED_PHI], id=16", log_text)
            self.assertIn("[REDACTED_PHI], id=17", log_text)
            self.assertIn("[REDACTED_PHI], id=18", log_text)
            self.assertIn("[REDACTED_PHI], mrn=45", log_text)
            self.assertIn(r'{\"note\":\"[REDACTED_PHI]\"}', log_text)
            self.assertIn('"[REDACTED_PHI], id=1"', log_text)
            self.assertIn('"[REDACTED_PHI], id=2"', log_text)
            self.assertIn(r'\"[REDACTED_PHI], id=1\"', log_text)
            self.assertIn("'[REDACTED_PHI]', id=9", log_text)
            self.assertIn('"msg":"[REDACTED_PHI]"', log_text)
            self.assertIn(r'\"[REDACTED_PHI]\"', log_text)
            self.assertIn("[REDACTED_PHI], id=1, note='x'", log_text)
            self.assertIn('"[REDACTED_PHI], id=3"', log_text)
            self.assertIn(r'msg=\"[REDACTED_PHI], id=1\"', log_text)
            self.assertEqual(log_text.count(r'msg=\"[REDACTED_PHI], id=1\"'), 4)
            self.assertIn(r'path=\"C:\\[REDACTED_PHI]\"', log_text)
            self.assertIn(r'auth=\"Bearer [REDACTED_TOKEN]\" [REDACTED_PHI], mrn=45', log_text)
            self.assertEqual(log_text.count(r'auth=\"Bearer [REDACTED_TOKEN]\" [REDACTED_PHI], mrn=45'), 2)
            self.assertIn(r'auth=\"Basic [REDACTED_TOKEN]\" id=\"ssn=[REDACTED_SSN]\" k=\"[REDACTED_RRN]\" [REDACTED_PHI], mrn=45', log_text)
            self.assertEqual(log_text.count(r'msg=\"Bearer [REDACTED_TOKEN]\""'), 2)
            self.assertEqual(log_text.count(r'"msg":"tube 5\" ssn=[REDACTED_SSN]\""'), 5)
            self.assertEqual(log_text.count(r'msg=\"Bearer [REDACTED_TOKEN]\" [REDACTED_PHI]'), 2)
            self.assertIn(r'tube 5\" ssn=[REDACTED_SSN]\" [REDACTED_PHI]', log_text)
            self.assertIn(r'auth=\"Bearer [REDACTED_TOKEN]\" ok [REDACTED_PHI], mrn=45', log_text)
            self.assertIn(r'"msg":"auth=\"Bearer [REDACTED_TOKEN]\""', log_text)
            self.assertEqual(log_text.count(r'"msg":"auth=\"Basic [REDACTED_TOKEN]\""'), 2)
            self.assertIn(r'"msg":"ssn=[REDACTED_SSN]"', log_text)
            self.assertIn(r'"msg":"[REDACTED_RRN]"', log_text)
            self.assertEqual(log_text.count(r'"msg":"Bearer [REDACTED_TOKEN],[REDACTED_PHI]"'), 2)
            self.assertIn(r'"msg":"ssn=[REDACTED_SSN]|[REDACTED_PHI]"', log_text)
            self.assertIn(r'"msg":"msg=\"[REDACTED_PHI]\""', log_text)
            self.assertIn('"msg":"msg=\'[REDACTED_PHI]\' [REDACTED_PHI]"', log_text)
            self.assertIn(r'{\"hl7\":\"[REDACTED_PHI]\",\"ok\":true}', log_text)
            self.assertEqual(log_text.count(r'msg=\"[REDACTED_PHI]\" ok=1'), 6)
            self.assertEqual(log_text.count(r'"msg":"Bearer [REDACTED_TOKEN]Basic [REDACTED_TOKEN]"'), 2)
            self.assertEqual(log_text.count(r'"msg":"Bearer [REDACTED_TOKEN][REDACTED_PHI]"'), 3)
            self.assertIn(r'"msg":"Bearer [REDACTED_TOKEN]|[REDACTED_PHI]"', log_text)
            self.assertIn(r'{\"hl7\":\"MSH|1\\r[REDACTED_PHI]\",\"ok\":true}', log_text)
            self.assertIn(r'"msg":"msg=\"ssn=[REDACTED_SSN]\""', log_text)
            self.assertIn(r'"msg":"msg=\"Bearer [REDACTED_TOKEN]Basic [REDACTED_TOKEN]\""', log_text)
            self.assertIn(r'{\"msg\":\"ssn=[REDACTED_SSN]\"}', log_text)
            self.assertEqual(log_text.count(r'"msg":"\"ssn=[REDACTED_SSN]\""'), 4)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\r[REDACTED_PHI]\",\"ok\":true}', log_text)
            self.assertEqual(log_text.count(r'{\"msg\":\"[REDACTED_PHI]\\n[REDACTED_PHI]\"}'), 2)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\n[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"hl7\":\"[REDACTED_PHI]\" , \"ok\":true}', log_text)
            self.assertIn(r'{\"msg\":\"{\\\"auth\\\":\\\"Bearer [REDACTED_TOKEN]\\\\r[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\t[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\r\\n\\t[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"[REDACTED_PHI]\\n\\t[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\n\\t[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"[REDACTED_PHI]\\\\n[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"{\\\"id\\\":\\\"ssn=[REDACTED_SSN]\\\"}\"}', log_text)
            self.assertIn('"msg":"Bearer [REDACTED_TOKEN]|ok"', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN][REDACTED_PHI]\"}', log_text)
            self.assertIn('"msg":"Bearer [REDACTED_TOKEN]"', log_text)
            self.assertIn(r'{\"row\":\"\\\"ssn=[REDACTED_SSN]\\\"\"}', log_text)
            self.assertIn(r'{\"row\":\"\\\"Bearer [REDACTED_TOKEN]\\\"\"}', log_text)
            self.assertIn(r'"msg":"\"note\nssn=[REDACTED_SSN] ok\""', log_text)
            self.assertIn('"msg":"ssn=[REDACTED_SSN], id=1"', log_text)
            self.assertEqual(log_text.count('"msg":"ssn=[REDACTED_SSN]"'), 6)
            self.assertIn('"msg":"[REDACTED_RRN]"', log_text)
            self.assertIn('"msg":"Bearer [REDACTED_TOKEN]"', log_text)
            self.assertIn('"msg":"Basic [REDACTED_TOKEN]"', log_text)
            self.assertEqual(log_text.count(r'"msg":"\"Basic [REDACTED_TOKEN]\""'), 3)
            self.assertIn(r'"msg":"\"Bearer [REDACTED_TOKEN]\""', log_text)
            self.assertIn(r'"{""m"":""ssn=[REDACTED_SSN]""}"', log_text.replace('\\"', '"'))
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\u000d[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\u000a[REDACTED_PHI]\"}', log_text)
            self.assertIn(r'{\"msg\":\"Bearer [REDACTED_TOKEN]\\u0009[REDACTED_PHI]\"}', log_text)
            self.assertEqual(log_text.count(r'{\"row\":\"\\\"[REDACTED_PHI]\\\"\"}'), 5)
            self.assertIn(r'{\"row\":\"7,\\\"[REDACTED_PHI]\\\",ok\"}', log_text)
            self.assertIn('"msg":"Basic [REDACTED_TOKEN]."', log_text)
            self.assertIn(r'"msg":"tube 5\" Basic [REDACTED_TOKEN]"', log_text)
            self.assertIn(r'{\"m\":\"Basic [REDACTED_TOKEN].\"}', log_text)
            self.assertIn(r'"msg":"msg=\"Basic [REDACTED_TOKEN]?\""', log_text)
            self.assertEqual(log_text.count(r'{\"m\":\"ssn=[REDACTED_SSN]\"}'), 6)
            self.assertEqual(log_text.count('"msg":"Basic [REDACTED_TOKEN]"'), 3)
            self.assertEqual(log_text.count(r'{\"m\":\"Basic [REDACTED_TOKEN]\"}'), 3)
            self.assertEqual(log_text.count(r'{\"m\":\"Bearer [REDACTED_TOKEN]\"}'), 6)
            self.assertEqual(log_text.count(r'{\"m\":\"[REDACTED_PHI]\"}'), 9)
            self.assertIn(r'{\"m\":\"[REDACTED_RRN]\"}', log_text)
            self.assertEqual(log_text.count(r'"msg":"1,\"[REDACTED_PHI]\",7"'), 3)
            self.assertEqual(log_text.count(r'"msg":"1,\"Bearer [REDACTED_TOKEN]\",7"'), 2)
            self.assertIn(r'"msg":"\"{\"\"m\"\":\"\"[REDACTED_PHI]\"\"}\""', log_text)
            self.assertIn(r'{\"row\":\"7,\\\"[REDACTED_PHI]\\\",ok\"}', log_text)
            self.assertIn(r'"msg":"\"[REDACTED_PHI], id=1\""', log_text)
            self.assertIn(r'{\"m\":\"[REDACTED_PHI], id=1\"}', log_text)
            self.assertIn(r'{\"m\":\"[REDACTED_PHI]\\n ok=1\"}', log_text)
            self.assertIn(r'{\"m\":\"[REDACTED_PHI] ok=1\"}', log_text)
            self.assertIn(r'{\"m\":\"{\x27m\x27: \x27ssn=[REDACTED_SSN]\x27}\"}'.replace(r"\x27", "'"), log_text)
            self.assertIn(r'{\"m\":\"{\x27m\x27: \x27Basic [REDACTED_TOKEN]\x27}\"}'.replace(r"\x27", "'"), log_text)
            self.assertIn(r'{\"m\":\"{\x27m\x27: \x27[REDACTED_PHI]\x27}\"}'.replace(r"\x27", "'"), log_text)
            self.assertIn('"msg":"Basic [REDACTED_TOKEN], id=1"', log_text)
            self.assertIn('"msg":"ssn=[REDACTED_SSN] ratio=.5"', log_text)
            self.assertIn(r'{\"m\":\"ssn=[REDACTED_SSN]\\n ok=1\"}', log_text)
            self.assertIn(r'"msg":"tube 5\" ssn=[REDACTED_SSN]"', log_text)
            self.assertIn(r'"msg":"msg=\"ssn=[REDACTED_SSN]\" ok=1 level=\"info\""', log_text)
            self.assertIn('"msg":"ssn=[REDACTED_SSN], id=1"', log_text)
            self.assertIn(r'msg=\"Loaded [REDACTED_PHI]\" [REDACTED_PHI]', log_text)
            self.assertIn(r'msg=\"Loaded [REDACTED_PHI]\" level=\"info\" [REDACTED_PHI]', log_text)
            self.assertIn("msg='Loaded [REDACTED_PHI]' [REDACTED_PHI]", log_text)
            self.assertEqual(log_text.count('"[REDACTED_PHI], id=1"'), 3)
            self.assertEqual(log_text.count('"msg":"[REDACTED_PHI]"'), 2)
            self.assertEqual(log_text.count("[REDACTED_PHI], mrn=45"), 8)
            self.assertIn(r'"msg":"\"ssn=[REDACTED_SSN] ok=1\""', log_text)
            self.assertIn(r'"msg":"\"[REDACTED_RRN] ok=1\""', log_text)
            self.assertIn(r'"msg":"\"Bearer [REDACTED_TOKEN] ok=1\""', log_text)
            self.assertIn(r'"msg":"\"[REDACTED_PHI] ok=1\""', log_text)
            self.assertEqual(log_text.count(r'"msg":"{\"m\":\"ssn=[REDACTED_SSN] ok=1\"}"'), 1)
            self.assertIn(r'"msg":"{\"m\":\"Bearer [REDACTED_TOKEN], id=1\"}"', log_text)
            self.assertEqual(log_text.count(r'"msg":"{\"m\":\"[REDACTED_PHI], id=1\"}"'), 4)
            self.assertIn(r"""'m': 'ssn=[REDACTED_SSN] ok=1'""", log_text)
            self.assertIn('"msg":"ssn=[REDACTED_SSN] ok=1"', log_text)
            self.assertIn(r'"msg":"{\"row\":\"\\\"[REDACTED_PHI]\\\"\"}"', log_text)
            self.assertIn(r'"msg":"\"[REDACTED_PHI]\""', log_text)
            self.assertIn(r'"msg":"{\"patient_name\":\"[REDACTED_PHI]\",\"ssn\":\"[REDACTED_SSN]\"}"', log_text)
            self.assertIn(r'"msg":"{\"patient_name\":\"[REDACTED_PHI]\",\"rrn\":\"[REDACTED_RRN]\",\"ok\":1}"', log_text)
            self.assertIn(r"""'patient_name': \"[REDACTED_PHI]\", 'ssn': '[REDACTED_SSN]'""", log_text)
            self.assertIn(r'"msg":"{\"m\":\"{\\\"patient_name\\\":\\\"[REDACTED_PHI]\\\",\\\"ssn\\\":\\\"[REDACTED_SSN]\\\"}\"}"', log_text)
            self.assertIn(r'"msg":"\"{\"\"patient_name\"\":\"\"[REDACTED_PHI]\"\",\"\"ssn\"\":\"\"[REDACTED_SSN]\"\"}\""', log_text)
            self.assertIn(r'"msg":"{\"patient_name\":[REDACTED_PHI],\"ok\":1}"', log_text)
            self.assertIn(r'"msg":"{\"ssn\":[REDACTED_SSN],\"ok\":1}"', log_text)
            self.assertEqual(sym_target.read_text(encoding="utf-8"), "KEEP")
            self.assertEqual([p.name for p in tmpdir.glob("*.tmp.*")], [])

    def test_decision_ref_and_workflow_audit_gate(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            # Compile-time negative checks: private literal construction, double use (E_MOVE), wrong token type (E_TYPE)
            neg_cases = [
                (
                    "direct_construct.sal",
                    "module neg_construct;\nimport salus.audit;\n"
                    "fn main() {\n"
                    "    let _d = audit::DecisionRef {\n"
                    "        decision_id: \"D1\", job_id: \"J1\", job_version: 0,\n"
                    "        target_patient: PatientId::new(\"P1\"), order_version: 1, audit_ts_ms: 1,\n"
                    "    };\n"
                    "}\n",
                    "[E_",
                ),
                (
                    "double_consume.sal",
                    "module neg_move;\nimport salus.audit;\nimport salus.workflow;\n"
                    "fn f(d: audit::DecisionRef) {\n"
                    "    let j1 = workflow::GatewayJob {\n"
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: PatientId::new(\"P0\"),\n"
                    "        order_version: 1, job_version: 0, state: workflow::GatewayState::PendingReceipt,\n"
                    "        redecide_flagged: false, has_initiation_marker: false,\n"
                    "    };\n"
                    "    let j2 = workflow::GatewayJob {\n"
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: PatientId::new(\"P0\"),\n"
                    "        order_version: 1, job_version: 0, state: workflow::GatewayState::PendingReceipt,\n"
                    "        redecide_flagged: false, has_initiation_marker: false,\n"
                    "    };\n"
                    "    let _r1 = audit::apply_decision(j1, d, workflow::GatewayState::Linked);\n"
                    "    let _r2 = audit::apply_decision(j2, d, workflow::GatewayState::Linked);\n"
                    "}\nfn main() {}\n",
                    "[E_MOVE]",
                ),
                (
                    "wrong_token.sal",
                    "module neg_type;\nimport salus.audit;\nimport salus.workflow;\n"
                    "fn f(p: audit::PendingDecisionRef) {\n"
                    "    let j = workflow::GatewayJob {\n"
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: PatientId::new(\"P0\"),\n"
                    "        order_version: 1, job_version: 0, state: workflow::GatewayState::PendingAudit,\n"
                    "        redecide_flagged: false, has_initiation_marker: false,\n"
                    "    };\n"
                    "    let _r = audit::apply_decision(j, p, workflow::GatewayState::Linked);\n"
                    "}\nfn main() {}\n",
                    "[E_TYPE]",
                ),
            ]
            for fname, code, needle in neg_cases:
                p = tmpdir / fname
                p.write_text(code, encoding="utf-8")
                res = subprocess.run([str(BINARY), "check", str(p)], capture_output=True, text=True, timeout=30)
                self.assertNotEqual(res.returncode, 0, fname)
                self.assertIn(needle, res.stderr, f"{fname}: {res.stderr}")

            prog = """
module decision_ref_e2e;
import salus.audit;
import salus.workflow;
import salus.env;

export fn main() -> i32 {
    let audit_path: str = env::arg(0);
    let ckpt_path: str = f"{audit_path}.ckpt";
    match audit::open_raii(audit_path) {
        Err(_) => return 9,
        Ok(opened) => {
            var log = opened;
            let job0 = workflow::GatewayJob {
                job_id: "J-1", study_uid: "1.2.3", patient_id: PatientId::new("PAT-0"),
                order_version: 1, job_version: 0,
                state: workflow::GatewayState::PendingReceipt,
                redecide_flagged: false, has_initiation_marker: false,
            };
            match audit::decide(&mut log, "clinician1", "DEC-1", "J-1", 0, PatientId::new("PAT-9"), 1, 2000) {
                Err(_) => return 10,
                Ok(dref) => {
                    if dref.decision_id() != "DEC-1" || dref.job_version() != 0 { return 10; }
                    let exp_p9 = PatientId::new("PAT-9");
                    if !dref.matches_patient(&exp_p9) { return 10; }
                    match audit::apply_decision(job0, dref, workflow::GatewayState::Linked) {
                        Err(_) => return 11,
                        Ok(job1) => {
                            if job1.job_version != 1 || !workflow::job_matches_patient(&job1, &exp_p9) {
                                return 11;
                            }
                            if workflow::gateway_state_code(job1.state) != 3 { return 11; }
                            // Stale job_version mismatch must reject apply_decision.
                            let job_stale = workflow::GatewayJob {
                                job_id: "J-1", study_uid: "1.2.3", patient_id: PatientId::new("PAT-9"),
                                order_version: 1, job_version: 1,
                                state: workflow::GatewayState::Linked,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide(&mut log, "clinician1", "DEC-2", "J-1", 0, PatientId::new("PAT-9"), 1, 2001) {
                                Err(_) => return 12,
                                Ok(d_stale) => {
                                    match audit::apply_decision(job_stale, d_stale, workflow::GatewayState::PendingRegistration) {
                                        Ok(_) => return 12,
                                        Err(_) => {},
                                    }
                                },
                            }
                        },
                    }
                },
            }
            // Blank actor validation blocks issuing DecisionRef (no audit written).
            match audit::decide(&mut log, " ", "DEC-3", "J-1", 0, PatientId::new("PAT-9"), 1, 2002) {
                Ok(_) => return 13,
                Err(e) => { if e.code != -1 { return 14; } },
            }
        },
    }
    if audit::verify_chain(audit_path) != 0 { return 15; }
    let secret_hmac = Secret::new("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    if audit::write_checkpoint_secret(audit_path, ckpt_path, &secret_hmac) != 0 { return 48; }
    if audit::verify_with_checkpoint_secret(audit_path, ckpt_path, &secret_hmac) != 0 { return 49; }

    // Emergency path via PendingDecisionRef: permitted for Quarantined, blocked for Linked.
    let q_job = workflow::GatewayJob {
        job_id: "J-2", study_uid: "1.2.4", patient_id: PatientId::new("PAT-0"),
        order_version: 1, job_version: 0,
        state: workflow::GatewayState::Quarantined,
        redecide_flagged: false, has_initiation_marker: false,
    };
    match audit::decide_emergency("oncall", "EM-1", "J-2", 0, PatientId::new("PAT-EM"), 1, "audit outage", 3000) {
        Err(_) => return 16,
        Ok(pref_ok) => {
            if pref_ok.reason() != "audit outage" { return 16; }
            match audit::apply_emergency_decision(q_job, pref_ok, workflow::GatewayState::Linked) {
                Err(_) => return 17,
                Ok(q_next) => {
                    let exp_em = PatientId::new("PAT-EM");
                    if !workflow::job_matches_patient(&q_next, &exp_em) || q_next.job_version != 1 { return 17; }
                    if workflow::gateway_state_code(q_next.state) != 3 { return 17; }
                    let linked_job = workflow::GatewayJob {
                        job_id: "J-2", study_uid: "1.2.4", patient_id: PatientId::new("PAT-EM"),
                        order_version: 1, job_version: 1,
                        state: workflow::GatewayState::Linked,
                        redecide_flagged: false, has_initiation_marker: false,
                    };
                    match audit::decide_emergency("oncall", "EM-2", "J-2", 1, PatientId::new("PAT-EM"), 1, "audit outage", 3001) {
                        Err(_) => return 18,
                        Ok(pref_bad) => {
                            match audit::apply_emergency_decision(linked_job, pref_bad, workflow::GatewayState::PendingRegistration) {
                                Ok(_) => return 18,
                                Err(_) => {},
                            }
                        },
                    }
                    // PendingAudit + normal DecisionRef must reject; PendingDecisionRef on PendingAudit must succeed.
                    let pa_job = workflow::GatewayJob {
                        job_id: "J-3", study_uid: "1.2.5", patient_id: PatientId::new("PAT-0"),
                        order_version: 1, job_version: 0,
                        state: workflow::GatewayState::PendingAudit,
                        redecide_flagged: false, has_initiation_marker: false,
                    };
                    match audit::open_raii(audit_path) {
                        Err(_) => return 19,
                        Ok(opened2) => {
                            var log2 = opened2;
                            match audit::decide(&mut log2, "clinician1", "DEC-PA", "J-3", 0, PatientId::new("PAT-PA"), 1, 3002) {
                                Err(_) => return 19,
                                Ok(d_pa) => {
                                    match audit::apply_decision(pa_job, d_pa, workflow::GatewayState::Linked) {
                                        Ok(_) => return 19,
                                        Err(_) => {},
                                    }
                                },
                            }
                        },
                    }
                    let pa_job2 = workflow::GatewayJob {
                        job_id: "J-3", study_uid: "1.2.5", patient_id: PatientId::new("PAT-0"),
                        order_version: 1, job_version: 0,
                        state: workflow::GatewayState::PendingAudit,
                        redecide_flagged: false, has_initiation_marker: false,
                    };
                    match audit::decide_emergency("oncall", "EM-PA", "J-3", 0, PatientId::new("PAT-PA"), 1, "audit outage", 3003) {
                        Err(_) => return 20,
                        Ok(pref_pa) => {
                            match audit::apply_emergency_decision(pa_job2, pref_pa, workflow::GatewayState::Linked) {
                                Err(_) => return 20,
                                Ok(pa_next) => {
                                    if workflow::gateway_state_code(pa_next.state) != 3 { return 20; }
                                },
                            }
                        },
                    }
                    // Registered -> Done and initiated NeedsCorrection -> Done must reject apply_decision.
                    match audit::open_raii(audit_path) {
                        Err(_) => return 21,
                        Ok(opened3) => {
                            var log3 = opened3;
                            let reg_job = workflow::GatewayJob {
                                job_id: "J-4", study_uid: "1.2.6", patient_id: PatientId::new("PAT-4"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Registered,
                                redecide_flagged: false, has_initiation_marker: true,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-REG", "J-4", 0, PatientId::new("PAT-4"), 1, 3004) {
                                Err(_) => return 21,
                                Ok(d_reg) => {
                                    match audit::apply_decision(reg_job, d_reg, workflow::GatewayState::Done) {
                                        Ok(_) => return 22,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let nc_init = workflow::GatewayJob {
                                job_id: "J-5", study_uid: "1.2.7", patient_id: PatientId::new("PAT-5"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::NeedsCorrection,
                                redecide_flagged: false, has_initiation_marker: true,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-NC", "J-5", 0, PatientId::new("PAT-5"), 1, 3005) {
                                Err(_) => return 23,
                                Ok(d_nc) => {
                                    match audit::apply_decision(nc_init, d_nc, workflow::GatewayState::Done) {
                                        Ok(_) => return 24,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let dlq_init = workflow::GatewayJob {
                                job_id: "J-6", study_uid: "1.2.8", patient_id: PatientId::new("PAT-6"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::DeadLetterQueue,
                                redecide_flagged: false, has_initiation_marker: true,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-DLQ", "J-6", 0, PatientId::new("PAT-6"), 1, 3006) {
                                Err(_) => return 25,
                                Ok(d_dlq) => {
                                    match audit::apply_decision(dlq_init, d_dlq, workflow::GatewayState::Done) {
                                        Err(_) => return 26,
                                        Ok(done_job) => {
                                            if workflow::gateway_state_code(done_job.state) != 12 { return 27; }
                                        },
                                    }
                                },
                            }
                            // Ordinary discard (Withdrawn -> Done, non-initiated Quarantined -> Done):
                            // reject mismatched target_patient and preserve job.patient_id when matching.
                            let wd_job_bad = workflow::GatewayJob {
                                job_id: "J-7", study_uid: "1.2.9", patient_id: PatientId::new("PAT-7"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Withdrawn,
                                redecide_flagged: false, has_initiation_marker: true,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-WD-BAD", "J-7", 0, PatientId::new("PAT-OTHER"), 1, 3007) {
                                Err(_) => return 28,
                                Ok(d_wd_bad) => {
                                    match audit::apply_decision(wd_job_bad, d_wd_bad, workflow::GatewayState::Done) {
                                        Ok(_) => return 29,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let wd_job_ok = workflow::GatewayJob {
                                job_id: "J-7", study_uid: "1.2.9", patient_id: PatientId::new("PAT-7"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Withdrawn,
                                redecide_flagged: false, has_initiation_marker: true,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-WD-OK", "J-7", 0, PatientId::new("PAT-7"), 1, 3008) {
                                Err(_) => return 30,
                                Ok(d_wd_ok) => {
                                    match audit::apply_decision(wd_job_ok, d_wd_ok, workflow::GatewayState::Done) {
                                        Err(_) => return 31,
                                        Ok(done_wd) => {
                                            let exp_p7 = PatientId::new("PAT-7");
                                            if !workflow::job_matches_patient(&done_wd, &exp_p7) || workflow::gateway_state_code(done_wd.state) != 12 { return 32; }
                                        },
                                    }
                                },
                            }
                            let q_disc_bad = workflow::GatewayJob {
                                job_id: "J-8", study_uid: "1.2.10", patient_id: PatientId::new("PAT-8"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Quarantined,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-QD-BAD", "J-8", 0, PatientId::new("PAT-OTHER"), 1, 3009) {
                                Err(_) => return 33,
                                Ok(d_qd_bad) => {
                                    match audit::apply_decision(q_disc_bad, d_qd_bad, workflow::GatewayState::Done) {
                                        Ok(_) => return 34,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let q_disc_ok = workflow::GatewayJob {
                                job_id: "J-8", study_uid: "1.2.10", patient_id: PatientId::new("PAT-8"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Quarantined,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide(&mut log3, "clinician1", "DEC-QD-OK", "J-8", 0, PatientId::new("PAT-8"), 1, 3010) {
                                Err(_) => return 35,
                                Ok(d_qd_ok) => {
                                    match audit::apply_decision(q_disc_ok, d_qd_ok, workflow::GatewayState::Done) {
                                        Err(_) => return 36,
                                        Ok(done_qd) => {
                                            let exp_p8 = PatientId::new("PAT-8");
                                            if !workflow::job_matches_patient(&done_qd, &exp_p8) || workflow::gateway_state_code(done_qd.state) != 12 { return 37; }
                                        },
                                    }
                                },
                            }
                            // Emergency discard (PendingAudit -> Done, non-initiated Quarantined -> Done):
                            let pa_disc_bad = workflow::GatewayJob {
                                job_id: "J-9", study_uid: "1.2.11", patient_id: PatientId::new("PAT-9D"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::PendingAudit,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide_emergency("oncall", "EM-PA-BAD", "J-9", 0, PatientId::new("PAT-OTHER"), 1, "audit outage", 3011) {
                                Err(_) => return 38,
                                Ok(p_pa_bad) => {
                                    match audit::apply_emergency_decision(pa_disc_bad, p_pa_bad, workflow::GatewayState::Done) {
                                        Ok(_) => return 39,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let pa_disc_ok = workflow::GatewayJob {
                                job_id: "J-9", study_uid: "1.2.11", patient_id: PatientId::new("PAT-9D"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::PendingAudit,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide_emergency("oncall", "EM-PA-OK", "J-9", 0, PatientId::new("PAT-9D"), 1, "audit outage", 3012) {
                                Err(_) => return 40,
                                Ok(p_pa_ok) => {
                                    match audit::apply_emergency_decision(pa_disc_ok, p_pa_ok, workflow::GatewayState::Done) {
                                        Err(_) => return 41,
                                        Ok(done_pa) => {
                                            let exp_p9d = PatientId::new("PAT-9D");
                                            if !workflow::job_matches_patient(&done_pa, &exp_p9d) || workflow::gateway_state_code(done_pa.state) != 12 { return 42; }
                                        },
                                    }
                                },
                            }
                            let q_disc_em_bad = workflow::GatewayJob {
                                job_id: "J-8", study_uid: "1.2.10", patient_id: PatientId::new("PAT-8"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Quarantined,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide_emergency("oncall", "EM-QD-BAD", "J-8", 0, PatientId::new("PAT-OTHER"), 1, "audit outage", 3013) {
                                Err(_) => return 43,
                                Ok(p_qd_bad) => {
                                    match audit::apply_emergency_decision(q_disc_em_bad, p_qd_bad, workflow::GatewayState::Done) {
                                        Ok(_) => return 44,
                                        Err(_) => {},
                                    }
                                },
                            }
                            let q_disc_em_ok = workflow::GatewayJob {
                                job_id: "J-8", study_uid: "1.2.10", patient_id: PatientId::new("PAT-8"),
                                order_version: 1, job_version: 0,
                                state: workflow::GatewayState::Quarantined,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide_emergency("oncall", "EM-QD-OK", "J-8", 0, PatientId::new("PAT-8"), 1, "audit outage", 3014) {
                                Err(_) => return 45,
                                Ok(p_qd_ok) => {
                                    match audit::apply_emergency_decision(q_disc_em_ok, p_qd_ok, workflow::GatewayState::Done) {
                                        Err(_) => return 46,
                                        Ok(done_qd_em) => {
                                            let exp_p8e = PatientId::new("PAT-8");
                                            if !workflow::job_matches_patient(&done_qd_em, &exp_p8e) || workflow::gateway_state_code(done_qd_em.state) != 12 { return 47; }
                                        },
                                    }
                                },
                            }
                        },
                    }
                },
            }
        },
    }
    io::println("DECISION_REF_OK");
    return 0;
}
"""
            shim_obj = tmpdir / "obs_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            src = tmpdir / "decision_ref.sal"
            exe = tmpdir / "decision_ref"
            src.write_text(prog, encoding="utf-8")
            bld = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(exe), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            audit_file = tmpdir / "decision_audit.log"
            run = subprocess.run([str(exe), str(audit_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"rc={run.returncode} out={run.stdout} err={run.stderr}")
            self.assertIn("DECISION_REF_OK", run.stdout)
            audit_text = audit_file.read_text(encoding="utf-8")
            self.assertIn("decision:DEC-1/job:J-1@v0/order@v1", audit_text)
            self.assertNotIn("PAT-9", audit_text)

    def test_combinatorial_wrapper_matrix_and_linear_scaling(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        driver_c = r"""
#include "salus_rt_observability.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    int32_t lh = salus_rt_log_open(argv[1]);
    if (lh < 1) return 3;
    char* buf = NULL;
    size_t cap = 0;
    uint32_t len = 0;
    clock_t cpu_start = clock();
    while (fread(&len, sizeof(len), 1, stdin) == 1) {
        if (len + 1 > cap) {
            cap = len + 1;
            char* nb = (char*)realloc(buf, cap);
            if (!nb) return 4;
            buf = nb;
        }
        if (len > 0 && fread(buf, 1, len, stdin) != len) return 5;
        buf[len] = '\0';
        if (salus_rt_log_write(lh, SALUS_LOG_INFO, "gw", buf) != SALUS_OBS_OK) return 6;
    }
    clock_t cpu_end = clock();
    double cpu_us = ((double)(cpu_end - cpu_start) * 1000000.0) / (double)CLOCKS_PER_SEC;
    int64_t rc = salus_rt_log_redaction_count(lh);
    if (salus_rt_log_close(lh) != SALUS_OBS_OK) return 7;
    if (argc >= 4) {
        int32_t ah = salus_rt_audit_open(argv[2]);
        if (ah < 1) return 8;
        for (int ai = 3; ai < argc; ++ai) {
            if (salus_rt_audit_append(ah, "gw", "CHECK", argv[ai], 1700000000 + (ai - 3)) != SALUS_OBS_ERR_INVALID) {
                fprintf(stderr, "audit_append unexpectedly accepted argv[%d]=%s\n", ai, argv[ai]);
                return 9;
            }
        }
        if (salus_rt_audit_close(ah) != SALUS_OBS_OK) return 10;
    }
    free(buf);
    printf("COUNT=%lld CPU_US=%.0f\n", (long long)rc, cpu_us);
    return 0;
}
"""
        def json_esc(s):
            return (
                s.replace("\\", "\\\\")
                .replace('"', '\\"')
                .replace("\r", "\\r")
                .replace("\n", "\\n")
                .replace("\t", "\\t")
            )

        def w_json(s):
            return '{"m":"' + json_esc(s) + '"}'

        def w_csv(s):
            return '"' + s.replace('"', '""') + '"'

        def w_tube(s):
            return 'tube 5" ' + s

        def w_note(s):
            return '"note\n' + s + ' ok"'

        def w_pyrepr(s):
            return "{'m': '" + s.replace("\\", "\\\\").replace("'", "\\'") + "'}"

        token_specs = [
            ("ssn=", "123456789", "123456789", False),
            ("ssn=", "123 45 6789", "45 6789", False),
            ("rrn=", "900101-1234567", "900101-1234567", False),
            ("Bearer ", "TOKSECRET99", "TOKSECRET99", False),
            ("Basic ", "YWRtaW46cGFzcw==", "YWRtaW46cGFzcw", False),
            ("Basic ", "dXNlcjpwYXNz=", "dXNlcjpwYXNz", False),
            ("Basic ", "dXNlcjpwYWE=", "dXNlcjpwYWE", False),
            ("PHI:", "Alice Mary Doe", "Alice", False),
            ("patient_name=", "Kim Min Su", "Kim", False),
            ("PHI:", "Doe, Alice", "Alice", True),
            ("patient_name=", "Doe; Alice", "Alice", True),
            ("patientname=", "Doe | Alice", "Alice", True),
            ("patient_name=", 'Doe ""Alice"" Smith', "Alice", True),
        ]
        inner_quotes = [("", ""), ('"', '"'), ("'", "'"), ('""', '""'), ("''", "''")]
        lead_ws = ["", " ", "\t"]
        suffixes = [
            "",
            ".",
            "?",
            ", id=1",
            " ok=1",
            r"\rPID|1||HL7CANARY||DOE^JANE",
            r"\n\tNK1|1|SMITH^JANE|SPO",
            r"\u000dPID|1||HL7CANARY||DOE^JANE",
        ]
        wrappers = [
            lambda s: s,
            w_json,
            w_csv,
            w_tube,
            w_note,
            lambda s: w_json(w_csv(s)),
            lambda s: w_csv(w_json(s)),
            lambda s: w_json(w_json(s)),
            lambda s: w_json(w_csv(w_json(s))),
            w_pyrepr,
        ]
        csv_top_wrappers = {2, 5, 8}
        matrix = []
        for prefix, secret, canary, quoted_only in token_specs:
            extra_c = ("Doe", "Smith") if secret == 'Doe ""Alice"" Smith' else ()
            for qo, qc in inner_quotes:
                if quoted_only and qo == "":
                    continue
                for ws in lead_ws:
                    core = f"{prefix}{qo}{ws}{secret}{qc}"
                    for suf in suffixes:
                        s_canaries = (
                            (canary,)
                            + extra_c
                            + (("HL7CANARY", "SMITH", "JANE") if "PID|" in suf or "NK1|" in suf else ())
                        )
                        must_keep = ()
                        if suf == ", id=1":
                            must_keep = ("id=1",)
                        elif suf == " ok=1":
                            must_keep = ("ok=1",)
                        msg = core + suf
                        for wfn in wrappers:
                            wrapped = wfn(msg)
                            matrix.append((wrapped, s_canaries, must_keep))
        r19_cores = [
            (r"PHI:\t'Doe, Alice'", ("Alice", "Doe"), ()),
            (r"PHI:\t'Doe, Alice', id=1", ("Alice", "Doe"), ("id=1",)),
            (r"patientname=\t'Doe; Alice' ok=1", ("Alice", "Doe"), ("ok=1",)),
            (r"patient_name=\t' Doe | Alice' ok=1", ("Alice", "Doe"), ("ok=1",)),
            (r"PHI:\n'Doe, Alice', id=1", ("Alice", "Doe"), ("id=1",)),
            (r"PHI:\n ok=1", (), ("ok=1",)),
            (r'patient_name="Doe ""Alice"" Smith"', ("Alice", "Doe", "Smith"), ()),
            (r'patient_name="Doe ""Alice"" Smith" ok=1', ("Alice", "Doe", "Smith"), ("ok=1",)),
            (r'Bearer "tok""midsec""end", id=1', ("tok", "midsec"), ("id=1",)),
            (r"Bearer 'tok''midsec''end' ok=1", ("tok", "midsec"), ("ok=1",)),
            (r"ssn=\n 123456789, id=1", ("123456789",), ("id=1",)),
            (r"ssn=\u000c 123456789 ok=1", ("123456789",), ("ok=1",)),
            (r"Bearer \r TOKSECRET99, id=1", ("TOKSECRET99",), ("id=1",)),
            (r"ssn=\n ok=1", (), ("ok=1",)),
            (r"Basic '' dXNlcjpwYWE=.", ("dXNlcjpwYWE",), ()),
            (r"Basic '' dXNlcjpwYWE=., id=1", ("dXNlcjpwYWE",), ("id=1",)),
            (r"{'m': 'ssn=\' 123456789\''}", ("123456789",), ()),
            (r"{'m': 'Basic \' dXNlcjpwYXNz=\''}", ("dXNlcjpwYXNz",), ()),
            (r"{'m': 'PHI:\'Doe, Alice\''}", ("Alice", "Doe"), ()),
        ]
        for msg, canaries, must_keep in r19_cores:
            for wfn in wrappers:
                matrix.append((wfn(msg), canaries, must_keep))
        r20_cores = [
            (r'Bearer "tok\"midsec\"end", id=1', ("tok", "midsec", "end"), ("id=1",)),
            (r'ssn="123\"456789" ok=1', ("123", "456789"), ("ok=1",)),
            (r'rrn="900101\"1234567", id=1', ("900101", "1234567"), ("id=1",)),
            (r'Basic "dXNl\"cjpwYXNz" ok=1', ("dXNl", "cjpwYXNz"), ("ok=1",)),
            (r'patient_name="Doe \"Al\", Smith", id=1', ("Doe", "Al", "Smith"), ("id=1",)),
            (r'1,"PHI:""Doe """"Al"""", Smith""",7', ("Doe", "Al", "Smith"), (",7",)),
            (r'1,"patient_name=""Doe """"Al"""", Smith""",7', ("Doe", "Al", "Smith"), (",7",)),
            (r'patient_name="Doe ""Al"", Smith", id=1', ("Doe", "Al", "Smith"), ("id=1",)),
            (r'patient_name="Doe ""Al"". Jr" ok=1', ("Doe", "Al", "Jr"), ("ok=1",)),
            (r'1,"patient_name=""Doe \""Al\"", Smith""",7', ("Doe", "Al", "Smith"), (",7",)),
            (r'1,"Bearer ""tok\"" end""",7', ("tok", "end"), (",7",)),
            (r'1,"Bearer ""tok""""mid"""" end""",7', ("tok", "mid", "end"), (",7",)),
            (r'Bearer "tok""mid"". end", id=1', ("tok", "mid", "end"), ("id=1",)),
            (r'7,"patientname=""Doe """"Al"""", Smith""",ok', ("Doe", "Al", "Smith"), (",ok",)),
            (r'"PHI:""Doe """"Al"""", Smith""", id=1', ("Doe", "Al", "Smith"), ("id=1",)),
            (r'patient_name=""Doe ""Al"", Smith"" ok=1', ("Doe", "Al", "Smith"), ("ok=1",)),
            (r'Bearer ""tok""midsec""end"" ok=1', ("tok", "midsec", "end"), ("ok=1",)),
        ]
        for msg, canaries, must_keep in r20_cores:
            for wfn in wrappers:
                matrix.append((wfn(msg), canaries, must_keep))
        r22_cores = [
            ("ssn='123\"\"456789' ok=1", ("123", "456789"), ("ok=1",), False),
            ("rrn='900101\"\"1234567' ok=1", ("900101", "1234567"), ("ok=1",), False),
            ("Bearer 'tok\"\"mid\"\"end' ok=1", ("tok", "mid", "end"), ("ok=1",), False),
            ("patient_name='Doe \"\"Al\"\", Smith' ok=1", ("Doe", "Al", "Smith"), ("ok=1",), False),
            (r"Bearer 'tok\'midsec\'end', id=1", ("tok", "midsec", "end"), ("id=1",), False),
            (r"ssn='123\'456789' ok=1", ("123", "456789"), ("ok=1",), False),
            (r"rrn='900101\'1234567', id=1", ("900101", "1234567"), ("id=1",), False),
            (r"Basic 'dXNl\'cjpwYXNz' ok=1", ("dXNl", "cjpwYXNz"), ("ok=1",), False),
            (r"patient_name='O\'Brien, Alice', id=1", ("Brien", "Alice"), ("id=1",), False),
            (r"patient_name='Kim\\', id=1", ("Kim",), ("id=1",), False),
            ('ssn="""BBBB""DDDD" ok=1', ("BBBB", "DDDD"), ("ok=1",), False),
            ('PHI:"Jane" Smith, id=1', ("Jane", "Smith"), ("id=1",), True),
            ('patient_name=", Alice"', ("Alice",), (), False),
            ('"PHI:"", Alice"""', ("Alice",), (), False),
            ('patient_name="", id=1', (), ("id=1",), False),
            ("ssn=123  45 6789, id=1", ("123", "45", "6789"), ("id=1",), False),
            ("ssn=123\t45\t6789, id=1", ("123", "45", "6789"), ("id=1",), False),
            ('{"patient_name":"Jane Smith","ssn":"123456789"}', ("Jane", "Smith", "123456789"), (), False),
            ('{"patient_name":"Jane \\"Jack\\" Doe","rrn":"9001011234567","ok":1}', ("Jane", "Jack", "Doe", "9001011234567"), ("ok", ":1"), False),
            ("{'patient_name': \"O'Brien, Alice\", 'ssn': '123456789'}", ("Brien", "Alice", "123456789"), (), False),
            ('{"patient_name":{"first":"Jane","last":"Smith"},"ok":1}', ("Jane", "Smith", "first", "last"), ("ok", ":1"), False),
            ('{"ssn":123456789,"ok":1}', ("123456789",), ("ok", ":1"), False),
            (r'patient_name="Doe \"Al\", ok=1"', ("Doe", "Al", "ok=1"), (), False),
            (r'{"patient_name":"Jane \"ok=1\" Doe","status":1}', ("Jane", "ok=1", "Doe"), ("status", ":1"), False),
            (r'{"patient_name":{"first":"Kim\\","last":"Smith"},"ok":1}', ("Kim", "Smith", "first", "last"), ("ok", ":1"), False),
            (r'{"patient_name":"Kim\\","ok":1}', ("Kim",), ("ok", ":1"), False),
        ]
        for msg, canaries, must_keep, skip_csv_keep in r22_cores:
            for widx, wfn in enumerate(wrappers):
                mk = () if (skip_csv_keep and widx in csv_top_wrappers) else must_keep
                matrix.append((wfn(msg), canaries, mk))
        r23_cores = [
            ('{"patient_name"' + (' ' * 33) + ':"Jane","ok":1}', ("Jane",), ("ok", ":1"), False),
            (r'{"patient\u005fname":"Jane","ok":1}', ("Jane",), ("ok", ":1"), False),
            (r'{"patient\u005Fname":"Jane","ok":1}', ("Jane",), ("ok", ":1"), False),
            (r'{"\u0073\u0073\u006e":"123456789","ok":1}', ("123456789",), ("ok", ":1"), False),
            ('{"patient_name":["","Jane"],"ok":1}', ("Jane",), ("ok", ":1"), False),
            ('{"patient_name":["]","Jane"],"ok":1}', ("Jane",), ("ok", ":1"), False),
            ('{"patient_name":{"a":"","b":"Jane"},"ok":1}', ("Jane",), ("ok", ":1"), False),
            ('ssn=",123456789"', ("123456789",), (), False),
            ('ssn="123,45,6789", id=1', ("123", "45", "6789"), ("id=1",), False),
            ('ssn=" ,123456789", id=1', ("123456789",), ("id=1",), False),
            ('{"phi":["A\\\\","]LEAK_ARR"],"ok":1}', ("A\\\\", "LEAK_ARR"), ("ok", ":1"), False),
            ('{"phi":["A\\\\",' + (" " * 20) + '"]LEAK_ARR"],"ok":1}', ("A\\\\", "LEAK_ARR"), ("ok", ":1"), False),
            (json.dumps({"a": {"b": {"phi": ["A\\", "]LEAK_ARR"], "ok": 1}}}, indent=4), ("A\\", "LEAK_ARR"), ("ok",), False),
            (json.dumps({"a": {"b": {"patient_name": ["ok", "LEAK_ARR"]}}}, indent=4), ("LEAK_ARR",), (), False),
            ('{"phi":{"k\\\\":"}LEAK_OBJ"},"ok":1}', ("LEAK_OBJ",), ("ok", ":1"), False),
            ('"' * 256 + 'patient_name":"Jane"', ("Jane",), (), False),
        ]
        for msg, canaries, must_keep, skip_csv_keep in r23_cores:
            for widx, wfn in enumerate(wrappers):
                mk = () if (skip_csv_keep and widx in csv_top_wrappers) else must_keep
                matrix.append((wfn(msg), canaries, mk))
        phi_5lvl = json.dumps({"phi": "VAL_5LVL_PHI"})
        for _ in range(5):
            phi_5lvl = json.dumps(phi_5lvl)
        self.assertIn("\\" * 31 + '"phi', phi_5lvl)
        phi_6lvl = json.dumps(phi_5lvl)
        self.assertIn("\\" * 63 + '"phi', phi_6lvl)
        u20_esc_case = r'{"m":"{\"phi\"\u0020:\"CANARY_U20\"}"}'
        u70_sib_case = r'{"m":"{\"phi\":\"A\\\\\",\"\\u0070atient_name\":\"CANARY_U70\"}"}'
        extra_cases = [
            ('tube 5" ssn=" 123456789', ("123456789",), ()),
            ('ssn="" 123 45 6789', ("45 6789",), ()),
            ("Basic '' YWRtaW46cGFzcw==", ("YWRtaW46cGFzcw",), ()),
            ('ssn="" ratio=.5', (), ("ratio=.5",)),
            (r'{"m":"ssn=\t 123456789"}', ("123456789",), ()),
            (r'{"m":"ssn=\u0009 123456789"}', ("123456789",), ()),
            (r'{"m":"Bearer\tTOKSECRET99"}', ("TOKSECRET99",), ()),
            ('{"row":"\\"PHI:\\"\\"Doe, Alice\\"\\"\\""}', ("Alice", "Doe"), ()),
            ('""""patient_name"":""Alice"""', ("Alice",), ()),
            ('"x,"""patient_name"":""Alice"""', ("Alice",), ()),
            ('""""""patient_name"":""Alice"""', ("Alice",), ()),
            (phi_5lvl, ("VAL_5LVL_PHI",), ()),
            (phi_6lvl, ("VAL_5LVL_PHI",), ()),
            (u20_esc_case, ("CANARY_U20",), ()),
            (u70_sib_case, ("CANARY_U70",), ()),
        ]
        matrix.extend(extra_cases)
        self.assertGreaterEqual(len(matrix), 10000)

        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            drv_c = tmpdir / "drv.c"
            drv_exe = tmpdir / "drv"
            drv_c.write_text(driver_c, encoding="utf-8")
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", str(drv_c), str(SHIM_C), "-o", str(drv_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            log_path = tmpdir / "matrix.jsonl"
            payload = b"".join(
                struct.pack("<I", len(m.encode("utf-8"))) + m.encode("utf-8")
                for m, _, _ in matrix
            )
            audit_5lvl_path = tmpdir / "audit_5lvl.log"
            t0 = time.monotonic()
            res = subprocess.run(
                [str(drv_exe), str(log_path), str(audit_5lvl_path), phi_5lvl, u20_esc_case, u70_sib_case],
                input=payload, capture_output=True, timeout=30,
            )
            self.assertEqual(res.returncode, 0, res.stderr.decode("utf-8", errors="replace"))
            elapsed_matrix = time.monotonic() - t0
            self.assertLess(elapsed_matrix, 10.0)
            lines = log_path.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lines), len(matrix))
            decoded_all = []
            for idx, (line, (wrapped, canaries, must_keep)) in enumerate(zip(lines, matrix)):
                decoded = json.loads(line)["msg"]
                decoded_all.append(decoded)
                for canary in canaries:
                    self.assertNotIn(canary, decoded, f"leak at idx={idx} wrapped={wrapped!r} out={decoded!r}")
                for keep in must_keep:
                    self.assertIn(keep, decoded, f"lost non-PHI field {keep!r} at idx={idx} wrapped={wrapped!r} out={decoded!r}")
            decoded_set = set(decoded_all)
            self.assertIn('{"row":"\\"[REDACTED_PHI]\\""}', decoded_set)
            self.assertIn("ssn=[REDACTED_SSN], id=1", decoded_set)
            self.assertIn("Basic [REDACTED_TOKEN].", decoded_set)
            self.assertIn("[REDACTED_PHI] ok=1", decoded_set)

            # Noise-tolerant in-process CPU scaling check: N = 2000 vs N = 8000 (4x size across 40x8 msgs)
            cpu_us = {}
            for scale in (2000, 8000):
                base_stress = [
                    "Bearer " + ("\\r\\n" * scale) + "STRESSLEAK",
                    'msg="ssn=\\"' + ('"' * scale) + 'STRESSLEAK\\""',
                    'msg="ssn=\\"' + ('\\"' * (scale // 2)) + 'STRESSLEAK\\""',
                    "Bearer " + ("\\\\" * scale) + "\\r\\nSTRESSLEAK",
                    "Bearer " + ("\\u000d\\u000a" * (scale // 2)) + "STRESSLEAK",
                    "PHI:" + ("\\\\" * scale) + "STRESSLEAK",
                    "patientname=" + ("\\\\" * scale) + "STRESSLEAK",
                    "patient_name=" + ("\\\\" * scale) + "STRESSLEAK",
                ]
                stress = base_stress * 40
                spayload = b"".join(
                    struct.pack("<I", len(s.encode("utf-8"))) + s.encode("utf-8")
                    for s in stress
                )
                slog = tmpdir / f"stress_{scale}.jsonl"
                sres = subprocess.run([str(drv_exe), str(slog)], input=spayload, capture_output=True, timeout=15)
                self.assertEqual(sres.returncode, 0, sres.stderr.decode("utf-8", errors="replace"))
                sout = sres.stdout.decode("utf-8").strip()
                cpu_token = [tok for tok in sout.split() if tok.startswith("CPU_US=")]
                self.assertEqual(len(cpu_token), 1, f"unexpected driver stdout: {sout!r}")
                cpu_us[scale] = float(cpu_token[0].split("=", 1)[1])
                stext = slog.read_text(encoding="utf-8")
                self.assertNotIn("STRESSLEAK", stext)
            self.assertLess(cpu_us[8000], 2_000_000.0, f"stress CPU too high: {cpu_us}")
            self.assertLessEqual(
                cpu_us[8000],
                max(cpu_us[2000] * 9.0, 20_000.0),
                f"superlinear scaling detected: {cpu_us}",
            )

            # Ordinary non-sensitive repeated-quote JSON scaling check: N = 4000 vs N = 16000
            plain_quote_us = {}
            for scale in (4000, 16000):
                qstress = [
                    json.dumps({"m": '"' * scale + "x"}),
                    '"' * scale + "x",
                    ('\\"' * scale) + "x",
                ] * 25
                qpayload = b"".join(
                    struct.pack("<I", len(s.encode("utf-8"))) + s.encode("utf-8")
                    for s in qstress
                )
                qlog = tmpdir / f"qstress_{scale}.jsonl"
                qres = subprocess.run([str(drv_exe), str(qlog)], input=qpayload, capture_output=True, timeout=15)
                self.assertEqual(qres.returncode, 0, qres.stderr.decode("utf-8", errors="replace"))
                qout = qres.stdout.decode("utf-8").strip()
                qtok = [tok for tok in qout.split() if tok.startswith("CPU_US=")]
                self.assertEqual(len(qtok), 1, f"unexpected driver stdout: {qout!r}")
                plain_quote_us[scale] = float(qtok[0].split("=", 1)[1])
            self.assertLess(plain_quote_us[16000], 2_000_000.0, f"quote CPU too high: {plain_quote_us}")
            self.assertLessEqual(
                plain_quote_us[16000],
                max(plain_quote_us[4000] * 9.0, 20_000.0),
                f"superlinear quote scaling detected: {plain_quote_us}",
            )

            # R25: Sensitive token + structured JSON quote-run + tail + container backslash linear scaling (N=4000 vs N=20000) & per-line cardinality check
            r24_quote_us = {}
            for scale in (4000, 20000):
                base_r25 = [
                    ("Bearer a" + ('"' * scale) + "SECRET_TOK1", "SECRET_TOK1", "[REDACTED_TOKEN]"),
                    ('Bearer "a' + ("'" * scale) + 'SECRET_TOK2"', "SECRET_TOK2", "[REDACTED_TOKEN]"),
                    (r'"{\"patient_name\":\"a' + ('"' * scale) + r'SECRET_PHI1\"}"', "SECRET_PHI1", "[REDACTED_PHI]"),
                    (r'"{\"phi\":{' + ('"' * scale) + 'SECRET_CONT1}}"', "SECRET_CONT1", "[REDACTED_PHI]"),
                    ('{"phi":{' + ('"' * scale) + 'SECRET_CONT2}}', "SECRET_CONT2", "[REDACTED_PHI]"),
                    ("Bearer a" + (r'\"' * (scale // 2)) + "SECRET_TOK3", "SECRET_TOK3", "[REDACTED_TOKEN]"),
                    ('""""patient_name"":""Alice_PHI4"""', "Alice_PHI4", "[REDACTED_PHI]"),
                    (r'{\"phi\":[' + ('\\' * scale) + 'SECRET_BS]}', "SECRET_BS", "[REDACTED_PHI]"),
                    ((r'\\\"\",' * (scale // 7)) + "x", "", ""),
                    ("Bearer a" + (r'\\\"\"' * (scale // 5)) + "SECRET_REC", "SECRET_REC", "[REDACTED_TOKEN]"),
                    ('{"patient_name":"' + (r'\\\"\",' * (scale // 7)) + 'SECRET_REC"}', "SECRET_REC", "[REDACTED_PHI]"),
                ]
                r24_cases = base_r25 * 12
                r24_payload = b"".join(
                    struct.pack("<I", len(s.encode("utf-8"))) + s.encode("utf-8")
                    for s, _, _ in r24_cases
                )
                r24_log = tmpdir / f"r24_qstress_{scale}.jsonl"
                r24_res = subprocess.run([str(drv_exe), str(r24_log)], input=r24_payload, capture_output=True, timeout=15)
                self.assertEqual(r24_res.returncode, 0, r24_res.stderr.decode("utf-8", errors="replace"))
                r24_out = r24_res.stdout.decode("utf-8").strip()
                r24_tok = [tok for tok in r24_out.split() if tok.startswith("CPU_US=")]
                self.assertEqual(len(r24_tok), 1, f"unexpected driver stdout: {r24_out!r}")
                r24_quote_us[scale] = float(r24_tok[0].split("=", 1)[1])
                r24_lines = r24_log.read_text(encoding="utf-8").splitlines()
                self.assertEqual(len(r24_lines), len(r24_cases), f"cardinality mismatch at scale={scale}")
                for idx, (line, (_, canary, marker)) in enumerate(zip(r24_lines, r24_cases)):
                    decoded_msg = json.loads(line)["msg"]
                    if canary:
                        self.assertNotIn(canary, decoded_msg, f"canary leaked at idx={idx}: {decoded_msg!r}")
                    if marker:
                        self.assertIn(marker, decoded_msg, f"missing marker at idx={idx}: {decoded_msg!r}")
            self.assertLess(r24_quote_us[20000], 2_500_000.0, f"r24 quote CPU too high: {r24_quote_us}")
            self.assertLessEqual(
                r24_quote_us[20000],
                max(r24_quote_us[4000] * 11.0, 25_000.0),
                f"r24 superlinear quote scaling detected: {r24_quote_us}",
            )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
