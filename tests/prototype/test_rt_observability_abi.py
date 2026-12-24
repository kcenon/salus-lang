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
    if opslog::redaction_count(lh) != 3 { return 15; }

    let ah: i32 = audit::open(audit_path);
    if ah < 1 { return 17; }
    if audit::append(ah, "gw", "READ", "Study/1", 1000) != 0 { return 18; }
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
            for leaked in ("Kim", "Min", "Su", "John", "Doe", "Alice", "Mary"):
                self.assertNotIn(leaked, log_text)
            self.assertIn("[REDACTED_PHI], mrn=42", log_text)
            self.assertIn("[REDACTED_PHI] id=7", log_text)
            self.assertIn("[REDACTED_PHI]; ok", log_text)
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
                    "        target_patient: \"P1\", order_version: 1, audit_ts_ms: 1,\n"
                    "    };\n"
                    "}\n",
                    "[E_",
                ),
                (
                    "double_consume.sal",
                    "module neg_move;\nimport salus.audit;\nimport salus.workflow;\n"
                    "fn f(d: audit::DecisionRef) {\n"
                    "    let j1 = workflow::GatewayJob {\n"
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: \"P0\",\n"
                    "        order_version: 1, job_version: 0, state: workflow::GatewayState::PendingReceipt,\n"
                    "        redecide_flagged: false, has_initiation_marker: false,\n"
                    "    };\n"
                    "    let j2 = workflow::GatewayJob {\n"
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: \"P0\",\n"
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
                    "        job_id: \"J1\", study_uid: \"1.2\", patient_id: \"P0\",\n"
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
    match audit::open_raii(audit_path) {
        Err(_) => return 9,
        Ok(opened) => {
            var log = opened;
            let job0 = workflow::GatewayJob {
                job_id: "J-1", study_uid: "1.2.3", patient_id: "PAT-0",
                order_version: 1, job_version: 0,
                state: workflow::GatewayState::PendingReceipt,
                redecide_flagged: false, has_initiation_marker: false,
            };
            match audit::decide(&mut log, "clinician1", "DEC-1", "J-1", 0, "PAT-9", 1, 2000) {
                Err(_) => return 10,
                Ok(dref) => {
                    if dref.decision_id() != "DEC-1" || dref.job_version() != 0 { return 10; }
                    match audit::apply_decision(job0, dref, workflow::GatewayState::Linked) {
                        Err(_) => return 11,
                        Ok(job1) => {
                            if job1.job_version != 1 || job1.patient_id != "PAT-9" {
                                return 11;
                            }
                            if workflow::gateway_state_code(job1.state) != 3 { return 11; }
                            // Stale job_version mismatch must reject apply_decision.
                            let job_stale = workflow::GatewayJob {
                                job_id: "J-1", study_uid: "1.2.3", patient_id: "PAT-9",
                                order_version: 1, job_version: 1,
                                state: workflow::GatewayState::Linked,
                                redecide_flagged: false, has_initiation_marker: false,
                            };
                            match audit::decide(&mut log, "clinician1", "DEC-2", "J-1", 0, "PAT-9", 1, 2001) {
                                Err(_) => return 12,
                                Ok(d_stale) => {
                                    match audit::apply_decision(job_stale, d_stale, workflow::GatewayState::Withdrawn) {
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
            match audit::decide(&mut log, " ", "DEC-3", "J-1", 0, "PAT-9", 1, 2002) {
                Ok(_) => return 13,
                Err(e) => { if e.code != -1 { return 14; } },
            }
        },
    }
    if audit::verify_chain(audit_path) != 0 { return 15; }

    // Emergency path via PendingDecisionRef: permitted for Quarantined, blocked for Linked.
    let q_job = workflow::GatewayJob {
        job_id: "J-2", study_uid: "1.2.4", patient_id: "PAT-0",
        order_version: 1, job_version: 0,
        state: workflow::GatewayState::Quarantined,
        redecide_flagged: false, has_initiation_marker: false,
    };
    match audit::decide_emergency("oncall", "EM-1", "J-2", 0, "PAT-EM", 1, "audit outage", 3000) {
        Err(_) => return 16,
        Ok(pref_ok) => {
            if pref_ok.reason() != "audit outage" { return 16; }
            match audit::apply_emergency_decision(q_job, pref_ok, workflow::GatewayState::Linked) {
                Err(_) => return 17,
                Ok(q_next) => {
                    if q_next.patient_id != "PAT-EM" || q_next.job_version != 1 { return 17; }
                    if workflow::gateway_state_code(q_next.state) != 3 { return 17; }
                    let linked_job = workflow::GatewayJob {
                        job_id: "J-2", study_uid: "1.2.4", patient_id: "PAT-EM",
                        order_version: 1, job_version: 1,
                        state: workflow::GatewayState::Linked,
                        redecide_flagged: false, has_initiation_marker: false,
                    };
                    match audit::decide_emergency("oncall", "EM-2", "J-2", 1, "PAT-EM", 1, "audit outage", 3001) {
                        Err(_) => return 18,
                        Ok(pref_bad) => {
                            match audit::apply_emergency_decision(linked_job, pref_bad, workflow::GatewayState::PendingRegistration) {
                                Ok(_) => return 18,
                                Err(_) => {},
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


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
