#!/usr/bin/env python3
"""Live-linked kcenon static library integration tests for Salus native binaries.

Manifest/resolver tests always run (zero external dependencies).
Live static-link tests run whenever built kcenon archives are present under
.salus-build/kcenon-build or when SALUS_TEST_KCENON_LIVE=1 is set.
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
DEPS_TOOL = ROOT / "tools/kcenon_deps.py"
SANITIZERS_ENABLED = (
    os.environ.get("SALUS_TEST_SANITIZERS", "").strip() == "1"
    or os.environ.get("SALUS_ENABLE_SANITIZERS", "").strip() == "1"
)
KCENON_BUILD_DIR = ROOT / (
    ".salus-build/kcenon-build-asan"
    if SANITIZERS_ENABLED
    else ".salus-build/kcenon-build"
)
SAN_RUNTIME_LIB = BINARY.parent / "libsalus_rt_sanitized.a"


def _use_sanitized_native():
    return SANITIZERS_ENABLED and SAN_RUNTIME_LIB.is_file()


def _rt_lib_path():
    return SAN_RUNTIME_LIB if _use_sanitized_native() else (BINARY.parent / "libsalus_rt.a")


def _salus_build_cmd(*extra_args):
    cmd = [str(BINARY), "build"]
    if _use_sanitized_native():
        cmd.append("--sanitize-native")
    cmd.extend(extra_args)
    return cmd


def live_link_enabled(archive_name):
    if archive_name == "libsalus_rt_kcenon_net.a" and os.environ.get("SALUS_TEST_KCENON_SKIP_NETWORK", "").strip() == "1":
        return False
    if os.environ.get("SALUS_TEST_KCENON_LIVE", "").strip() == "1":
        return True
    return (KCENON_BUILD_DIR / archive_name).is_file()


def _deps_build_cmd(adapter_name):
    cmd = [sys.executable, "-B", str(DEPS_TOOL), "--build", "--cached", "--adapter", adapter_name]
    if SANITIZERS_ENABLED:
        cmd.extend(["--sanitizers", "--build-dir", str(KCENON_BUILD_DIR)])
    return cmd


def _run_env():
    env = os.environ.copy()
    if SANITIZERS_ENABLED:
        # Upstream kcenon static dependencies are built without ASan (`salus_apply_adapter_sanitizers`),
        # so libc++ std::vector crossing that boundary requires disabling container-overflow checks.
        env["ASAN_OPTIONS"] = "detect_leaks=0:detect_container_overflow=0:halt_on_error=1"
        env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    return env


SALUS_KCENON_POOL_PROGRAM = """
module kcenon_pool_live;
import salus.pool;

export fn main() -> i32 {
    let backend: str = pool::backend_name();
    if backend != "kcenon::thread" {
        return 10;
    }

    let bad0: i32 = pool::create(0);
    if bad0 != -1 {
        return 11;
    }

    let h: i32 = pool::create(4);
    if h < 1 {
        return 12;
    }

    let r1: i32 = pool::run_i32(h, pool::prio_high(), 42, 64);
    let r2: i32 = pool::run_i32(h, pool::prio_normal(), 42, 64);
    let r3: i32 = pool::run_i32(h, pool::prio_low(), 99, 32);
    if r1 <= 0 || r1 != r2 || r3 <= 0 || r1 == r3 {
        return 13;
    }

    let q0: i32 = pool::queued_count(h);
    if q0 != 0 {
        return 24;
    }

    let c: i64 = pool::claims(h);
    if c < 3 {
        return 14;
    }

    let peak: i32 = pool::peak_active(h);
    if peak < 1 {
        return 15;
    }

    let rc_cancel: i32 = pool::cancel_pending(h);
    if rc_cancel != 0 {
        return 16;
    }

    let after_close: i32 = pool::run_i32(h, pool::prio_normal(), 1, 1);
    if after_close != -3 {
        return 17;
    }

    let rc_destroy: i32 = pool::destroy(h);
    if rc_destroy != 0 {
        return 18;
    }

    let double_destroy: i32 = pool::destroy(h);
    if double_destroy != -5 {
        return 19;
    }

    // L-b generational ABA check for pool registry
    let h2: i32 = pool::create(2);
    if h2 < 1 || h2 == h {
        return 20;
    }
    if pool::run_i32(h, pool::prio_normal(), 1, 1) != -5 {
        return 21;
    }
    if pool::destroy(h) != -5 {
        return 22;
    }
    if pool::destroy(h2) != 0 {
        return 23;
    }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""

SALUS_KCENON_CONTAINER_PROGRAM = """
module kcenon_container_live;
import salus.framing;

export fn main() -> i32 {
    let backend: str = framing::backend_name();
    if backend != "kcenon::container" {
        return 10;
    }

    let h: i32 = framing::new_buf(128);
    if h < 1 {
        return 11;
    }

    let mllp_len: i32 = framing::mllp_encode(h, "MSH|^~\\\\&|HIS|HOSP|GW|HOSP|2026||ADT^A01|1|P|2.5");
    if mllp_len < 10 {
        return 12;
    }
    if framing::mllp_validate(h) != 0 {
        return 13;
    }
    let decoded: str = framing::mllp_decode(h);
    if decoded != "MSH|^~\\\\&|HIS|HOSP|GW|HOSP|2026||ADT^A01|1|P|2.5" {
        return 14;
    }

    if framing::truncate(h, mllp_len - 1) != 0 {
        return 15;
    }
    if framing::mllp_validate(h) != -3 {
        return 16;
    }

    let pdu_len: i32 = framing::dicom_pdu_encode(h, framing::pdu_p_data_tf(), "DIMSE-C-STORE");
    if pdu_len != 19 {
        return 17;
    }
    if framing::dicom_pdu_type(h) != framing::pdu_p_data_tf() {
        return 18;
    }
    if framing::dicom_pdu_payload_len(h) != 13 {
        return 19;
    }
    if framing::dicom_pdu_payload_str(h) != "DIMSE-C-STORE" {
        return 20;
    }

    let bad_type: i32 = framing::dicom_pdu_encode(h, 99, "bad");
    if bad_type != -1 {
        return 21;
    }

    let tiny: i32 = framing::new_buf(4);
    if tiny < 1 {
        return 22;
    }
    if framing::mllp_encode(tiny, "TOO_LONG") != -2 {
        return 23;
    }
    if framing::free_buf(tiny) != 0 {
        return 24;
    }
    if framing::free_buf(h) != 0 {
        return 25;
    }
    if framing::free_buf(h) != -6 {
        return 26;
    }

    // L-b generational ABA check for container registry
    let h2: i32 = framing::new_buf(64);
    if h2 < 1 || h2 == h || h2 == tiny {
        return 27;
    }
    if framing::mllp_validate(h) != -6 {
        return 28;
    }
    if framing::free_buf(h) != -6 {
        return 29;
    }
    if framing::free_buf(h2) != 0 {
        return 30;
    }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""

SALUS_KCENON_OBS_PROGRAM = """
module kcenon_obs_live;
import salus.audit;
import salus.log as opslog;
import salus.env;
import salus.fs;
import salus.strings;

export fn main() -> i32 {
    let backend: str = audit::backend_name();
    if backend != "kcenon::logger+monitoring" {
        return 10;
    }

    let audit_path: str = env::arg(0);
    let log_path: str = env::arg(1);
    let audit_symlink: str = env::arg(2);
    let audit_hardlink: str = env::arg(3);
    let audit_dot_alias: str = env::arg(4);

    let ah: i32 = audit::open(audit_path);
    if ah < 1 {
        return 11;
    }

    let collide: i32 = opslog::open(audit_path);
    if collide != -3 {
        return 12;
    }
    // N9-L6: symlink, hardlink, and ./ path aliases must trigger CL-10 channel collision
    if opslog::open(audit_symlink) != -3 { return 58; }
    if opslog::open(audit_hardlink) != -3 { return 59; }
    if opslog::open(audit_dot_alias) != -3 { return 60; }
    if audit::open(audit_symlink) != -3 { return 61; }

    let lh: i32 = opslog::open(log_path);
    if lh < 1 {
        return 13;
    }

    if audit::append(ah, "dr_kim", "READ_STUDY", "STUDY-1001", 1700000001) != 0 {
        return 14;
    }
    if audit::append(ah, "dr_kim", "EXPORT_DICOM", "STUDY-1001", 1700000002) != 0 {
        return 15;
    }
    if audit::verify_chain(audit_path) != 0 {
        return 16;
    }

    if opslog::write(lh, opslog::level_info(), "gw", "req PHI:Kim ssn=123-45-6789 rrn=900101-1234567 Bearer secret-jwt-xyz") != 0 {
        return 17;
    }
    if opslog::redaction_count(lh) != 4 {
        return 18;
    }
    // N9-L5: CL-04 redaction also applies to component field and accumulates redaction count
    if opslog::write(lh, opslog::level_info(), "gw PHI:CompLeak 900101-1234567", "clean") != 0 {
        return 62;
    }
    if opslog::redaction_count(lh) != 6 {
        return 63;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI: 900101-1234567 Hong Gildong") != 0 {
        return 64;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=Kim 123-45-6789 Min Su, mrn=42") != 0 {
        return 65;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jane 123-45-6789Smith;") != 0 {
        return 66;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jane 123-45-6789 PID|1||TEST-ID||Example^Person") != 0 {
        return 68;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Sean O'Brien, id=9") != 0 {
        return 69;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\"Jane Smith\\", mrn=43") != 0 {
        return 70;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Alicia Keys', id=10") != 0 {
        return 71;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:Jean D'Éon, id=11") != 0 {
        return 72;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:D'Ángelo, id=12") != 0 {
        return 73;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name= \\" Jane Smith\\", mrn=44") != 0 {
        return 74;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Jean D\\\\'Arc', id=13") != 0 {
        return 75;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'D''Arc', id=14") != 0 {
        return 76;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John \\"Jack\\" Doe, id=15") != 0 {
        return 77;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John 'Jack' Doe, id=16") != 0 {
        return 78;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'''Jane Smith''', id=17") != 0 {
        return 79;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:James' Smith, id=18") != 0 {
        return 80;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\\\\\"Jane Smith\\\\\\", mrn=45") != 0 {
        return 81;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"note\\":\\"PHI:John \\\\\\"Jack\\\\\\" Doe\\"}") != 0 {
        return 82;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:\\"\\"Jane Smith\\"\\", id=1") != 0 { return 83; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:''Jane Smith'', id=2") != 0 { return 84; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"PHI:\\"\\"Jane Smith\\"\\", id=1\\"") != 0 { return 85; }
    if opslog::write(lh, opslog::level_info(), "gw", "'PHI:Sean O'Brien', id=9") != 0 { return 86; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI: \\"Jane Smith") != 0 { return 87; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:John \\"Jack Doe") != 0 { return 88; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:\\"Jane\\" Smith, id=1") != 0 { return 89; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\\\\\"Smith, Jane\\\\\\", mrn=45") != 0 { return 90; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"PHI:John \\"\\"Jack\\"\\" Doe\\"") != 0 { return 91; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:O'Brien, id=1, note='x'") != 0 { return 92; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\"Smith \\"\\"Jack\\"\\", Jane\\", mrn=45") != 0 { return 93; }
    if opslog::write(lh, opslog::level_info(), "gw", "PHI:'Smith ''Jack'', Jane', id=3") != 0 { return 94; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PHI:\\"Smith, Jane\\", id=1\\"") != 0 { return 95; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name=\\"\\"\\"Jack\\"\\" Smith, Jane\\", mrn=45") != 0 { return 96; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PHI:\\"Smith \\"\\"Jack\\"\\", Jane\\", id=1\\"") != 0 { return 97; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"PHI:\\"\\"\\"\\"\\"\\"Jack\\"\\"\\"\\" Smith, Jane\\"\\", id=1\\"") != 0 { return 98; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Loaded PHI:Smith\\" patient_name=\\"Doe, Jane\\"") != 0 { return 99; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Loaded PHI:Smith\\" level=\\"info\\" patient_name=\\"Doe, Jane\\"") != 0 { return 100; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg='Loaded PHI:Smith 3' patient_name='Doe, Jane'") != 0 { return 101; }
    if opslog::write(lh, opslog::level_info(), "gw", "path=\\"C:\\\\patient_name=Alice\\"") != 0 { return 102; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PHI:\\"\\"\\"Jack\\"\\" Smith, Jane\\", id=1\\"") != 0 { return 103; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Bearer tok\\" patient_name=\\"\\"\\"Jack\\"\\" Smith, Jane\\", mrn=45") != 0 { return 104; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PHI:\\"Smith (\\"\\"Jack\\"\\"), Jane\\", id=1\\"") != 0 { return 105; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Bearer tok\\" patient_name=\\"Smith (\\"\\"Jack\\"\\"), Jane\\", mrn=45") != 0 { return 106; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Basic dXNlcjpwYXNz\\" id=\\"ssn=123-45-6789\\" k=\\"rrn=900101-1234567\\" patient_name=\\"\\"\\"Jack\\"\\" Smith, Jane\\", mrn=45") != 0 { return 107; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Bearer \\"abc123\\"\\"") != 0 { return 109; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\"123456789\\"") != 0 { return 110; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Bearer abc\\"def\\"") != 0 { return 111; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Bearer \\"abc123\\"\\" patient_name=\\"Doe, Jane\\"") != 0 { return 112; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\"123456789\\" patient_name=\\"Doe, Jane\\"") != 0 { return 113; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Bearer abc\\"def\\" patient_name=\\"Doe, Jane\\"") != 0 { return 114; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Bearer tok\\" ok patient_name=\\"\\"\\"Jack\\"\\" Smith, Jane\\", mrn=45") != 0 { return 115; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Bearer  abc123\\"") != 0 { return 116; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Basic  dXNlcjpwYXNz\\"") != 0 { return 117; }
    if opslog::write(lh, opslog::level_info(), "gw", "auth=\\"Basic  YWRtaW46cGFzcw==\\"") != 0 { return 118; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn= \\"123456789\\"") != 0 { return 119; }
    if opslog::write(lh, opslog::level_info(), "gw", "rrn= \\"900101-1234567\\"") != 0 { return 120; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok,patient_name=\\"Jane Smith\\"") != 0 { return 121; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok,patient_name=Kim Min Su") != 0 { return 122; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=123456789|patient_name=Kim Min Su") != 0 { return 123; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||TEST-ID||Example^Person\\"") != 0 { return 124; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg='NK1|1|Smith^Jane|SPO' patient_name='Doe, John'") != 0 { return 125; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"hl7\\":\\"PID|1||TEST-ID||Example^Person\\",\\"ok\\":true}") != 0 { return 126; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||\\"TEST-ID\\"||Example^Person\\" ok=1") != 0 { return 127; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer Basic YWRtaW46cGFzcw==") != 0 { return 128; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer\\tBasic\\tYWRtaW46cGFzcw==") != 0 { return 129; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer patient_name=Kim Min Su") != 0 { return 130; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer\\tpatient_name=Kim Min Su") != 0 { return 131; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer PID|1||TEST-ID||Example^Person") != 0 { return 132; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer tok|PID|1||TEST-ID||Example^Person") != 0 { return 133; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||\\"TEST-ID\\" ||Example^Person\\" ok=1") != 0 { return 134; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||MRN1||DOE^JOHN \\"\\"JACK\\"\\" SMITH||19700101|M\\" ok=1") != 0 { return 135; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||MRN1||SMITH \\"\\"JACK\\"\\", JANE||19700101|M\\" ok=1") != 0 { return 136; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||MRN1||SMITH \\"JACK\\", JANE||19700101|M\\" ok=1") != 0 { return 137; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"hl7\\":\\"MSH|1\\\\rPID|1||TEST-ID||Example^Person\\",\\"ok\\":true}") != 0 { return 138; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"ssn='123 45 6789'\\"") != 0 { return 139; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Bearer 'Basic YWRtaW46cGFzcw=='\\"") != 0 { return 140; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"ssn=\\\\\\"123 45 6789\\\\\\"\\"}") != 0 { return 141; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"ssn=\\"\\"123 45 6789\\"\\"\\"") != 0 { return 142; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\"123 45 6789\\"") != 0 { return 143; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\rPID|1||TEST-ID||Example^Person\\",\\"ok\\":true}") != 0 { return 144; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"patient_name=Kim\\\\nNK1|1|Smith^Jane|SPO\\"}") != 0 { return 145; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\npatient_name=Kim Min Su\\"}") != 0 { return 146; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"PHI:John\\\\nPID|1||MRN1||DOE^JOHN\\"}") != 0 { return 147; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"hl7\\":\\"PID|1||TEST-ID||Example^Person\\" , \\"ok\\":true}") != 0 { return 148; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"PID|1||MRN1||SMITH \\"JACK\\" , JANE||19700101|M\\" ok=1") != 0 { return 149; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"{\\\\\\"auth\\\\\\":\\\\\\"Bearer tok\\\\\\\\rPID|1||TEST-ID||Example^Person\\\\\\"}\\"}") != 0 { return 150; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\tPID|1||TEST-ID||Example^Person\\"}") != 0 { return 151; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\r\\\\n\\\\tPID|1||TEST-ID||Example^Person\\"}") != 0 { return 152; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"patient_name=Kim\\\\n\\\\tNK1|1|Smith^Jane|SPO\\"}") != 0 { return 153; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\n\\\\tpatient_name=Kim Min Su\\"}") != 0 { return 154; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"PHI:John\\\\\\\\nPID|1||MRN1||DOE^JOHN\\"}") != 0 { return 155; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"ssn=\\"\\" 123 45 6789\\"\\"\\"") != 0 { return 156; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"ssn=\\"\\" 123456789\\"\\"\\"") != 0 { return 157; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"ssn=\\"\\"\\t123 45 6789\\"\\"\\"") != 0 { return 158; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"{\\\\\\"id\\\\\\":\\\\\\"ssn=\\\\\\\\\\\\\\"123 45 6789\\\\\\\\\\\\\\"\\\\\\"}\\"}") != 0 { return 159; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer Rapid|ok") != 0 { return 160; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok(PID|1||TEST-ID||Example^Person)\\"}") != 0 { return 161; }
    let esc_pad: str = strings::repeat("\\\\r\\\\n", 2000);
    if opslog::write(lh, opslog::level_info(), "gw", f"Bearer {esc_pad}esc_tail_secret") != 0 { return 162; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"ssn=\\\\\\"\\\\\\"123456789\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 163; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"Bearer \\\\\\"\\\\\\"abc123\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 164; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"note\\nssn=\\"\\"123456789\\"\\" ok\\"") != 0 { return 165; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\"123456789\\"\\", id=1") != 0 { return 166; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\"123456789\\"\\"") != 0 { return 167; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\" 123 45 6789\\"\\"") != 0 { return 168; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\"\\t123 45 6789\\"\\"") != 0 { return 169; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=''123456789''") != 0 { return 170; }
    if opslog::write(lh, opslog::level_info(), "gw", "rrn=''900101-1234567''") != 0 { return 171; }
    if opslog::write(lh, opslog::level_info(), "gw", "Bearer ''abc123''") != 0 { return 172; }
    if opslog::write(lh, opslog::level_info(), "gw", "Basic '' YWRtaW46cGFzcw==''") != 0 { return 173; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"Basic \\"\\" YWRtaW46cGFzcw==\\"\\"\\"") != 0 { return 174; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"Basic \\"\\"\\tYWRtaW46cGFzcw==\\"\\"\\"") != 0 { return 175; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"Basic \\"\\" dXNlcjpwYXNz=\\"\\"\\"") != 0 { return 176; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"Bearer \\"\\" YWRtaW46cGFzcw==\\"\\"\\"") != 0 { return 177; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\" 123 45 6789\\"") != 0 { return 178; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\" 123456789\\"") != 0 { return 179; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\"\\t123 45 6789\\"") != 0 { return 180; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"{\\"\\"m\\"\\":\\"\\"ssn=\\\\\\"\\" 123 45 6789\\\\\\"\\"\\"\\"}\\"") != 0 { return 181; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\u000dPID|1||TEST-ID||Example^Person\\"}") != 0 { return 182; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\u000aPID|1||TEST-ID||Example^Person\\"}") != 0 { return 183; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"msg\\":\\"Bearer tok\\\\u0009PID|1||TEST-ID||Example^Person\\"}") != 0 { return 184; }
    let qpad: str = strings::repeat("\\"", 4000);
    if opslog::write(lh, opslog::level_info(), "gw", f"msg=\\"ssn=\\\\\\"{qpad}qrun_secret\\\\\\"\\"") != 0 { return 185; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"PHI:\\\\\\"\\\\\\"Doe, Alice\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 186; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"patient_name=\\\\\\"\\\\\\"Doe, Alice\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 187; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"7,\\\\\\"patientname=\\\\\\"\\\\\\"Doe; Alice\\\\\\"\\\\\\"\\\\\\",ok\\"}") != 0 { return 188; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"PHI:\\\\\\"\\\\\\"Alice Mary Doe\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 189; }
    if opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYXNz=''.") != 0 { return 190; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" Basic \\" dXNlcjpwYXNz=\\".") != 0 { return 191; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Basic \\\\\\" dXNlcjpwYXNz=\\\\\\".\\"}") != 0 { return 192; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"Basic \\\\\\" dXNlcjpwYXNz=\\\\\\"?\\"") != 0 { return 193; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\t 123456789\\"}") != 0 { return 194; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\u0009 123456789\\"}") != 0 { return 195; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Basic \\\\t YWRtaW46cGFzcw==\\"}") != 0 { return 196; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer\\\\tTOKSECRET99\\"}") != 0 { return 197; }
    if opslog::write(lh, opslog::level_info(), "gw", "tube 5\\" ssn=\\" 123456789") != 0 { return 198; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\" 123 45 6789") != 0 { return 199; }
    if opslog::write(lh, opslog::level_info(), "gw", "Basic '' YWRtaW46cGFzcw==") != 0 { return 200; }
    if opslog::write(lh, opslog::level_info(), "gw", "msg=\\"ssn=\\" ok=1 level=\\"info\\"") != 0 { return 201; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=123 45 6789, id=1") != 0 { return 202; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"PHI:\\\\t'Doe, Alice'\\"}") != 0 { return 203; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patientname=\\\\t'Doe; Alice' ok\\"}") != 0 { return 204; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\t' Doe | Alice'\\"}") != 0 { return 205; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"PHI:\\\\t'Doe, Alice', id=1\\"}") != 0 { return 206; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"PHI:\\\\n'Doe, Alice'\\"}") != 0 { return 207; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"PHI:\\\\n ok=1\\"}") != 0 { return 208; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"Doe \\\\\\"\\\\\\"Alice\\\\\\"\\\\\\" Smith\\\\\\"\\"}") != 0 { return 209; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"Doe \\\\\\"\\\\\\"Alice\\\\\\"\\\\\\" Smith\\\\\\" ok=1\\"}") != 0 { return 210; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"PHI:\\\\\\"\\\\\\"Doe \\\\\\"\\\\\\"\\\\\\"\\\\\\"Alice\\\\\\"\\\\\\"\\\\\\"\\\\\\" Smith\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 211; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer \\\\\\"tok\\\\\\"\\\\\\"midsec\\\\\\"\\\\\\"end\\\\\\"\\"}") != 0 { return 212; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer 'tok''midsec''end'\\"}") != 0 { return 213; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"{'m': 'ssn=\\\\\\\\' 123456789\\\\\\\\''}\\"}") != 0 { return 214; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"{'m': 'Basic \\\\\\\\' dXNlcjpwYXNz=\\\\\\\\''}\\"}") != 0 { return 215; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"{'m': 'PHI:\\\\\\\\'Doe, Alice\\\\\\\\''}\\"}") != 0 { return 216; }
    if opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYWE=.") != 0 { return 217; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Basic '' dXNlcjpwYWE=.\\"}") != 0 { return 218; }
    if opslog::write(lh, opslog::level_info(), "gw", "Basic '' dXNlcjpwYWE=., id=1") != 0 { return 219; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\" ratio=.5") != 0 { return 220; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\n 123456789\\"}") != 0 { return 221; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\u000c 123456789\\"}") != 0 { return 222; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer \\\\r TOKSECRET99\\"}") != 0 { return 223; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\n ok=1\\"}") != 0 { return 224; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer \\\\\\"tok\\\\\\\\\\\\\\"midsec\\\\\\\\\\\\\\"end\\\\\\"\\"}") != 0 { return 225; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=\\\\\\"123\\\\\\\\\\\\\\"456789\\\\\\"\\"}") != 0 { return 226; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"rrn=\\\\\\"900101\\\\\\\\\\\\\\"1234567\\\\\\"\\"}") != 0 { return 227; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Basic \\\\\\"dXNl\\\\\\\\\\\\\\"cjpwYXNz\\\\\\"\\"}") != 0 { return 228; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"Doe \\\\\\\\\\\\\\"Al\\\\\\\\\\\\\\", Smith\\\\\\"\\"}") != 0 { return 229; }
    if opslog::write(lh, opslog::level_info(), "gw", "1,\\"PHI:\\"\\"Doe \\"\\"\\"\\"Al\\"\\"\\"\\", Smith\\"\\"\\",7") != 0 { return 230; }
    if opslog::write(lh, opslog::level_info(), "gw", "1,\\"patient_name=\\"\\"Doe \\"\\"\\"\\"Al\\"\\"\\"\\", Smith\\"\\"\\",7") != 0 { return 231; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"Doe \\\\\\"\\\\\\"Al\\\\\\"\\\\\\", Smith\\\\\\"\\"}") != 0 { return 232; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"Doe \\\\\\"\\\\\\"Al\\\\\\"\\\\\\". Jr\\\\\\"\\"}") != 0 { return 233; }
    if opslog::write(lh, opslog::level_info(), "gw", "1,\\"patient_name=\\"\\"Doe \\\\\\"\\"Al\\\\\\"\\", Smith\\"\\"\\",7") != 0 { return 234; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"{\\"\\"m\\"\\":\\"\\"patient_name=\\\\\\"\\"Doe \\\\\\\\\\\\\\"\\"Al\\\\\\\\\\\\\\"\\", Smith\\\\\\"\\"\\"\\"}\\"" ) != 0 { return 235; }
    if opslog::write(lh, opslog::level_info(), "gw", "1,\\"Bearer \\"\\"tok\\\\\\"\\" end\\"\\"\\",7") != 0 { return 236; }
    if opslog::write(lh, opslog::level_info(), "gw", "1,\\"Bearer \\"\\"tok\\"\\"\\"\\"mid\\"\\"\\"\\" end\\"\\"\\",7") != 0 { return 237; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer \\\\\\"tok\\\\\\"\\\\\\"mid\\\\\\"\\\\\\". end\\\\\\"\\"}") != 0 { return 238; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"7,\\\\\\"patientname=\\\\\\"\\\\\\"Doe \\\\\\"\\\\\\"\\\\\\"\\\\\\"Al\\\\\\"\\\\\\"\\\\\\"\\\\\\", Smith\\\\\\"\\\\\\"\\\\\\",ok\\"}") != 0 { return 239; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"PHI:\\"\\"\\"\\"Doe \\"\\"\\"\\"\\"\\"\\"\\"Al\\"\\"\\"\\"\\"\\"\\"\\", Smith\\"\\"\\"\\", id=1\\"") != 0 { return 240; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"ssn='123\\"\\"456789' ok=1\\"") != 0 { return 241; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"rrn='900101\\"\\"1234567' ok=1\\"") != 0 { return 242; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"Bearer 'tok\\"\\"mid\\"\\"end' ok=1\\"") != 0 { return 243; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"patient_name='Doe \\"\\"Al\\"\\", Smith' ok=1\\"") != 0 { return 244; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn='123\\\\\\\\'456789' ok=1\\"}") != 0 { return 245; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"Bearer 'tok\\\\\\\\'midsec\\\\\\\\'end', id=1\\"}") != 0 { return 246; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name='O\\\\\\\\'Brien, Alice', id=1\\"}") != 0 { return 247; }
    if opslog::write(lh, opslog::level_info(), "gw", "{'m': 'ssn=\\"123\\\\\\\\\\"456789\\" ok=1'}") != 0 { return 248; }
    if opslog::write(lh, opslog::level_info(), "gw", "patient_name='Kim\\\\\\\\', id=1") != 0 { return 249; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=\\"\\"\\"BBBB\\"\\"DDDD\\" ok=1") != 0 { return 250; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"PHI:\\\\\\"Jane\\\\\\" Smith, id=1\\"}") != 0 { return 251; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\", Alice\\\\\\"\\"}") != 0 { return 252; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"row\\":\\"\\\\\\"PHI:\\\\\\"\\\\\\", Alice\\\\\\"\\\\\\"\\\\\\"\\"}") != 0 { return 253; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"patient_name=\\"\\", Alice\\"\\"\\"") != 0 { return 254; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"patient_name=\\\\\\"\\\\\\", id=1\\"}") != 0 { return 255; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=123  45 6789, id=1") != 0 { return 256; }
    if opslog::write(lh, opslog::level_info(), "gw", "ssn=123\\t45\\t6789, id=1") != 0 { return 257; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"ssn=123\\\\t45\\\\t6789\\"}") != 0 { return 258; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"patient_name\\":\\"Jane Smith\\",\\"ssn\\":\\"123456789\\"}") != 0 { return 259; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"patient_name\\":\\"Jane \\\\\\"Jack\\\\\\" Doe\\",\\"rrn\\":\\"9001011234567\\",\\"ok\\":1}") != 0 { return 260; }
    if opslog::write(lh, opslog::level_info(), "gw", "{'patient_name': \\"O'Brien, Alice\\", 'ssn': '123456789'}") != 0 { return 261; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"m\\":\\"{\\\\\\"patient_name\\\\\\":\\\\\\"Jane Smith\\\\\\",\\\\\\"ssn\\\\\\":\\\\\\"123456789\\\\\\"}\\"}") != 0 { return 262; }
    if opslog::write(lh, opslog::level_info(), "gw", "\\"{\\"\\"patient_name\\"\\":\\"\\"Jane Smith\\"\\",\\"\\"ssn\\"\\":\\"\\"123456789\\"\\"}\\"") != 0 { return 263; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"patient_name\\":{\\"first\\":\\"Jane\\",\\"last\\":\\"Smith\\"},\\"ok\\":1}") != 0 { return 264; }
    if opslog::write(lh, opslog::level_info(), "gw", "{\\"ssn\\":123456789,\\"ok\\":1}") != 0 { return 265; }
    if audit::append(ah, "gw", "READ", "path=\\"C:\\\\patient_name=Alice\\"", 1700000010) != -1 { return 108; }
    if audit::append(ah, "gw", "READ", "{\\"patient_name\\":\\"Jane Smith\\",\\"ssn\\":\\"123456789\\"}", 1700000011) != -1 { return 266; }
    if audit::append(ah, "gw", "READ", "{\\"ssn\\":123456789}", 1700000012) != -1 { return 267; }
    if audit::append(ah, "gw", "READ", "{\\"m\\":\\"{\\\\\\"patient_name\\\\\\":\\\\\\"Jane Smith\\\\\\"}\\"}", 1700000013) != -1 { return 268; }
    if audit::append(ah, "gw", "READ", "{\\"patient_name\\"                                 :\\"Jane\\"}", 1700000013) != -1 { return 270; }
    if audit::append(ah, "gw", "READ", "{\\"patient\\\\u005fname\\":\\"Jane\\"}", 1700000013) != -1 { return 271; }
    if audit::append(ah, "gw", "READ", "{\\"ok\\":true,\\"status\\":200}", 1700000014) != 0 { return 269; }
    if opslog::redaction_count(lh) != 252 {
        return 67;
    }
    // N8-L5(a,c,d) & N8-L11: empty fields, over-limit fields, hist overflow, and >=1024B paths rejected
    if audit::append(ah, "", "ACT", "RES", 1700000003) != -1 { return 46; }
    if audit::append(ah, "dr", "", "RES", 1700000003) != -1 { return 47; }
    if audit::append(ah, "dr", "ACT", "", 1700000003) != -1 { return 48; }
    let s257: str = strings::repeat("A", 257);
    let s1025: str = strings::repeat("R", 1025);
    if audit::append(ah, s257, "ACT", "RES", 1700000003) != -1 { return 49; }
    if audit::append(ah, "dr", s257, "RES", 1700000003) != -1 { return 50; }
    if audit::append(ah, "dr", "ACT", s1025, 1700000003) != -1 { return 51; }
    if opslog::hist_observe_ms("ovf_lat", 9223372036855) != -1 { return 52; }
    let p_body: str = strings::repeat("p", 1024);
    let p1024: str = f"/{p_body}";
    if audit::open(p1024) != -1 || opslog::open(p1024) != -1 || audit::verify_chain(p1024) != -1 { return 53; }

    if opslog::counter_inc("fhir_requests_total", 3) != 0 {
        return 19;
    }
    if opslog::counter_inc("fhir_requests_total", 2) != 0 {
        return 20;
    }
    if opslog::counter_get("fhir_requests_total") != 5 {
        return 21;
    }
    if opslog::counter_inc("ovf_pos", 9223372036854775807) != 0 {
        return 34;
    }
    if opslog::counter_inc("ovf_pos", 1) != -1 {
        return 35;
    }
    let min64: i64 = -9223372036854775807 - 1;
    if opslog::counter_inc("ovf_neg", min64) != 0 {
        return 36;
    }
    if opslog::counter_inc("ovf_neg", -1) != -1 {
        return 37;
    }
    if opslog::counter_get("") != 0 {
        return 38;
    }
    if opslog::hist_count("") != 0 || opslog::hist_max_ms("") != 0 {
        return 42;
    }

    if opslog::hist_observe_ms("dicom_store_ms", 12) != 0 {
        return 22;
    }
    if opslog::hist_observe_ms("dicom_store_ms", 45) != 0 {
        return 23;
    }
    if opslog::hist_count("dicom_store_ms") != 2 {
        return 24;
    }
    if opslog::hist_max_ms("dicom_store_ms") != 45 {
        return 25;
    }

    if audit::close(ah) != 0 {
        return 26;
    }
    if opslog::close(lh) != 0 {
        return 27;
    }

    // L-b generational ABA checks for both audit and log registries
    let ah2: i32 = audit::open(audit_path);
    let lh2: i32 = opslog::open(log_path);
    if ah2 < 1 || ah2 == ah || lh2 < 1 || lh2 == lh {
        return 28;
    }
    if audit::append(ah, "stale", "ACT", "OBJ", 1700000003) >= 0 {
        return 29;
    }
    if opslog::write(lh, opslog::level_info(), "gw", "stale") >= 0 {
        return 30;
    }
    if audit::close(ah2) != 0 || opslog::close(lh2) != 0 {
        return 31;
    }
    // N6-L2: non-canonical numeric tampering ("0", "+", "1 junk") must fail verify_chain on kcenon backend
    let raw_audit: str = fs::read_text(audit_path, 65536);
    let t_path: str = f"{audit_path}.tamper";
    let _ = fs::write_text(t_path, f"0{raw_audit}");
    if audit::verify_chain(t_path) == 0 { return 39; }
    let _ = fs::write_text(t_path, f"+{raw_audit}");
    if audit::verify_chain(t_path) == 0 { return 40; }
    let _ = fs::write_text(t_path, f"1 junk{text::slice(raw_audit, 1, text::byte_len(raw_audit))}");
    if audit::verify_chain(t_path) == 0 { return 41; }
    // N7-L2: directory path must fail verify_chain; embedded NUL must fail both verify_chain and open
    if audit::verify_chain(fs::dirname(audit_path)) == 0 { return 43; }
    let n_path: str = f"{audit_path}.nul";
    let _ = fs::write_text(n_path, f"{text::trim(raw_audit)}\\u{0000}junk\\n");
    if audit::verify_chain(n_path) == 0 { return 44; }
    if audit::open(n_path) > 0 { return 45; }
    // N8-L11 / N7-L2: overlong (>=4096B) line & 257B actor on disk rejected by both verify_chain and open
    let over_path: str = f"{audit_path}.over";
    let over_body: str = strings::repeat("A", 4100);
    let _ = fs::write_text(over_path, f"{over_body}\\n");
    if audit::verify_chain(over_path) != -4 { return 54; }
    if audit::open(over_path) != -4 { return 55; }
    let big_act_path: str = f"{audit_path}.bigact";
    let _ = fs::write_text(big_act_path, f"1|1000|{s257}|ACT|RES|0000000000000000|0000000000000000\\n");
    if audit::verify_chain(big_act_path) != -4 { return 56; }
    if audit::open(big_act_path) != -4 { return 57; }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""

SALUS_KCENON_DB_PROGRAM = """
module kcenon_db_live;
import salus.db;
import salus.env;

export fn main() -> i32 {
    let backend: str = db::backend_name();
    if backend != "kcenon::database" {
        return 10;
    }

    let db_path: str = env::arg(0);
    let h: i32 = db::open_wal(db_path);
    if h < 1 {
        return 11;
    }

    if db::put(h, "patient:1001", "Kim", 1700000100) != 0 {
        return 12;
    }
    if db::get(h, "patient:1001") != "Kim" {
        return 13;
    }
    if db::count(h) != 1 {
        return 14;
    }

    if db::begin(h) != 0 {
        return 15;
    }
    if db::journal_append(h, "evt-commit-1", "ADT^A01", 1700000101) != 1 {
        return 16;
    }
    if db::journal_append(h, "evt-commit-1", "ADT^A01-dup", 1700000102) != 0 {
        return 17;
    }
    if db::commit(h) != 0 {
        return 18;
    }

    if db::begin(h) != 0 {
        return 19;
    }
    if db::journal_append(h, "evt-rollback-1", "ADT^A08", 1700000103) != 1 {
        return 20;
    }
    if db::rollback(h) != 0 {
        return 21;
    }

    if db::journal_state(h, "evt-commit-1") != db::journal_pending() {
        return 22;
    }
    if db::journal_state(h, "evt-rollback-1") != db::journal_missing() {
        return 23;
    }
    if db::journal_pending_count(h) != 1 {
        return 24;
    }
    if db::journal_mark_done(h, "evt-commit-1") != 0 {
        return 25;
    }
    // N10-L6: missing key journal_mark_done must return SALUS_DB_ERR_NOT_FOUND (-5) matching standalone
    if db::journal_mark_done(h, "evt-does-not-exist") != -5 {
        return 35;
    }
    if db::journal_state(h, "evt-commit-1") != db::journal_done() {
        return 26;
    }
    if db::journal_done_count(h) != 1 {
        return 27;
    }
    if db::close(h) != 0 {
        return 28;
    }

    // L-b generational ABA + multi-handle (8 concurrent) checks for database registry
    let h2: i32 = db::open_wal(db_path);
    if h2 < 1 || h2 == h {
        return 29;
    }
    if db::put(h, "stale", "val", 1700000200) >= 0 {
        return 30;
    }
    let d1: i32 = db::open_wal(db_path);
    let d2: i32 = db::open_wal(db_path);
    let d3: i32 = db::open_wal(db_path);
    let d4: i32 = db::open_wal(db_path);
    let d5: i32 = db::open_wal(db_path);
    let d6: i32 = db::open_wal(db_path);
    let d7: i32 = db::open_wal(db_path);
    if d1 < 1 || d2 < 1 || d3 < 1 || d4 < 1 || d5 < 1 || d6 < 1 || d7 < 1 {
        return 31;
    }
    if db::get(d7, "patient:1001") != "Kim" {
        return 32;
    }
    if db::close(d1) != 0 || db::close(d2) != 0 || db::close(d3) != 0 || db::close(d4) != 0 {
        return 33;
    }
    if db::close(d5) != 0 || db::close(d6) != 0 || db::close(d7) != 0 || db::close(h2) != 0 {
        return 34;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""

SALUS_KCENON_NET_PROGRAM = """
module kcenon_net_live;
import salus.tls;
import salus.http;
import salus.json;

export fn main() -> i32 {
    let backend: str = tls::backend_name();
    if backend != "kcenon::network" {
        return 10;
    }

    let port: i32 = __PORT__;

    let bad_to: i32 = http::request("GET", "127.0.0.1", port, "/fhir/Patient/1", "", "", 0);
    if bad_to != -1 {
        return 11;
    }
    // N8-M1 / N8-L7 / N8-L8: request splitting, timeout cap (>300000ms), and distinct NUL sentinel (-10)
    if http::request("GET", "127.0.0.1", port, "/a HTTP/1.1\\r\\nX-Inj: 1", "", "", 5000) != -1 {
        return 20;
    }
    if http::request("GET\\r\\nX", "127.0.0.1", port, "/fhir/Patient/1", "", "", 5000) != -1 {
        return 21;
    }
    if http::request("GET", "127.0.0.1", port, "/fhir/Patient/1", "text/plain\\r\\nX: 1", "", 5000) != -1 {
        return 22;
    }
    if http::request("GET", "127.0.0.1", port, "/fhir/Patient/1", "", "", 300001) != -1 {
        return 23;
    }
    if http::request("GET", "127.0.0.1", port, "/a\\u{0000}b", "", "", 5000) != -10 {
        return 24;
    }
    // N9-L7(a,b): map timeout to SALUS_NET_ERR_TIMEOUT (-2) and >=4 MiB response to SALUS_NET_ERR_HTTP_PARSE (-9)
    if http::request("GET", "127.0.0.1", port, "/slow", "", "", 50) != -2 {
        return 25;
    }
    if http::request("GET", "127.0.0.1", port, "/huge", "", "", 5000) != -9 {
        return 26;
    }

    let rh: i32 = http::request("GET", "127.0.0.1", port, "/fhir/Patient/1", "application/fhir+json", "", 5000);
    if rh < 1 {
        return 12;
    }
    let st: i32 = http::response_status(rh);
    if st != 200 {
        return 13;
    }
    let body: str = http::response_body(rh);
    if !json::is_valid(body) {
        return 14;
    }
    if http::response_close(rh) != 0 {
        return 15;
    }

    // L-b generational ABA check for HTTP response registry & stale TLS handle check
    let rh2: i32 = http::request("GET", "127.0.0.1", port, "/fhir/Patient/1", "application/fhir+json", "", 5000);
    if rh2 < 1 || rh2 == rh {
        return 16;
    }
    if http::response_status(rh) >= 0 || http::response_close(rh) >= 0 {
        return 17;
    }
    if http::response_close(rh2) != 0 {
        return 18;
    }
    if tls::close(1) >= 0 {
        return 19;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""

SALUS_KCENON_PACS_PROGRAM = """
module kcenon_pacs_live;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let backend: str = dicom::backend_name();
    if backend != "kcenon::pacs+pacs_bridge" {
        return 10;
    }

    let out_path: str = env::arg(0);
    let ds: i32 = dicom::new_dataset();
    if ds < 1 {
        return 11;
    }

    let orm: str = "MSH|^~\\\\&|HIS|HOSP|PACS|HOSP|2026||ORM^O01|1|P|2.5\\nPID|1||MRN-8801||Hong^Gildong\\nOBR|1|ORD-1|ACC-9901|CT_CHEST||||||||||||||||||||CT";
    if dicom::bridge_hl7_orm_to_mwl(orm, ds) != 0 {
        return 12;
    }
    if dicom::get_tag(ds, "00100020") != "MRN-8801" {
        return 13;
    }
    if dicom::get_tag(ds, "00080050") != "ACC-9901" {
        return 14;
    }
    if dicom::get_tag(ds, "00080060") != "CT" {
        return 15;
    }

    if dicom::write_part10(ds, out_path) != 0 {
        return 16;
    }

    let loaded: i32 = dicom::read_part10(out_path);
    if loaded < 1 {
        return 17;
    }
    if dicom::get_tag(loaded, "00100020") != "MRN-8801" {
        return 18;
    }
    if dicom::get_tag(loaded, "00100010") != "Hong^Gildong" {
        return 19;
    }

    if dicom::set_tag(loaded, "0020000D", "UI", "1.2.840.10008.99.8801") != 0 {
        return 27;
    }
    if dicom::set_tag(loaded, "00280301", "CS", "NO") != 0 {
        return 27;
    }
    if dicom::deidentify_ps315(loaded) != 0 {
        return 20;
    }
    if dicom::get_tag(loaded, "00100010") != "ANONYMIZED" {
        return 21;
    }
    if dicom::get_tag(loaded, "00120062") != "YES" {
        return 22;
    }
    let remapped_study: str = dicom::get_tag(loaded, "0020000D");
    if remapped_study == "" || remapped_study == "1.2.840.10008.99.8801" {
        return 28;
    }
    let burn_ds: i32 = dicom::new_dataset();
    if burn_ds < 1 {
        return 29;
    }
    if dicom::set_tag(burn_ds, "00280301", "CS", "YES") != 0 {
        return 30;
    }
    if dicom::deidentify_ps315(burn_ds) == 0 {
        return 31;
    }
    let _fb: i32 = dicom::free_dataset(burn_ds);

    if dicom::free_dataset(loaded) != 0 {
        return 23;
    }
    // M-2 generational ABA check: newly allocated dataset must not alias freed handle
    let aba_ds: i32 = dicom::new_dataset();
    if aba_ds < 1 || aba_ds == loaded {
        return 32;
    }
    if dicom::set_tag(loaded, "00100020", "LO", "STALE") != -6 {
        return 33;
    }
    let xpn_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M9|P|2.5\\rPID|1||P9||DOE^JOHN^Q^JR^DR^MD^L\\rOBR|1||ACC-9|CT";
    if dicom::bridge_hl7_orm_to_mwl(xpn_orm, aba_ds) != 0 {
        return 34;
    }
    if dicom::get_tag(aba_ds, "00100010") != "DOE^JOHN^Q^DR^JR" {
        return 35;
    }
    // L-1 fail-closed checks: escaped separator (\\S\\), PN group separator '=',
    // and literal '^' inside an XPN component under custom MSH-2 ('!') must all be rejected.
    let esc_xpn_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M10|P|2.5\\rPID|1||P10||DOE\\\\S\\\\X^JOHN^Q^JR^DR\\rOBR|1||ACC-10|CT";
    if dicom::bridge_hl7_orm_to_mwl(esc_xpn_orm, aba_ds) == 0 {
        return 41;
    }
    let eq_xpn_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M11|P|2.5\\rPID|1||P11||DOE=X^JOHN\\rOBR|1||ACC-11|CT";
    if dicom::bridge_hl7_orm_to_mwl(eq_xpn_orm, aba_ds) == 0 {
        return 45;
    }
    let custom_sep_caret_orm: str = "MSH|!~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM!O01|M12|P|2.5\\rPID|1||P12||DOE^X!JOHN\\rOBR|1||ACC-12|CT";
    if dicom::bridge_hl7_orm_to_mwl(custom_sep_caret_orm, aba_ds) == 0 {
        return 46;
    }
    // N9-L4: non-ASCII payload under non-UTF-8 MSH-18 fails closed with SALUS_PACS_ERR_CHARSET (-4)
    let latin1_utf8_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M13|P|2.5||||||8859/1\\rPID|1||P13||M\u00fcller^Hans\\rOBR|1||ACC-13|CT";
    if dicom::bridge_hl7_orm_to_mwl(latin1_utf8_orm, aba_ds) != -4 {
        return 48;
    }
    let euckr_utf8_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M14|P|2.5||||||EUC-KR\\rPID|1||P14||\ud64d\uae38\ub3d9^Hong\\rOBR|1||ACC-14|MR";
    if dicom::bridge_hl7_orm_to_mwl(euckr_utf8_orm, aba_ds) != -4 {
        return 49;
    }
    if dicom::free_dataset(aba_ds) != 0 {
        return 36;
    }
    // H-1 regression check: open 8+ concurrent datasets to exercise slots >= 2
    let m0: i32 = dicom::new_dataset();
    let m1: i32 = dicom::new_dataset();
    let m2: i32 = dicom::new_dataset();
    let m3: i32 = dicom::new_dataset();
    let m4: i32 = dicom::new_dataset();
    let m5: i32 = dicom::new_dataset();
    let m6: i32 = dicom::new_dataset();
    let m7: i32 = dicom::new_dataset();
    if m0 < 1 || m1 < 1 || m2 < 1 || m3 < 1 || m4 < 1 || m5 < 1 || m6 < 1 || m7 < 1 {
        return 37;
    }
    if dicom::set_tag(m7, "00100020", "LO", "SLOT7") != 0 || dicom::get_tag(m7, "00100020") != "SLOT7" {
        return 38;
    }
    if dicom::free_dataset(m0) != 0 || dicom::free_dataset(m1) != 0 || dicom::free_dataset(m2) != 0 || dicom::free_dataset(m3) != 0 {
        return 39;
    }
    if dicom::free_dataset(m4) != 0 || dicom::free_dataset(m5) != 0 || dicom::free_dataset(m6) != 0 || dicom::free_dataset(m7) != 0 {
        return 40;
    }
    if dicom::free_dataset(ds) != 0 {
        return 24;
    }

    // Live DIMSE C-ECHO SCP + SCU verification via pacs_system
    let srv: i32 = dicom::echo_scp_start("SALUS_SCP", 11182);
    if srv < 1 {
        return 25;
    }
    let echo_rc: i32 = dicom::c_echo("127.0.0.1", 11182, "SALUS_SCU", "SALUS_SCP", 5000);
    let stop_rc: i32 = dicom::echo_scp_stop(srv);
    if echo_rc != 0 {
        return 26;
    }
    if stop_rc != 0 {
        return 47;
    }
    // L-b generational ABA check for DIMSE SCP server registry
    let srv2: i32 = dicom::echo_scp_start("SALUS_SCP", 11183);
    if srv2 < 1 || srv2 == srv {
        return 42;
    }
    if dicom::echo_scp_stop(srv) >= 0 {
        return 43;
    }
    if dicom::echo_scp_stop(srv2) != 0 {
        return 44;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""


class KcenonLiveLinkTests(unittest.TestCase):
    def test_manifest_tracks_pacs_bridge_and_main_default(self):
        clean_env = os.environ.copy()
        clean_env.pop("SALUS_KCENON_REF", None)
        res = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL)],
            capture_output=True,
            text=True,
            env=clean_env,
            check=True,
        )
        data = json.loads(res.stdout)
        self.assertEqual(data["default_ref"], "main")
        self.assertEqual(data["release_ref"], "main")
        repos = data["repositories"]
        self.assertIn("common_system", repos)
        self.assertIn("thread_system", repos)
        self.assertIn("pacs_bridge", repos)
        self.assertNotIn("dicom_bridge", repos)
        self.assertEqual(repos["pacs_bridge"]["repo"], "https://github.com/kcenon/pacs_bridge.git")
        self.assertEqual(repos["pacs_bridge"]["fallback_ref"], "main")
        for name, info in repos.items():
            self.assertEqual(info["effective_ref"], "main", f"{name} should default to main")

        dev_env = dict(clean_env, SALUS_KCENON_REF="develop")
        dev = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL)],
            capture_output=True,
            text=True,
            env=dev_env,
            check=True,
        )
        dev_data = json.loads(dev.stdout)
        for name, info in dev_data["repositories"].items():
            self.assertEqual(info["effective_ref"], "develop", f"{name} should override to develop via SALUS_KCENON_REF")

        rel = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL), "--release"],
            capture_output=True,
            text=True,
            env=clean_env,
            check=True,
        )
        rel_data = json.loads(rel.stdout)
        for name, info in rel_data["repositories"].items():
            self.assertEqual(info["effective_ref"], "main", f"{name} should resolve to main on --release")

    def test_soup_lockfile_integrity_and_release_resolution(self):
        lock_path = ROOT / "runtime/adapters/kcenon.lock.json"
        eco_path = ROOT / "runtime/adapters/kcenon_ecosystem.json"
        lock = json.loads(lock_path.read_text(encoding="utf-8"))
        eco = json.loads(eco_path.read_text(encoding="utf-8"))

        self.assertEqual(lock.get("schema"), "salus.kcenon.lock.v1")
        self.assertEqual(lock.get("default_ref"), "main")
        self.assertEqual(lock.get("release_ref"), "main")
        self.assertEqual(lock.get("default_ref"), eco.get("default_ref"))
        self.assertEqual(lock.get("release_ref"), eco.get("release_ref"))

        lock_repos = lock.get("repositories", {})
        eco_repos = eco.get("repositories", {})
        self.assertEqual(len(eco_repos), 9)
        self.assertEqual(set(lock_repos.keys()), set(eco_repos.keys()))

        hex40 = re.compile(r"[0-9a-f]{40}")
        hex64 = re.compile(r"[0-9a-f]{64}")
        url_re = re.compile(r"https://github\.com/kcenon/[A-Za-z0-9_.-]+\.git")

        for name, eco_entry in eco_repos.items():
            lock_entry = lock_repos[name]
            self.assertEqual(lock_entry.get("repo"), eco_entry.get("repo"), f"{name} URL mismatch")
            self.assertRegex(lock_entry.get("repo", ""), url_re, f"{name} invalid repo URL")
            self.assertEqual(lock_entry.get("ref"), "main", f"{name} expected ref 'main'")
            self.assertRegex(lock_entry.get("commit_sha", ""), hex40, f"{name} invalid commit_sha")
            self.assertRegex(lock_entry.get("tree_sha", ""), hex40, f"{name} invalid tree_sha")
            self.assertRegex(lock_entry.get("tree_sha256", ""), hex64, f"{name} invalid tree_sha256")

        clean_env = os.environ.copy()
        clean_env.pop("SALUS_KCENON_REF", None)
        rel = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL), "--release"],
            capture_output=True,
            text=True,
            env=clean_env,
            check=True,
        )
        rel_data = json.loads(rel.stdout)
        rel_repos = rel_data.get("repositories", {})
        self.assertEqual(len(rel_repos), 9)
        self.assertEqual(set(rel_repos.keys()), set(eco_repos.keys()))
        for name, info in rel_repos.items():
            self.assertEqual(info.get("effective_ref"), "main", f"{name} did not resolve to main on --release")

    def test_kcenon_thread_pool_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("pool"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 2)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pool_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_pool_bin"
            src.write_text(SALUS_KCENON_POOL_PROGRAM, encoding="utf-8")

            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon::thread binary failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::thread assertions did not complete:\n{run.stdout}\n{run.stderr}")

    def test_kcenon_thread_pool_abi_priority_aging_backpressure_and_ordered(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        import shutil
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        build_res = subprocess.run(
            _deps_build_cmd("pool"),
            capture_output=True, text=True, check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        rt_lib = _rt_lib_path()
        cpp_harness = r"""
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
};
static int32_t gate_cb(void* raw) {
    auto* g = static_cast<Gate*>(raw);
    std::unique_lock<std::mutex> lock(g->mu);
    g->entered = true;
    g->cv.notify_all();
    g->cv.wait(lock, [&] { return g->release; });
    return 1;
}
struct Log {
    std::mutex mu;
    std::vector<int32_t> seen;
};
struct Item { Log* log; int32_t tag; std::atomic<int>* ran = nullptr; };
static int32_t rec_cb(void* raw) {
    auto* it = static_cast<Item*>(raw);
    if (it->ran) it->ran->fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(it->log->mu);
    it->log->seen.push_back(it->tag);
    return it->tag;
}
static int32_t throw_cb(void*) { throw std::runtime_error("boom"); }
static int32_t claim_cb(void* raw, uint32_t w, uint64_t ord) {
    auto* flag = static_cast<std::atomic<int32_t>*>(raw);
    if (w != 0 || ord == 0) flag->fetch_add(1, std::memory_order_relaxed);
    return 77;
}
int main() {
    if (std::strcmp(salus_rt_pool_backend_name(), "kcenon::thread") != 0) return 1;
    int32_t p = salus_rt_pool_create(1);
    if (p < 1) return 2;
    {
        Gate g; int64_t gj = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, gate_cb, &g, &gj) != SALUS_RT_OK) return 3;
        { std::unique_lock<std::mutex> l(g.mu); if (!g.cv.wait_for(l, std::chrono::seconds(5), [&]{ return g.entered; })) return 4; }
        Log log; Item lo{&log, 3}, med{&log, 2}, hi{&log, 1};
        int64_t jl = 0, jm = 0, jh = 0, jt = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, rec_cb, &lo, &jl) != SALUS_RT_OK) return 5;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, rec_cb, &med, &jm) != SALUS_RT_OK) return 6;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, rec_cb, &hi, &jh) != SALUS_RT_OK) return 7;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, throw_cb, nullptr, &jt) != SALUS_RT_OK) return 8;
        if (salus_rt_pool_queued_count(p) != 4) return 9;
        { std::lock_guard<std::mutex> l(g.mu); g.release = true; g.cv.notify_all(); }
        int32_t out = 0;
        if (salus_rt_pool_wait(p, gj, &out) != SALUS_RT_OK) return 10;
        if (salus_rt_pool_wait(p, jh, &out) != SALUS_RT_OK) return 11;
        if (salus_rt_pool_wait(p, jm, &out) != SALUS_RT_OK) return 12;
        if (salus_rt_pool_wait(p, jl, &out) != SALUS_RT_OK) return 13;
        if (salus_rt_pool_wait(p, jt, &out) != SALUS_RT_ERR_PANIC) return 14;
        if (log.seen.size() != 3 || log.seen[0] != 1 || log.seen[1] != 2 || log.seen[2] != 3) return 15;
    }
    // Aging fairness + bounded queue (256) + cancel_job
    {
        Gate g; int64_t gj = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, gate_cb, &g, &gj) != SALUS_RT_OK) return 16;
        { std::unique_lock<std::mutex> l(g.mu); if (!g.cv.wait_for(l, std::chrono::seconds(5), [&]{ return g.entered; })) return 17; }
        Log log; std::atomic<int> cancelled_ran{0};
        Item victim{&log, 888, &cancelled_ran}, lo{&log, 999};
        int64_t j_lo = 0, j_v = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, rec_cb, &lo, &j_lo) != SALUS_RT_OK) return 18;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, rec_cb, &victim, &j_v) != SALUS_RT_OK) return 19;
        std::vector<Item> hi(254, Item{&log, 1});
        std::vector<int64_t> hids(254, 0);
        for (size_t i = 0; i < 254; ++i) {
            if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, rec_cb, &hi[i], &hids[i]) != SALUS_RT_OK) return 20;
        }
        if (salus_rt_pool_queued_count(p) != 256) return 21;
        int64_t extra = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, rec_cb, &hi[0], &extra) != SALUS_RT_ERR_FULL) return 22;
        if (salus_rt_pool_cancel_job(p, j_v) != SALUS_RT_OK) return 23;
        if (salus_rt_pool_queued_count(p) != 255) return 24;
        { std::lock_guard<std::mutex> l(g.mu); g.release = true; g.cv.notify_all(); }
        int32_t out = 0;
        if (salus_rt_pool_wait(p, gj, &out) != SALUS_RT_OK) return 25;
        if (salus_rt_pool_wait(p, j_lo, &out) != SALUS_RT_OK) return 26;
        if (salus_rt_pool_wait(p, j_v, &out) != SALUS_RT_ERR_NOT_FOUND) return 27;
        for (int64_t id : hids) if (salus_rt_pool_wait(p, id, &out) != SALUS_RT_OK) return 28;
        if (cancelled_ran.load() != 0) return 29;
        size_t lo_pos = log.seen.size();
        for (size_t i = 0; i < log.seen.size(); ++i) if (log.seen[i] == 999) { lo_pos = i; break; }
        if (lo_pos >= 20) return 30;
    }
    if (salus_rt_pool_destroy(p) != SALUS_RT_OK) return 31;

    const int32_t ord_prios[] = {SALUS_RT_PRIO_LOW, SALUS_RT_PRIO_HIGH};
    const int32_t ord_cnts[] = {2};
    int32_t op = salus_rt_pool_create_ordered(1, ord_prios, ord_cnts);
    if (op < 1) return 32;
    int64_t jbad = 0;
    if (salus_rt_pool_submit(op, SALUS_RT_PRIO_NORMAL, rec_cb, nullptr, &jbad) != SALUS_RT_ERR_INVALID) return 33;
    std::atomic<int32_t> bad_claim{0};
    int64_t jc = 0; int32_t out = 0;
    if (salus_rt_pool_submit_with_claim(op, SALUS_RT_PRIO_LOW, claim_cb, &bad_claim, &jc) != SALUS_RT_OK) return 34;
    if (salus_rt_pool_wait(op, jc, &out) != SALUS_RT_OK || out != 77 || bad_claim.load() != 0) return 35;
    if (salus_rt_pool_destroy(op) != SALUS_RT_OK) return 36;

    // Deterministic completed-job retention + blocked running-job cancellation without stop(true) deadlock.
    {
        int32_t ph3 = salus_rt_pool_create(1);
        if (ph3 < 1) return 37;
        Log dlog;
        Item it_done{&dlog, 42}, it_bar{&dlog, 334};
        int64_t j_done = 0, j_bar = 0;
        if (salus_rt_pool_submit(ph3, SALUS_RT_PRIO_NORMAL, rec_cb, &it_done, &j_done) != SALUS_RT_OK) return 38;
        if (salus_rt_pool_submit(ph3, SALUS_RT_PRIO_NORMAL, rec_cb, &it_bar, &j_bar) != SALUS_RT_OK) return 39;
        if (salus_rt_pool_wait(ph3, j_bar, &out) != SALUS_RT_OK || out != 334) return 40;
        if (salus_rt_pool_cancel_pending(ph3) != SALUS_RT_OK) return 41;
        if (salus_rt_pool_wait(ph3, j_done, &out) != SALUS_RT_OK || out != 42) return 42;
        if (salus_rt_pool_destroy(ph3) != SALUS_RT_OK) return 43;

        int32_t ph2 = salus_rt_pool_create(1);
        if (ph2 < 1) return 44;
        Gate g;
        int64_t j_run = 0, j_q = 0;
        if (salus_rt_pool_submit(ph2, SALUS_RT_PRIO_NORMAL, gate_cb, &g, &j_run) != SALUS_RT_OK) return 45;
        {
            std::unique_lock<std::mutex> l(g.mu);
            if (!g.cv.wait_for(l, std::chrono::seconds(5), [&] { return g.entered; })) return 46;
        }
        Log qlog;
        std::atomic<int> queued_ran{0};
        Item it_q{&qlog, 99, &queued_ran};
        if (salus_rt_pool_submit(ph2, SALUS_RT_PRIO_NORMAL, rec_cb, &it_q, &j_q) != SALUS_RT_OK) return 47;
        // Must return promptly while gate_cb is still blocked rather than calling stop(true).
        if (salus_rt_pool_cancel_pending(ph2) != SALUS_RT_OK) return 48;
        {
            std::lock_guard<std::mutex> l(g.mu);
            g.release = true;
            g.cv.notify_all();
        }
        if (salus_rt_pool_wait(ph2, j_run, &out) != SALUS_RT_OK || out != 1) return 49;
        if (salus_rt_pool_wait(ph2, j_q, &out) == SALUS_RT_OK) return 50;
        if (queued_ran.load() != 0) return 51;
        if (salus_rt_pool_destroy(ph2) != SALUS_RT_OK) return 52;

        // Post-dequeue / pre-callback cancel_pending must never suppress an already-claimed job.
        for (int round = 0; round < 64; ++round) {
            int32_t ph4 = salus_rt_pool_create(1);
            if (ph4 < 1) return 53;
            Log c_log;
            Item c_item{&c_log, 42};
            int64_t j1 = 0;
            if (salus_rt_pool_submit(ph4, SALUS_RT_PRIO_NORMAL, rec_cb, &c_item, &j1) != SALUS_RT_OK) return 54;
            while (salus_rt_pool_claims(ph4) == 0 || salus_rt_pool_queued_count(ph4) != 0) {}
            if (salus_rt_pool_cancel_pending(ph4) != SALUS_RT_OK) return 55;
            if (salus_rt_pool_wait(ph4, j1, &out) != SALUS_RT_OK || out != 42) return 56;
            if (salus_rt_pool_destroy(ph4) != SALUS_RT_OK) return 57;
        }
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pool_abi_") as tmp:
            tmp_path = Path(tmp)
            harness_cpp = tmp_path / "harness.cpp"
            harness_bin = tmp_path / "harness"
            harness_cpp.write_text(cpp_harness, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, f"kcenon pool ABI compile failed:\n{comp.stderr}")
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon pool ABI harness failed rc={run.returncode}:\n{run.stderr}")

            # Also verify CpuJobPool (spawn_parallel) delegates through kcenon::thread_system via --backend kcenon.
            sal_src = tmp_path / "spawn_par.sal"
            sal_bin = tmp_path / "spawn_par_bin"
            sal_src.write_text(
                "module spawn_par_kcenon;\n"
                "import salus.pool;\n"
                "fn work(x: i32) -> i32 { x * 3 + 1 }\n"
                "async fn main() {\n"
                '    io::println(pool::backend_name());\n'
                "    task::scope(async |s| {\n"
                "        s.spawn_parallel(work(1), task::Priority::Low);\n"
                "        s.spawn_parallel(work(2), task::Priority::High);\n"
                "        let a = s.join_next().await;\n"
                "        let b = s.join_next().await;\n"
                '        io::println(f"{a} {b}");\n'
                "    }).await;\n"
                "}\n",
                encoding="utf-8",
            )
            b_cmd = _salus_build_cmd(
                "--backend", "kcenon",
                "--kcenon-prefix", str(KCENON_BUILD_DIR),
                "--kcenon-adapter", "pool",
            )
            if SANITIZERS_ENABLED and not _use_sanitized_native():
                b_cmd.extend(["--link-arg", "-fsanitize=address,undefined"])
            b_cmd.extend(["-o", str(sal_bin), str(sal_src)])
            b_res = subprocess.run(b_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(b_res.returncode, 0, b_res.stderr)
            r_res = subprocess.run([str(sal_bin), "--job-worker-order", "Low,High", "--job-stats"],
                                   capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual(r_res.returncode, 0, r_res.stderr)
            self.assertEqual(r_res.stdout, "kcenon::thread\n4 7\n")
            self.assertIn("job-pool workers=1 dispatched=2", r_res.stderr)

    def test_kcenon_pool_double_panic_no_self_join(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        pooled_bomb = (
            "module pooledbomb;\n"
            "struct Bomb { ~Bomb() { assert(false); } }\n"
            "fn explode(ok: bool) -> i32 { let guard = Bomb {}; assert(ok); 0 }\n"
            "fn spin(n: i32) -> i32 { var i: i32 = 0; while i < 50000 { i += 1; } i / n }\n"
            "fn bomb(ok: bool) -> i32 { explode(ok) }\n"
            "async fn main() {\n"
            '    io::println("start");\n'
            "    task::scope(async |s| {\n"
            "        s.spawn_parallel(spin(1));\n"
            "        s.spawn_parallel(bomb(false));\n"
            "        s.spawn_parallel(spin(0));\n"
            "    }).await;\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pooled_bomb_") as tmp:
            sal_src = Path(tmp) / "pooled_bomb.sal"
            sal_bin = Path(tmp) / "pooled_bomb_bin"
            sal_src.write_text(pooled_bomb, encoding="utf-8")
            b_cmd = _salus_build_cmd(
                "--backend", "kcenon",
                "--kcenon-prefix", str(KCENON_BUILD_DIR),
                "--kcenon-adapter", "pool",
            )
            if SANITIZERS_ENABLED and not _use_sanitized_native():
                b_cmd.extend(["--link-arg", "-fsanitize=address,undefined"])
            b_cmd.extend(["-o", str(sal_bin), str(sal_src)])
            b_res = subprocess.run(b_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(b_res.returncode, 0, b_res.stderr)
            for args in (["--job-workers", "1"], ["--job-workers", "2"], ["--job-worker-order", "Normal"]):
                with self.subTest(args=args):
                    run = subprocess.run([str(sal_bin), *args], capture_output=True, text=True, timeout=15, env=_run_env())
                    self.assertEqual(run.returncode, 1, f"rc={run.returncode} stderr={run.stderr}")
                    self.assertIn("double panic while unwinding", run.stderr)

    def test_kcenon_pool_self_destroy_and_concurrent_lookup_destroy(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        import shutil
        cxx = next(
            (shutil.which(cand) for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++")
             if cand and shutil.which(cand)),
            None,
        )
        if not cxx:
            self.skipTest("no C++ compiler found")

        build_res = subprocess.run(
            _deps_build_cmd("pool"),
            capture_output=True, text=True, check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        rt_lib = _rt_lib_path()
        cpp_harness = r"""
#include "salus_rt_pool.h"
#include <atomic>
#include <cstdint>
#include <thread>

struct SelfCtx {
    std::atomic<int32_t> pool{0};
    std::atomic<int32_t> self_rc{999};
};

static int32_t self_destroy_cb(void* raw) {
    auto* ctx = static_cast<SelfCtx*>(raw);
    const int32_t h = ctx->pool.load(std::memory_order_acquire);
    ctx->self_rc.store(salus_rt_pool_destroy(h), std::memory_order_release);
    return 11;
}

static int32_t ok_cb(void*) {
    return 29;
}

struct SpinCtx {
    std::atomic<int32_t> pool{0};
    std::atomic<int32_t> ok_lookups{0};
    std::atomic<bool> saw_not_found{false};
    std::atomic<bool> callback_done{false};
};

static int32_t spin_lookup_cb(void* raw) {
    auto* ctx = static_cast<SpinCtx*>(raw);
    const int32_t h = ctx->pool.load(std::memory_order_acquire);
    while (true) {
        const int32_t q = salus_rt_pool_queued_count(h);
        const int64_t c = salus_rt_pool_claims(h);
        if (q == SALUS_RT_ERR_NOT_FOUND || c == SALUS_RT_ERR_NOT_FOUND) {
            ctx->saw_not_found.store(true, std::memory_order_release);
            break;
        }
        if (q >= 0 && c >= 0) {
            ctx->ok_lookups.fetch_add(1, std::memory_order_acq_rel);
        }
        std::this_thread::yield();
    }
    ctx->callback_done.store(true, std::memory_order_release);
    return 0;
}

int main() {
    SelfCtx sctx;
    int32_t h = salus_rt_pool_create(2);
    if (h < 1) return 1;
    sctx.pool.store(h, std::memory_order_release);
    int64_t j1 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, self_destroy_cb, &sctx, &j1) != SALUS_RT_OK) return 2;
    int32_t out = 0;
    if (salus_rt_pool_wait(h, j1, &out) != SALUS_RT_OK || out != 11) return 3;
    if (sctx.self_rc.load(std::memory_order_acquire) != SALUS_RT_ERR_INVALID) return 4;
    int64_t j2 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, ok_cb, nullptr, &j2) != SALUS_RT_OK) return 5;
    if (salus_rt_pool_wait(h, j2, &out) != SALUS_RT_OK || out != 29) return 6;
    if (salus_rt_pool_destroy(h) != SALUS_RT_OK) return 7;

    for (int round = 0; round < 50; ++round) {
        SpinCtx rctx;
        int32_t rh = salus_rt_pool_create(2);
        if (rh < 1) return 10 + round;
        rctx.pool.store(rh, std::memory_order_release);
        int64_t rj = 0;
        if (salus_rt_pool_submit(rh, SALUS_RT_PRIO_NORMAL, spin_lookup_cb, &rctx, &rj) != SALUS_RT_OK) return 70;
        while (rctx.ok_lookups.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }
        if (salus_rt_pool_destroy(rh) != SALUS_RT_OK) return 71;
        if (rctx.ok_lookups.load(std::memory_order_acquire) < 1) return 72;
        if (!rctx.saw_not_found.load(std::memory_order_acquire)) return 73;
        if (!rctx.callback_done.load(std::memory_order_acquire)) return 74;
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pool_self_destroy_") as tmp:
            tmp_path = Path(tmp)
            harness_cpp = tmp_path / "harness.cpp"
            harness_bin = tmp_path / "harness"
            harness_cpp.write_text(cpp_harness, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, f"kcenon pool self-destroy compile failed:\n{comp.stderr}")
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon pool self-destroy harness failed rc={run.returncode}:\n{run.stderr}")

    def test_kcenon_container_framing_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_container.a"):
            self.skipTest("kcenon container static library not built (run tools/kcenon_deps.py --fetch --build --adapter container)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("container"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 2)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_container_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_container_bin"
            src.write_text(SALUS_KCENON_CONTAINER_PROGRAM, encoding="utf-8")

            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon::container binary failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::container assertions did not complete:\n{run.stdout}\n{run.stderr}")

    def test_kcenon_observability_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_observability.a"):
            self.skipTest("kcenon observability static library not built (run tools/kcenon_deps.py --fetch --build --adapter observability)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("observability"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 4)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_obs_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_obs_bin"
            audit_file = Path(tmp) / "audit.log"
            ops_file = Path(tmp) / "ops.log"
            audit_file.touch()
            audit_symlink = Path(tmp) / "audit_symlink.log"
            audit_hardlink = Path(tmp) / "audit_hardlink.log"
            os.symlink(audit_file, audit_symlink)
            os.link(audit_file, audit_hardlink)
            audit_dot_alias = f"{tmp}/./audit.log"
            src.write_text(SALUS_KCENON_OBS_PROGRAM, encoding="utf-8")

            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run(
                [str(exe), str(audit_file), str(ops_file), str(audit_symlink), str(audit_hardlink), audit_dot_alias],
                capture_output=True, text=True, timeout=15, env=_run_env(),
            )
            self.assertEqual(run.returncode, 0, f"kcenon::logger+monitoring binary failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::observability assertions did not complete:\n{run.stdout}\n{run.stderr}")

            ops_text = ops_file.read_text(encoding="utf-8")
            self.assertIn("[REDACTED_PHI]", ops_text)
            self.assertIn("[REDACTED_SSN]", ops_text)
            self.assertIn("[REDACTED_RRN]", ops_text)
            self.assertIn("[REDACTED_TOKEN]", ops_text)
            self.assertNotIn("123-45-6789", ops_text)
            self.assertNotIn("900101-1234567", ops_text)
            self.assertNotIn("secret-jwt-xyz", ops_text)
            self.assertNotIn("CompLeak", ops_text)
            for leaked in ("Kim", "Hong", "Gildong", "Min", "Su", "Jane", "Smith", "TEST-ID",
                           "Example", "Person", "Sean", "Brien",
                           "Alicia", "Keys", "Jean", "Éon", "Ángelo", "John", "Arc", "Jack", "Doe", "James",
                           "MRN1", "DOE", "JOHN", "JACK", "SMITH", "JANE", "19700101", "45 6789",
                           "Alice", "tok", "dXNlcjpwYXNz", "YWRtaW46cGFzcw", "abc123", "123456789", "def",
                           "Rapid", "esc_tail_secret", "qrun_secret", "TOKSECRET99",
                           "dXNlcjpwYWE", "midsec", "900101", "dXNl", "cjpwYXNz", ", Smith", "Jr",
                           "BBBB", "DDDD", "45\\t6789", "last"):
                self.assertNotIn(leaked, ops_text)
            self.assertNotIn('Al\\"', ops_text)
            self.assertNotIn('Al""', ops_text)
            self.assertIn("[REDACTED_PHI] [REDACTED_SSN], mrn=42", ops_text)
            self.assertIn("[REDACTED_PHI] [REDACTED_SSN] [REDACTED_PHI]", ops_text)
            self.assertIn("[REDACTED_PHI], id=9", ops_text)
            self.assertIn("[REDACTED_PHI], id=10", ops_text)
            self.assertIn("[REDACTED_PHI], id=11", ops_text)
            self.assertIn("[REDACTED_PHI], id=12", ops_text)
            self.assertIn("[REDACTED_PHI], mrn=43", ops_text)
            self.assertIn("[REDACTED_PHI], mrn=44", ops_text)
            self.assertIn("[REDACTED_PHI], id=13", ops_text)
            self.assertIn("[REDACTED_PHI], id=14", ops_text)
            self.assertIn("[REDACTED_PHI], id=15", ops_text)
            self.assertIn("[REDACTED_PHI], id=16", ops_text)
            self.assertIn("[REDACTED_PHI], id=17", ops_text)
            self.assertIn("[REDACTED_PHI], id=18", ops_text)
            self.assertIn("[REDACTED_PHI], mrn=45", ops_text)
            self.assertIn('{"note":"[REDACTED_PHI]"}', ops_text)
            self.assertIn("[gw] [REDACTED_PHI], id=1\n", ops_text)
            self.assertIn("[gw] [REDACTED_PHI], id=2\n", ops_text)
            self.assertIn('[gw] "[REDACTED_PHI], id=1"\n', ops_text)
            self.assertIn("[gw] '[REDACTED_PHI]', id=9\n", ops_text)
            self.assertIn('"[REDACTED_PHI]"', ops_text)
            self.assertIn("[gw] [REDACTED_PHI], id=1, note='x'\n", ops_text)
            self.assertIn("[gw] [REDACTED_PHI], id=3\n", ops_text)
            self.assertIn('[gw] msg="[REDACTED_PHI], id=1"\n', ops_text)
            self.assertIn('[gw] path="C:\\[REDACTED_PHI]"\n', ops_text)
            self.assertIn('[gw] auth="Bearer [REDACTED_TOKEN]" [REDACTED_PHI], mrn=45\n', ops_text)
            self.assertEqual(ops_text.count('[gw] auth="Bearer [REDACTED_TOKEN]" [REDACTED_PHI], mrn=45\n'), 2)
            self.assertIn('[gw] auth="Basic [REDACTED_TOKEN]" id="ssn=[REDACTED_SSN]" k="[REDACTED_RRN]" [REDACTED_PHI], mrn=45\n', ops_text)
            self.assertEqual(ops_text.count('[gw] msg="Bearer [REDACTED_TOKEN]"\n'), 2)
            self.assertEqual(ops_text.count('[gw] tube 5" ssn=[REDACTED_SSN]"\n'), 5)
            self.assertEqual(ops_text.count('[gw] msg="Bearer [REDACTED_TOKEN]" [REDACTED_PHI]\n'), 2)
            self.assertIn('[gw] tube 5" ssn=[REDACTED_SSN]" [REDACTED_PHI]\n', ops_text)
            self.assertIn('[gw] auth="Bearer [REDACTED_TOKEN]" ok [REDACTED_PHI], mrn=45\n', ops_text)
            self.assertIn('[gw] auth="Bearer [REDACTED_TOKEN]"\n', ops_text)
            self.assertEqual(ops_text.count('[gw] auth="Basic [REDACTED_TOKEN]"\n'), 2)
            self.assertIn('[gw] ssn=[REDACTED_SSN]\n', ops_text)
            self.assertIn('[gw] [REDACTED_RRN]\n', ops_text)
            self.assertEqual(ops_text.count('[gw] Bearer [REDACTED_TOKEN],[REDACTED_PHI]\n'), 2)
            self.assertIn('[gw] ssn=[REDACTED_SSN]|[REDACTED_PHI]\n', ops_text)
            self.assertIn('[gw] msg="[REDACTED_PHI]"\n', ops_text)
            self.assertIn("[gw] msg='[REDACTED_PHI]' [REDACTED_PHI]\n", ops_text)
            self.assertIn('[gw] {"hl7":"[REDACTED_PHI]","ok":true}\n', ops_text)
            self.assertEqual(ops_text.count('[gw] msg="[REDACTED_PHI]" ok=1\n'), 6)
            self.assertEqual(ops_text.count('[gw] Bearer [REDACTED_TOKEN]Basic [REDACTED_TOKEN]\n'), 2)
            self.assertEqual(ops_text.count('[gw] Bearer [REDACTED_TOKEN][REDACTED_PHI]\n'), 3)
            self.assertIn('[gw] Bearer [REDACTED_TOKEN]|[REDACTED_PHI]\n', ops_text)
            self.assertIn(r'[gw] {"hl7":"MSH|1\r[REDACTED_PHI]","ok":true}' + "\n", ops_text)
            self.assertIn('[gw] msg="ssn=[REDACTED_SSN]"\n', ops_text)
            self.assertIn('[gw] msg="Bearer [REDACTED_TOKEN]Basic [REDACTED_TOKEN]"\n', ops_text)
            self.assertIn('[gw] {"msg":"ssn=[REDACTED_SSN]"}\n', ops_text)
            self.assertEqual(ops_text.count('[gw] "ssn=[REDACTED_SSN]"\n'), 4)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\r[REDACTED_PHI]","ok":true}' + "\n", ops_text)
            self.assertEqual(ops_text.count(r'[gw] {"msg":"[REDACTED_PHI]\n[REDACTED_PHI]"}' + "\n"), 2)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\n[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn('[gw] {"hl7":"[REDACTED_PHI]" , "ok":true}\n', ops_text)
            self.assertIn(r'[gw] {"msg":"{\"auth\":\"Bearer [REDACTED_TOKEN]\\r[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\t[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\r\n\t[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"[REDACTED_PHI]\n\t[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\n\t[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"[REDACTED_PHI]\\n[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"{\"id\":\"ssn=[REDACTED_SSN]\"}"}' + "\n", ops_text)
            self.assertIn('[gw] Bearer [REDACTED_TOKEN]|ok\n', ops_text)
            self.assertIn('[gw] {"msg":"Bearer [REDACTED_TOKEN][REDACTED_PHI]"}\n', ops_text)
            self.assertIn('[gw] Bearer [REDACTED_TOKEN]\n', ops_text)
            self.assertIn(r'[gw] {"row":"\"ssn=[REDACTED_SSN]\""}' + "\n", ops_text)
            self.assertIn(r'[gw] {"row":"\"Bearer [REDACTED_TOKEN]\""}' + "\n", ops_text)
            self.assertIn(r'[gw] "note\nssn=[REDACTED_SSN] ok"' + "\n", ops_text)
            self.assertIn('[gw] ssn=[REDACTED_SSN], id=1\n', ops_text)
            self.assertEqual(ops_text.count('[gw] ssn=[REDACTED_SSN]\n'), 6)
            self.assertIn('[gw] [REDACTED_RRN]\n', ops_text)
            self.assertIn('[gw] Basic [REDACTED_TOKEN]\n', ops_text)
            self.assertEqual(ops_text.count('[gw] "Basic [REDACTED_TOKEN]"\n'), 3)
            self.assertIn('[gw] "Bearer [REDACTED_TOKEN]"\n', ops_text)
            self.assertIn('[gw] "{""m"":""ssn=[REDACTED_SSN]""}"\n', ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\u000d[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\u000a[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertIn(r'[gw] {"msg":"Bearer [REDACTED_TOKEN]\u0009[REDACTED_PHI]"}' + "\n", ops_text)
            self.assertEqual(ops_text.count(r'[gw] {"row":"\"[REDACTED_PHI]\""}' + "\n"), 5)
            self.assertIn(r'[gw] {"row":"7,\"[REDACTED_PHI]\",ok"}' + "\n", ops_text)
            self.assertIn('[gw] Basic [REDACTED_TOKEN].\n', ops_text)
            self.assertIn('[gw] tube 5" Basic [REDACTED_TOKEN]\n', ops_text)
            self.assertIn(r'[gw] {"m":"Basic [REDACTED_TOKEN]."}' + "\n", ops_text)
            self.assertIn(r'[gw] msg="Basic [REDACTED_TOKEN]?"' + "\n", ops_text)
            self.assertEqual(ops_text.count('[gw] {"m":"ssn=[REDACTED_SSN]"}\n'), 6)
            self.assertEqual(ops_text.count('[gw] Basic [REDACTED_TOKEN]\n'), 3)
            self.assertEqual(ops_text.count('[gw] {"m":"Basic [REDACTED_TOKEN]"}\n'), 3)
            self.assertEqual(ops_text.count('[gw] {"m":"Bearer [REDACTED_TOKEN]"}\n'), 6)
            self.assertEqual(ops_text.count('[gw] {"m":"[REDACTED_PHI]"}\n'), 9)
            self.assertIn('[gw] {"m":"[REDACTED_RRN]"}\n', ops_text)
            self.assertEqual(ops_text.count('[gw] 1,"[REDACTED_PHI]",7\n'), 3)
            self.assertEqual(ops_text.count('[gw] 1,"Bearer [REDACTED_TOKEN]",7\n'), 2)
            self.assertIn('[gw] "{""m"":""[REDACTED_PHI]""}"\n', ops_text)
            self.assertIn(r'[gw] {"row":"7,\"[REDACTED_PHI]\",ok"}' + "\n", ops_text)
            self.assertIn('[gw] {"m":"[REDACTED_PHI], id=1"}\n', ops_text)
            self.assertIn(r'[gw] {"m":"[REDACTED_PHI]\n ok=1"}' + "\n", ops_text)
            self.assertIn('[gw] {"m":"[REDACTED_PHI] ok=1"}\n', ops_text)
            self.assertIn("""[gw] {"m":"{'m': 'ssn=[REDACTED_SSN]'}"}\n""", ops_text)
            self.assertIn("""[gw] {"m":"{'m': 'Basic [REDACTED_TOKEN]'}"}\n""", ops_text)
            self.assertIn("""[gw] {"m":"{'m': '[REDACTED_PHI]'}"}\n""", ops_text)
            self.assertIn('[gw] Basic [REDACTED_TOKEN], id=1\n', ops_text)
            self.assertIn('[gw] ssn=[REDACTED_SSN] ratio=.5\n', ops_text)
            self.assertIn(r'[gw] {"m":"ssn=[REDACTED_SSN]\n ok=1"}' + "\n", ops_text)
            self.assertIn('[gw] tube 5" ssn=[REDACTED_SSN]\n', ops_text)
            self.assertIn('[gw] msg="ssn=[REDACTED_SSN]" ok=1 level="info"\n', ops_text)
            self.assertIn('[gw] ssn=[REDACTED_SSN], id=1\n', ops_text)
            self.assertIn('[gw] msg="Loaded [REDACTED_PHI]" [REDACTED_PHI]\n', ops_text)
            self.assertIn('[gw] msg="Loaded [REDACTED_PHI]" level="info" [REDACTED_PHI]\n', ops_text)
            self.assertIn("[gw] msg='Loaded [REDACTED_PHI]' [REDACTED_PHI]\n", ops_text)
            self.assertEqual(ops_text.count("[gw] [REDACTED_PHI], id=1\n"), 3)
            self.assertEqual(ops_text.count("[gw] [REDACTED_PHI]\n"), 2)
            self.assertEqual(ops_text.count('[gw] msg="[REDACTED_PHI], id=1"\n'), 4)
            self.assertEqual(ops_text.count("[REDACTED_PHI], mrn=45"), 8)
            self.assertIn('[gw] "ssn=[REDACTED_SSN] ok=1"\n', ops_text)
            self.assertIn('[gw] "[REDACTED_RRN] ok=1"\n', ops_text)
            self.assertIn('[gw] "Bearer [REDACTED_TOKEN] ok=1"\n', ops_text)
            self.assertIn('[gw] "[REDACTED_PHI] ok=1"\n', ops_text)
            self.assertIn('[gw] {"m":"ssn=[REDACTED_SSN] ok=1"}\n', ops_text)
            self.assertIn('[gw] {"m":"Bearer [REDACTED_TOKEN], id=1"}\n', ops_text)
            self.assertEqual(ops_text.count('[gw] {"m":"[REDACTED_PHI], id=1"}\n'), 4)
            self.assertIn("[gw] {'m': 'ssn=[REDACTED_SSN] ok=1'}\n", ops_text)
            self.assertIn('[gw] ssn=[REDACTED_SSN] ok=1\n', ops_text)
            self.assertIn(r'[gw] {"row":"\"[REDACTED_PHI]\""}' + "\n", ops_text)
            self.assertIn('[gw] "[REDACTED_PHI]"\n', ops_text)
            self.assertIn('[gw] {"patient_name":"[REDACTED_PHI]","ssn":"[REDACTED_SSN]"}\n', ops_text)
            self.assertIn('[gw] {"patient_name":"[REDACTED_PHI]","rrn":"[REDACTED_RRN]","ok":1}\n', ops_text)
            self.assertIn("""[gw] {'patient_name': "[REDACTED_PHI]", 'ssn': '[REDACTED_SSN]'}\n""", ops_text)
            self.assertIn(r'[gw] {"m":"{\"patient_name\":\"[REDACTED_PHI]\",\"ssn\":\"[REDACTED_SSN]\"}"}' + "\n", ops_text)
            self.assertIn('[gw] "{""patient_name"":""[REDACTED_PHI]"",""ssn"":""[REDACTED_SSN]""}"\n', ops_text)
            self.assertIn('[gw] {"patient_name":[REDACTED_PHI],"ok":1}\n', ops_text)
            self.assertIn('[gw] {"ssn":[REDACTED_SSN],"ok":1}\n', ops_text)
            if os.name == "posix":
                self.assertEqual(audit_file.stat().st_mode & 0o777, 0o600, "kcenon audit log must be 0600")
                self.assertEqual(ops_file.stat().st_mode & 0o777, 0o600, "kcenon ops log must be 0600")

    def test_kcenon_observability_combinatorial_matrix_and_parity(self):
        if not live_link_enabled("libsalus_rt_kcenon_observability.a"):
            self.skipTest("kcenon observability static library not built (run tools/kcenon_deps.py --fetch --build --adapter observability)")
        cc = next((shutil.which(n) for n in (os.environ.get("CC"), "clang", "cc", "gcc") if n and shutil.which(n)), None)
        cxx = next((shutil.which(n) for n in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++") if n and shutil.which(n)), None)
        if not cc or not cxx:
            self.skipTest("C/C++ compiler not found")

        build_res = subprocess.run(
            _deps_build_cmd("observability"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]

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

        def escape_kcenon_field(s):
            out = []
            for ch in s:
                o = ord(ch)
                if ch == "\n":
                    out.append("\\n")
                elif ch == "\r":
                    out.append("\\r")
                elif ch == "\t":
                    out.append("\\t")
                elif o < 0x20 or o == 0x7F:
                    out.append(f"\\x{o:02x}")
                else:
                    out.append(ch)
            return "".join(out)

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
                        canaries = (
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
                            matrix.append((wfn(msg), canaries, must_keep))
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
        # Append all 8 linear-scaling adversarial stress families into the C vs kcenon parity stream
        for scale in (2000, 8000):
            matrix.append(("Bearer " + ("\\r\\n" * scale) + "STRESSLEAK", ("STRESSLEAK",), ()))
            matrix.append(('msg="ssn=\\"' + ('"' * scale) + 'STRESSLEAK\\""', ("STRESSLEAK",), ()))
            matrix.append(('msg="ssn=\\"' + ('\\"' * (scale // 2)) + 'STRESSLEAK\\""', ("STRESSLEAK",), ()))
            matrix.append(("Bearer " + ("\\\\" * scale) + "\\r\\nSTRESSLEAK", ("STRESSLEAK",), ()))
            matrix.append(("Bearer " + ("\\u000d\\u000a" * (scale // 2)) + "STRESSLEAK", ("STRESSLEAK",), ()))
            matrix.append(("PHI:" + ("\\\\" * scale) + "STRESSLEAK", ("STRESSLEAK",), ()))
            matrix.append(("patientname=" + ("\\\\" * scale) + "STRESSLEAK", ("STRESSLEAK",), ()))
            matrix.append(("patient_name=" + ("\\\\" * scale) + "STRESSLEAK", ("STRESSLEAK",), ()))
        self.assertGreaterEqual(len(matrix), 10000)

        abi_dir = ROOT / "runtime/abi"
        shim_c = ROOT / "stdlib/salus/observability_shim.c"
        with tempfile.TemporaryDirectory(prefix="salus_obs_parity_") as tmp:
            tmpdir = Path(tmp)
            drv_c = tmpdir / "drv.c"
            drv_obj = tmpdir / "drv.o"
            c_exe = tmpdir / "drv_c"
            kc_exe = tmpdir / "drv_kc"
            drv_c.write_text(driver_c, encoding="utf-8")

            c1 = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{abi_dir}", "-c", str(drv_c), "-o", str(drv_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(c1.returncode, 0, c1.stderr)
            c2 = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{abi_dir}", str(drv_obj), str(shim_c), "-o", str(c_exe)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(c2.returncode, 0, c2.stderr)
            c3 = subprocess.run(
                [cxx, str(drv_obj)] + link_args + ["-o", str(kc_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(c3.returncode, 0, c3.stderr)

            payload = b"".join(
                struct.pack("<I", len(m.encode("utf-8"))) + m.encode("utf-8")
                for m, _, _ in matrix
            )
            c_log = tmpdir / "c_ops.jsonl"
            c_audit_5lvl = tmpdir / "c_audit_5lvl.log"
            kc_log = tmpdir / "kc_ops.log"
            kc_audit_5lvl = tmpdir / "kc_audit_5lvl.log"
            rc_c = subprocess.run([str(c_exe), str(c_log), str(c_audit_5lvl), phi_5lvl, u20_esc_case, u70_sib_case], input=payload, capture_output=True, timeout=30)
            self.assertEqual(rc_c.returncode, 0, rc_c.stderr.decode("utf-8", errors="replace"))
            t0 = time.monotonic()
            rc_kc = subprocess.run([str(kc_exe), str(kc_log), str(kc_audit_5lvl), phi_5lvl, u20_esc_case, u70_sib_case], input=payload, capture_output=True, timeout=30, env=_run_env())
            self.assertEqual(rc_kc.returncode, 0, rc_kc.stderr.decode("utf-8", errors="replace"))
            self.assertLess(time.monotonic() - t0, 15.0)

            c_cnt = [t for t in rc_c.stdout.decode("utf-8").split() if t.startswith("COUNT=")][0]
            kc_cnt = [t for t in rc_kc.stdout.decode("utf-8").split() if t.startswith("COUNT=")][0]
            self.assertEqual(c_cnt, kc_cnt, f"redaction count mismatch: C={c_cnt} kcenon={kc_cnt}")

            c_lines = c_log.read_text(encoding="utf-8").splitlines()
            kc_lines = kc_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(c_lines), len(matrix))
            self.assertEqual(len(kc_lines), len(matrix))
            prefix_re = re.compile(r"^\[\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d+\] \[INFO\] \[gw\] (.*)$")
            c_seen = set()
            for idx, ((wrapped, canaries, must_keep), cl, kl) in enumerate(zip(matrix, c_lines, kc_lines)):
                c_msg = json.loads(cl)["msg"]
                c_seen.add(c_msg)
                m = prefix_re.match(kl)
                self.assertIsNotNone(m, f"bad kcenon prefix at idx={idx}: {kl!r}")
                kc_body = m.group(1)
                self.assertEqual(
                    kc_body, escape_kcenon_field(c_msg),
                    f"C vs kcenon parity mismatch at idx={idx} wrapped={wrapped!r}\nC={escape_kcenon_field(c_msg)!r}\nK={kc_body!r}",
                )
                for canary in canaries:
                    self.assertNotIn(canary, c_msg, f"C leak at idx={idx} wrapped={wrapped!r} out={c_msg!r}")
                    self.assertNotIn(canary, kc_body, f"kcenon leak at idx={idx} wrapped={wrapped!r} out={kc_body!r}")
                for keep in must_keep:
                    self.assertIn(keep, c_msg, f"C lost non-PHI field {keep!r} at idx={idx} wrapped={wrapped!r} out={c_msg!r}")
            self.assertIn('{"row":"\\"[REDACTED_PHI]\\""}', c_seen)
            self.assertIn("ssn=[REDACTED_SSN], id=1", c_seen)
            self.assertIn("Basic [REDACTED_TOKEN].", c_seen)
            self.assertIn("[REDACTED_PHI] ok=1", c_seen)

            # Linear scaling on non-sensitive repeated-quote JSON for kcenon C++ path (N=4000 vs N=16000)
            kc_quote_us = {}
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
                qlog = tmpdir / f"kc_qstress_{scale}.log"
                qres = subprocess.run([str(kc_exe), str(qlog)], input=qpayload, capture_output=True, timeout=15, env=_run_env())
                self.assertEqual(qres.returncode, 0, qres.stderr.decode("utf-8", errors="replace"))
                qtok = [t for t in qres.stdout.decode("utf-8").split() if t.startswith("CPU_US=")]
                self.assertEqual(len(qtok), 1)
                kc_quote_us[scale] = float(qtok[0].split("=", 1)[1])
            self.assertLess(kc_quote_us[16000], 2_000_000.0, f"kcenon quote CPU too high: {kc_quote_us}")
            self.assertLessEqual(
                kc_quote_us[16000],
                max(kc_quote_us[4000] * 9.0, 20_000.0),
                f"kcenon superlinear quote scaling: {kc_quote_us}",
            )

            # R25: Sensitive token + structured JSON quote-run + tail + container backslash linear scaling for kcenon C++ path (N=4000 vs N=20000) & per-line cardinality check
            kc_r24_quote_us = {}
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
                r24_log = tmpdir / f"kc_r24_qstress_{scale}.log"
                r24_res = subprocess.run([str(kc_exe), str(r24_log)], input=r24_payload, capture_output=True, timeout=15, env=_run_env())
                self.assertEqual(r24_res.returncode, 0, r24_res.stderr.decode("utf-8", errors="replace"))
                r24_tok = [t for t in r24_res.stdout.decode("utf-8").split() if t.startswith("CPU_US=")]
                self.assertEqual(len(r24_tok), 1)
                kc_r24_quote_us[scale] = float(r24_tok[0].split("=", 1)[1])
                r24_lines = r24_log.read_text(encoding="utf-8").splitlines()
                self.assertEqual(len(r24_lines), len(r24_cases), f"kcenon cardinality mismatch at scale={scale}")
                for idx, (line, (_, canary, marker)) in enumerate(zip(r24_lines, r24_cases)):
                    m = prefix_re.match(line)
                    self.assertIsNotNone(m, f"bad kcenon prefix at idx={idx}: {line!r}")
                    body = m.group(1)
                    if canary:
                        self.assertNotIn(canary, body, f"kcenon canary leaked at idx={idx}: {body!r}")
                    if marker:
                        self.assertIn(marker, body, f"kcenon missing marker at idx={idx}: {body!r}")
            self.assertLess(kc_r24_quote_us[20000], 2_500_000.0, f"kcenon r24 quote CPU too high: {kc_r24_quote_us}")
            self.assertLessEqual(
                kc_r24_quote_us[20000],
                max(kc_r24_quote_us[4000] * 11.0, 25_000.0),
                f"kcenon r24 superlinear quote scaling: {kc_r24_quote_us}",
            )

            # Concurrent audit append / close / reopen race test (MAJOR-05)
            race_cpp = tmpdir / "audit_race.cpp"
            race_exe = tmpdir / "audit_race"
            race_audit = tmpdir / "race_audit.log"
            race_cpp.write_text(r'''
#include "salus_rt_observability.h"
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const char* path = argv[1];
    std::atomic<int32_t> cur_h{salus_rt_audit_open(path)};
    if (cur_h.load() < 1) return 3;
    std::atomic<bool> stop{false};
    std::atomic<int> bad{0};
    auto writer = [&](int tid) {
        int iter = 0;
        while (!stop.load(std::memory_order_acquire)) {
            int32_t h = cur_h.load(std::memory_order_acquire);
            if (h > 0) {
                std::string res = "RES-" + std::to_string(tid) + "-" + std::to_string(++iter);
                int32_t rc = salus_rt_audit_append(h, "actor", "WRITE", res.c_str(), 1700000000 + iter);
                if (rc != SALUS_OBS_OK && rc != SALUS_OBS_ERR_NOT_FOUND) {
                    bad.store(1);
                }
            }
        }
    };
    std::thread w1(writer, 1), w2(writer, 2);
    for (int k = 0; k < 25; ++k) {
        int32_t old_h = cur_h.exchange(-1, std::memory_order_acq_rel);
        if (old_h > 0) {
            if (salus_rt_audit_close(old_h) != SALUS_OBS_OK) return 4;
        }
        int32_t nh = salus_rt_audit_open(path);
        if (nh < 1) return 5;
        cur_h.store(nh, std::memory_order_release);
        std::this_thread::yield();
    }
    stop.store(true, std::memory_order_release);
    w1.join();
    w2.join();
    int32_t final_h = cur_h.exchange(-1);
    if (final_h > 0 && salus_rt_audit_close(final_h) != SALUS_OBS_OK) return 6;
    if (bad.load() != 0) return 7;
    if (salus_rt_audit_verify_chain(path) != SALUS_OBS_OK) return 8;
    return 0;
}
''', encoding="utf-8")
            rc_comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", f"-I{abi_dir}", str(race_cpp)] + link_args + ["-o", str(race_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc_comp.returncode, 0, rc_comp.stderr)
            rc_run = subprocess.run([str(race_exe), str(race_audit)], capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual(rc_run.returncode, 0, f"audit close/reopen race failed (rc={rc_run.returncode}): {rc_run.stderr}")
            race_lines = race_audit.read_text(encoding="utf-8").splitlines()
            self.assertEqual(race_lines[0], "#SALUS_AUDIT_V2")
            seqs = [int(line.split("|", 1)[0]) for line in race_lines[1:]]
            self.assertEqual(seqs, list(range(1, len(seqs) + 1)))

    def test_kcenon_database_wal_and_journal_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_db.a"):
            self.skipTest("kcenon database static library not built (run tools/kcenon_deps.py --fetch --build --adapter database)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("database"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 3)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_db_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_db_bin"
            db_file = Path(tmp) / "gateway.db"
            src.write_text(SALUS_KCENON_DB_PROGRAM, encoding="utf-8")

            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run([str(exe), str(db_file)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon::database binary failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::database assertions did not complete:\n{run.stdout}\n{run.stderr}")
            if os.name == "posix":
                self.assertEqual(db_file.stat().st_mode & 0o777, 0o600, "kcenon DB file must be 0600")

    def test_kcenon_network_http_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_net.a"):
            self.skipTest("kcenon network static library not built (run tools/kcenon_deps.py --fetch --build --adapter network)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("network"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 8)

        class FhirHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_GET(self):
                if self.path == "/slow":
                    time.sleep(0.35)
                if self.path == "/huge":
                    payload = b"A" * (4 * 1024 * 1024)
                else:
                    payload = b'{"resourceType":"Patient","id":"1"}'
                self.send_response(200)
                self.send_header("Content-Type", "application/fhir+json")
                self.send_header("Content-Length", str(len(payload)))
                self.send_header("Connection", "close")
                self.end_headers()
                try:
                    self.wfile.write(payload)
                except (BrokenPipeError, ConnectionResetError):
                    pass

            def log_message(self, format, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), FhirHandler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory(prefix="salus_kcenon_net_") as tmp:
                src = Path(tmp) / "main.sal"
                exe = Path(tmp) / "kcenon_net_bin"
                src.write_text(SALUS_KCENON_NET_PROGRAM.replace("__PORT__", str(port)), encoding="utf-8")

                cmd = _salus_build_cmd("-o", str(exe))
                for arg in link_args:
                    cmd.extend(["--link-arg", arg])
                cmd.append(str(src))
                built = subprocess.run(cmd, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

                run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15, env=_run_env())
                self.assertEqual(run.returncode, 0, f"kcenon::network binary failed (rc={run.returncode}):\n{run.stderr}")
                self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::network assertions did not complete:\n{run.stdout}\n{run.stderr}")
        finally:
            server.shutdown()
            server.server_close()

    def test_kcenon_pacs_v2_client_v41_v46_linked(self):
        if not live_link_enabled("libsalus_rt_kcenon_net.a"):
            self.skipTest("kcenon network static library not built (run tools/kcenon_deps.py --fetch --build --adapter network)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        subprocess.run(_deps_build_cmd("network"), capture_output=True, text=True, check=True)

        env = dict(os.environ)
        env["SALUS_TEST_BACKEND"] = "kcenon"
        env["SALUS_KCENON_PREFIX"] = str(KCENON_BUILD_DIR)
        if SANITIZERS_ENABLED:
            env["SALUS_TEST_SANITIZERS"] = "1"
        res = subprocess.run(
            [sys.executable, "-IB", str(ROOT / "tests/prototype/test_pacs_v2_client.py"), str(BINARY), "-v"],
            cwd=str(ROOT),
            env=env,
            capture_output=True,
            text=True,
            timeout=300,
        )
        self.assertEqual(res.returncode, 0, f"linked V41-V46 test_pacs_v2_client failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("Ran 5 tests", res.stderr + res.stdout)
        self.assertIn("OK", res.stderr + res.stdout)

    def test_kcenon_pacs_dicom_and_bridge_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_pacs.a"):
            self.skipTest("kcenon pacs static library not built (run tools/kcenon_deps.py --fetch --build --adapter pacs)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            _deps_build_cmd("pacs"),
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 4)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pacs_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_pacs_bin"
            dcm_file = Path(tmp) / "mwl_study.dcm"
            src.write_text(SALUS_KCENON_PACS_PROGRAM, encoding="utf-8")

            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run([str(exe), str(dcm_file)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon::pacs binary failed (rc={run.returncode}):\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"kcenon::pacs assertions did not complete:\n{run.stdout}\n{run.stderr}")

            raw = dcm_file.read_bytes()
            self.assertGreater(len(raw), 132)
            self.assertEqual(raw[128:132], b"DICM")
            if os.name == "posix":
                self.assertEqual(dcm_file.stat().st_mode & 0o777, 0o600)

    def test_kcenon_pacs_wave5a_corpus_sq_pixel_and_mtls(self):
        if not live_link_enabled("libsalus_rt_kcenon_pacs.a"):
            self.skipTest("kcenon pacs static library not built (run tools/kcenon_deps.py --fetch --build --adapter pacs)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        import hashlib
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "salus_pacs_helpers", str(ROOT / "tests/prototype/test_rt_pacs_bridge_abi.py")
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        if not helpers.find_openssl_flags():
            self.skipTest("OpenSSL 3 development headers not found")

        build_res = subprocess.run(
            _deps_build_cmd("pacs"),
            capture_output=True,
            text=True,
            check=True,
        )
        link_args = json.loads(build_res.stdout)["link_args"]

        sal_src = """
module kcenon_pacs_w5a_live;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    if dicom::backend_name() != "kcenon::pacs+pacs_bridge" { return 10; }
    let corpus_dir: str = env::arg(0);
    let tmp_dir: str = env::arg(1);
    let px_sha: str = env::arg(2);
    let euckr_hex: str = env::arg(3);
    let ca: str = env::arg(4);
    let bad_ca: str = env::arg(5);
    let srv_c: str = env::arg(6);
    let srv_k: str = env::arg(7);
    let cli_c: str = env::arg(8);
    let cli_k: str = env::arg(9);

    match dicom::open_part10(f"{corpus_dir}/ct-iso2022-implicit.dcm") {
        Ok(d) => {
            if d.get_raw("00100010") != "Han^CaseA=\u97d3^\u6f22\u5b57=\ud55c^\uac00\ub78c" { return 11; }
        },
        Err(_) => return 12,
    }
    match dicom::open_new() {
        Ok(ds_in) => {
            var ds = ds_in;
            if ds.set("00100010", "PN", "Han^Min").is_err() { return 13; }
            if ds.set("00280301", "CS", "NO").is_err() { return 14; }
            if ds.set_u16("00280010", 512).is_err() { return 15; }
            let _idx = ds.seq_add_item("00081115").unwrap_or(-1);
            if ds.seq_set("00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() { return 16; }
            if ds.seq_set("00081115", 0, "00100010", "PN", "LEAK^SQ").is_err() { return 17; }
            if ds.set_bytes_from_file("7FE00010", "OW", f"{tmp_dir}/px.raw").is_err() { return 18; }
            if ds.deidentify().is_err() { return 19; }
            if ds.seq_get("00081115", 0, "00100010") != "" { return 20; }
            if ds.get_sha256("7FE00010").unwrap_or("") != px_sha { return 21; }

            let srv = dicom::store_scp_start_tls("KC_SCP", 0, f"{tmp_dir}/store", srv_c, srv_k, ca);
            if srv < 1 { return 22; }
            let port = dicom::scp_port(srv);
            if dicom::c_echo_tls("127.0.0.1", port, "KC_SCU", "KC_SCP", bad_ca, cli_c, cli_k, 5000) >= 0 {
                return 23;
            }
            if ds.c_store_tls("127.0.0.1", port, "KC_SCU", "KC_SCP", ca, cli_c, cli_k, 10000).is_err() {
                return 24;
            }
            if dicom::scp_received_count(srv) != 1 { return 25; }
            if dicom::scp_stop(srv) != 0 { return 26; }
        },
        Err(_) => return 27,
    }
    match dicom::open_new() {
        Ok(dk) => {
            if dicom::bridge_hl7_orm_hex_to_mwl(euckr_hex, dk.raw_handle()) != 0 { return 28; }
            if dk.get_raw("00100010") != "\ud64d\uae38\ub3d9^Hong" { return 29; }
        },
        Err(_) => return 30,
    }
    io::println("SALUS_KCENON_PACS_W5A_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_w5a_") as tmp:
            td = Path(tmp)
            (td / "store").mkdir()
            px_bytes = bytes(((i * 19 + 1) & 0xFF) for i in range(2100000))
            (td / "px.raw").write_bytes(px_bytes)
            px_sha = hashlib.sha256(px_bytes).hexdigest()
            euckr_hex = (
                b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|MK2|P|2.5||||||EUC-KR\r"
                b"PID|1||P-KR-2||" + "홍길동".encode("euc-kr") + b"^Hong\r"
                b"OBR|1||ACC-KR-2|CT||||||||||||||||||||CT\r"
            ).hex()
            certs = helpers.generate_mtls_certs(td)
            assert certs is not None
            src = td / "w5a.sal"
            exe = td / "w5a_bin"
            src.write_text(sal_src, encoding="utf-8")
            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")
            run = subprocess.run(
                [str(exe), str(ROOT / "review/m1-dicom/corpus"), str(td), px_sha, euckr_hex,
                 certs["ca"], certs["bad_ca"], certs["server_cert"], certs["server_key"],
                 certs["client_cert"], certs["client_key"]],
                capture_output=True, text=True, timeout=25, env=_run_env(),
            )
            self.assertEqual(run.returncode, 0, f"failed rc={run.returncode} stderr={run.stderr}")
            self.assertIn("SALUS_KCENON_PACS_W5A_OK", run.stdout)
            self.assertEqual(len(list((td / "store").glob("*.dcm"))), 1)

    def test_kcenon_native_salus_async_10k_build(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        src_text = (
            "module kcenon_async_10k;\n"
            "import salus.pool;\n"
            "async fn leaf(ch: Channel<i32>) { ch.send(1).await; }\n"
            "async fn chunk(n: i32, out: Channel<i32>) {\n"
            "    task::scope(async |s| {\n"
            "        var i: i32 = 0;\n"
            "        while i < n { s.spawn(leaf(out)); i += 1; }\n"
            "    }).await;\n"
            "}\n"
            "async fn consumer(ch: Channel<i32>, total: i32) {\n"
            "    var sum: i32 = 0;\n"
            "    var i: i32 = 0;\n"
            "    while i < total { sum += ch.recv().await; i += 1; }\n"
            "    io::println(sum);\n"
            "}\n"
            "async fn main() {\n"
            '    io::println(pool::backend_name());\n'
            "    let ch = channel::bounded(64);\n"
            "    task::scope(async |s| {\n"
            "        s.spawn(consumer(ch, 10000));\n"
            "        var g: i32 = 0;\n"
            "        while g < 100 { s.spawn(chunk(100, ch)); g += 1; }\n"
            "    }).await;\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_async_10k_") as tmp:
            sal_src = Path(tmp) / "async_10k.sal"
            sal_bin = Path(tmp) / "async_10k_bin"
            sal_src.write_text(src_text, encoding="utf-8")
            b_cmd = _salus_build_cmd(
                "--backend", "kcenon",
                "--kcenon-prefix", str(KCENON_BUILD_DIR),
                "--kcenon-adapter", "pool",
            )
            if SANITIZERS_ENABLED and not _use_sanitized_native():
                b_cmd.extend(["--link-arg", "-fsanitize=address,undefined"])
            b_cmd.extend(["-o", str(sal_bin), str(sal_src)])
            built = subprocess.run(b_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(sal_bin)], capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "kcenon::thread\n10000\n", ""))

    def test_kcenon_network_atexit_teardown_orders(self):
        if not live_link_enabled("libsalus_rt_kcenon_net.a"):
            self.skipTest("kcenon network static library not built (run tools/kcenon_deps.py --fetch --build --adapter network)")
        import importlib.util
        import shutil
        spec = importlib.util.spec_from_file_location(
            "salus_pacs_helpers", str(ROOT / "tests/prototype/test_rt_pacs_bridge_abi.py")
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        build_res = subprocess.run(_deps_build_cmd("network"), capture_output=True, text=True, check=True)
        link_args = json.loads(build_res.stdout)["link_args"]
        rt_lib = _rt_lib_path()
        cpp_src = r"""
#include "salus_rt_net.h"
#include <cstdlib>
#include <cstring>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 8) return 1;
    if (std::strcmp(salus_rt_net_backend_name(), "kcenon::network") != 0) return 2;
    const char* mode = argv[1];
    const int32_t http_port = std::atoi(argv[2]);
    const char* ca = argv[3];
    const char* srv_cert = argv[4];
    const char* srv_key = argv[5];
    const char* cli_cert = argv[6];
    const char* cli_key = argv[7];

    if (std::strcmp(mode, "http-first") == 0) {
        const int32_t rh = salus_rt_http_request("GET", "127.0.0.1", http_port, "/ping", "", "", 5000);
        if (rh < 1) return 3;
    }
    const int32_t lh = salus_rt_tls_listen("127.0.0.1", 0, srv_cert, srv_key, ca, SALUS_TLS_PROFILE_TLS13);
    if (lh < 1) return 4;
    const int32_t port = salus_rt_tls_listener_port(lh);
    if (port < 1) return 5;
    int32_t cli = -1;
    std::thread t([&] {
        cli = salus_rt_tls_connect("127.0.0.1", port, ca, cli_cert, cli_key, SALUS_TLS_PROFILE_TLS13, 5000);
    });
    const int32_t srv = salus_rt_tls_accept(lh, 5000);
    t.join();
    if (srv < 1 || cli < 1) return 6;
    // Intentionally leave lh, srv, cli (and HTTP response if http-first) open until atexit teardown.
    return 0;
}
"""
        class OkHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def do_GET(self):
                body = b'{"ok":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            def log_message(self, format, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), OkHandler)
        http_port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory(prefix="salus_kcenon_net_atexit_") as tmp:
                td = Path(tmp)
                certs = helpers.generate_mtls_certs(td)
                assert certs is not None
                harness_cpp = td / "net_atexit.cpp"
                harness_bin = td / "net_atexit"
                harness_cpp.write_text(cpp_src, encoding="utf-8")
                cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
                if SANITIZERS_ENABLED:
                    cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
                cmd.extend(link_args)
                cmd.extend([str(rt_lib), "-o", str(harness_bin)])
                comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                self.assertEqual(comp.returncode, 0, comp.stderr)
                for mode in ("tls-first", "http-first"):
                    run = subprocess.run(
                        [str(harness_bin), mode, str(http_port), certs["ca"],
                         certs["server_cert"], certs["server_key"],
                         certs["client_cert"], certs["client_key"]],
                        capture_output=True, text=True, timeout=15, env=_run_env(),
                    )
                    self.assertEqual(run.returncode, 0, f"{mode} exit teardown failed rc={run.returncode}:\n{run.stderr}")
        finally:
            server.shutdown()
            server.server_close()

    def test_kcenon_pacs_cstore_three_way_and_symlink_io(self):
        if not live_link_enabled("libsalus_rt_kcenon_pacs.a"):
            self.skipTest("kcenon pacs static library not built (run tools/kcenon_deps.py --fetch --build --adapter pacs)")
        import shutil
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        build_res = subprocess.run(_deps_build_cmd("pacs"), capture_output=True, text=True, check=True)
        link_args = json.loads(build_res.stdout)["link_args"]
        rt_lib = _rt_lib_path()
        cpp_src = r"""
#include "salus_rt_pacs.h"
#include <arpa/inet.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

struct StatusProxyArg {
    int32_t upstream_port;
    int listen_fd;
    uint16_t observed_status;
    int found_status;
    const char* rewrite_ds_from = nullptr;
    const char* rewrite_ds_to = nullptr;
    size_t rewrite_ds_len = 0;
    const char* rewrite_cmd_from = nullptr;
    const char* rewrite_cmd_to = nullptr;
    size_t rewrite_cmd_len = 0;
    const char* rewrite_assoc_from = nullptr;
    const char* rewrite_assoc_to = nullptr;
    size_t rewrite_assoc_len = 0;
    const char* append_cmd_bytes = nullptr;
    size_t append_cmd_len = 0;
    int strip_ds_payload = 0;
    int force_cmd_pc_zero = 0;
    int dup_pc_assoc_rejected = 0;
    const char* rsp_append_cmd_bytes = nullptr;
    size_t rsp_append_cmd_len = 0;
    const char* rsp_rewrite_cmd_from = nullptr;
    const char* rsp_rewrite_cmd_to = nullptr;
    size_t rsp_rewrite_cmd_len = 0;
    uint8_t rsp_override_pc = 0;
    int rsp_append_dummy_ds = 0;
    uint8_t observed_srv_pdu_type = 0;
    uint8_t observed_srv_pdu_payload[4]{};
    size_t observed_srv_pdu_payload_len = 0;
    int rsp_widen_status_4b = 0;
    int rsp_widen_mid_4b = 0;
    int ac_dup_pc1_rejected = 0;
    int req_release_mid_cmd = 0;
    int req_echo_declare_empty_ds = 0;
    int req_echo_strip_dst = 0;
    int ac_ts_mode = 0;
    uint16_t cmd_strip_elem = 0;
    int store_bad_prio = 0;
    int echo_bad_assoc_to_ct = 0;
    int req_append_trailing_pdv = 0;
    int append_bad_sq_ds = 0;
    int delay_ac_ms = 0;
    int delay_rsp_ms = 0;
    int assoc_dup_pc_valid_first = 0;
    int assoc_truncate_item = 0;
    int assoc_nul_uid = 0;
    int cmd_strip_group_len = 0;
    int cmd_bad_group_len = 0;
    int append_dup_patient_id = 0;
    int append_dup_sq_tag = 0;
    int append_sq_257_items = 0;
    pthread_mutex_t* sync_mu = nullptr;
    pthread_cond_t* sync_cv = nullptr;
    int pause_before_assoc_forward = 0;
    int assoc_paused = 0;
    int release_assoc = 0;
    int observed_cli_release_rq = 0;
    size_t max_cli_pdata_plen = 0;
    size_t max_srv_pdata_plen = 0;
    int cli_pdata_count = 0;
    int srv_pdata_count = 0;
    uint32_t override_rq_max_pdu = 0;
    int has_override_rq_max_pdu = 0;
    uint32_t override_ac_max_pdu = 0;
    int has_override_ac_max_pdu = 0;
    const char* rewrite_app_ctx_uid = nullptr;
    int bad_release_rq_mode = 0;
    int has_override_rq_proto = 0;
    uint16_t override_rq_proto = 0;
    int has_override_ac_proto = 0;
    uint16_t override_ac_proto = 0;
    int dup_rq_max_pdu = 0;
    int dup_ac_max_pdu = 0;
    int malformed_pdata_after_assoc = 0;
    uint8_t observed_cli_abort_payload[4]{};
    size_t observed_cli_abort_payload_len = 0;
    int observed_cli_abort = 0;
    int send_zero_len_pdata_after_assoc = 0;
    int shrink_rq_to_67 = 0;
    int inject_srv_release_rq_on_pdata = 0;
    int send_oversized_pdata_header_16385 = 0;
    size_t max_cli_pdv_payload_len = 0;
    int saw_odd_cli_pdv_payload = 0;
    int saw_odd_srv_pdv_payload = 0;
    int capture_cstore_uids = 0;
    char cap_cmd_cls[80]{};
    char cap_cmd_inst[80]{};
    char cap_ds_cls[80]{};
    char cap_ds_inst[80]{};
    int found_cap_cmd_cls = 0;
    int found_cap_cmd_inst = 0;
    int found_cap_ds_cls = 0;
    int found_cap_ds_inst = 0;
};

struct R24SnapStoreArg {
    const char* host;
    int32_t port;
    int32_t ds;
    int32_t rc;
};

static void* r24_snap_store_thread(void* raw) {
    auto* sa = static_cast<R24SnapStoreArg*>(raw);
    sa->rc = salus_rt_dimse_c_store(sa->host, sa->port, "KC_SCU", "KC_R22", sa->ds, 5000);
    return nullptr;
}

static int open_loopback_proxy_listener(uint16_t* out_port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    ::inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return -1;
    }
    socklen_t slen = sizeof(sin);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&sin), &slen) != 0) {
        ::close(fd);
        return -1;
    }
    *out_port = ntohs(sin.sin_port);
    return fd;
}

static std::vector<uint8_t> rebuild_pdata_pdu(const uint8_t* pdu, size_t pdu_len,
                                              bool is_srv_to_cli, StatusProxyArg* arg) {
    std::vector<uint8_t> out;
    if (pdu_len < 6u) return out;
    out.insert(out.end(), pdu, pdu + 6u);
    const size_t nlen_ds = arg->rewrite_ds_len
        ? arg->rewrite_ds_len
        : (arg->rewrite_ds_from ? std::strlen(arg->rewrite_ds_from) : 0u);
    const size_t nlen_cmd = arg->rewrite_cmd_len
        ? arg->rewrite_cmd_len
        : (arg->rewrite_cmd_from ? std::strlen(arg->rewrite_cmd_from) : 0u);
    size_t pos = 6u;
    while (pos + 6u <= pdu_len) {
        const uint32_t pdv_len = (static_cast<uint32_t>(pdu[pos]) << 24) |
                                 (static_cast<uint32_t>(pdu[pos + 1u]) << 16) |
                                 (static_cast<uint32_t>(pdu[pos + 2u]) << 8) |
                                 static_cast<uint32_t>(pdu[pos + 3u]);
        if (pdv_len < 2u || pos + 4u + pdv_len > pdu_len) return {};
        uint8_t pc_id = pdu[pos + 4u];
        uint8_t msg_ctrl = pdu[pos + 5u];
        const bool is_cmd = (msg_ctrl & 0x01u) != 0u;
        const bool is_last = (msg_ctrl & 0x02u) != 0u;
        const uint8_t* pay = pdu + pos + 6u;
        const size_t dlen = pdv_len - 2u;
        pos += 4u + pdv_len;

        if (!is_srv_to_cli && arg->force_cmd_pc_zero && is_cmd) pc_id = 0x00u;
        if (!is_srv_to_cli && arg->req_release_mid_cmd && is_cmd) msg_ctrl = static_cast<uint8_t>(msg_ctrl & ~0x02u);
        if (is_srv_to_cli && arg->rsp_override_pc != 0u) pc_id = arg->rsp_override_pc;

        std::vector<uint8_t> new_pay;
        if (!(!is_srv_to_cli && arg->strip_ds_payload && !is_cmd)) {
            new_pay.assign(pay, pay + dlen);
        }
        const char* app_bytes = nullptr;
        size_t app_len = 0u;
        if (!is_srv_to_cli && is_cmd && is_last && arg->append_cmd_bytes && arg->append_cmd_len > 0u) {
            app_bytes = arg->append_cmd_bytes;
            app_len = arg->append_cmd_len;
        } else if (is_srv_to_cli && is_cmd && is_last && arg->rsp_append_cmd_bytes && arg->rsp_append_cmd_len > 0u) {
            app_bytes = arg->rsp_append_cmd_bytes;
            app_len = arg->rsp_append_cmd_len;
        }
        if (app_len > 0u && new_pay.size() >= 12u) {
            new_pay.insert(new_pay.end(),
                           reinterpret_cast<const uint8_t*>(app_bytes),
                           reinterpret_cast<const uint8_t*>(app_bytes) + app_len);
            uint32_t glen = static_cast<uint32_t>(new_pay[8]) |
                            (static_cast<uint32_t>(new_pay[9]) << 8) |
                            (static_cast<uint32_t>(new_pay[10]) << 16) |
                            (static_cast<uint32_t>(new_pay[11]) << 24);
            glen += static_cast<uint32_t>(app_len);
            new_pay[8] = static_cast<uint8_t>(glen & 0xFFu);
            new_pay[9] = static_cast<uint8_t>((glen >> 8) & 0xFFu);
            new_pay[10] = static_cast<uint8_t>((glen >> 16) & 0xFFu);
            new_pay[11] = static_cast<uint8_t>((glen >> 24) & 0xFFu);
        }
        if (!is_srv_to_cli && !is_cmd && arg->rewrite_ds_from && arg->rewrite_ds_to && nlen_ds > 0u) {
            for (size_t k = 0; k + nlen_ds <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, arg->rewrite_ds_from, nlen_ds) == 0) {
                    std::memcpy(new_pay.data() + k, arg->rewrite_ds_to, nlen_ds);
                }
            }
        } else if (!is_srv_to_cli && is_cmd && arg->rewrite_cmd_from && arg->rewrite_cmd_to && nlen_cmd > 0u) {
            for (size_t k = 0; k + nlen_cmd <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, arg->rewrite_cmd_from, nlen_cmd) == 0) {
                    std::memcpy(new_pay.data() + k, arg->rewrite_cmd_to, nlen_cmd);
                }
            }
        } else if (is_srv_to_cli && is_cmd && arg->rsp_rewrite_cmd_from && arg->rsp_rewrite_cmd_to &&
                   arg->rsp_rewrite_cmd_len > 0u) {
            for (size_t k = 0; k + arg->rsp_rewrite_cmd_len <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, arg->rsp_rewrite_cmd_from, arg->rsp_rewrite_cmd_len) == 0) {
                    std::memcpy(new_pay.data() + k, arg->rsp_rewrite_cmd_to, arg->rsp_rewrite_cmd_len);
                }
            }
        }
        if (is_srv_to_cli && is_cmd && arg->rsp_append_dummy_ds) {
            const uint8_t ds_tag_orig[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u};
            const uint8_t ds_tag_flip[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            for (size_t k = 0; k + 10u <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, ds_tag_orig, 10u) == 0) {
                    std::memcpy(new_pay.data() + k, ds_tag_flip, 10u);
                }
            }
        }
        if (is_srv_to_cli && is_cmd && (arg->rsp_widen_status_4b || arg->rsp_widen_mid_4b)) {
            const uint8_t st_orig[10] = {0x00u, 0x00u, 0x00u, 0x09u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            const uint8_t mid_orig[10] = {0x00u, 0x00u, 0x20u, 0x01u, 0x02u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u};
            const uint8_t* pat = arg->rsp_widen_status_4b ? st_orig : mid_orig;
            for (size_t k = 12u; k + 10u <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, pat, 10u) == 0) {
                    const uint8_t extra_bytes[2] = {0x00u, static_cast<uint8_t>(arg->rsp_widen_status_4b ? 0xC0u : 0x00u)};
                    new_pay[k + 4u] = 0x04u;
                    new_pay.insert(new_pay.begin() + static_cast<std::ptrdiff_t>(k + 10u), extra_bytes, extra_bytes + 2u);
                    uint32_t glen = static_cast<uint32_t>(new_pay[8]) |
                                    (static_cast<uint32_t>(new_pay[9]) << 8) |
                                    (static_cast<uint32_t>(new_pay[10]) << 16) |
                                    (static_cast<uint32_t>(new_pay[11]) << 24);
                    glen += 2u;
                    new_pay[8] = static_cast<uint8_t>(glen & 0xFFu);
                    new_pay[9] = static_cast<uint8_t>((glen >> 8) & 0xFFu);
                    new_pay[10] = static_cast<uint8_t>((glen >> 16) & 0xFFu);
                    new_pay[11] = static_cast<uint8_t>((glen >> 24) & 0xFFu);
                    break;
                }
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->req_echo_declare_empty_ds) {
            const uint8_t ds_orig[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u};
            const uint8_t ds_flip[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            for (size_t k = 12u; k + 10u <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, ds_orig, 10u) == 0) {
                    std::memcpy(new_pay.data() + k, ds_flip, 10u);
                }
            }
        }
        if (!is_srv_to_cli && is_cmd && (arg->req_echo_strip_dst || arg->cmd_strip_elem != 0u)) {
            const uint16_t target_el = arg->req_echo_strip_dst ? 0x0800u : arg->cmd_strip_elem;
            const uint8_t lo = static_cast<uint8_t>(target_el & 0xFFu);
            const uint8_t hi = static_cast<uint8_t>((target_el >> 8) & 0xFFu);
            for (size_t k = 12u; k + 8u <= new_pay.size();) {
                const uint16_t eg = static_cast<uint16_t>(new_pay[k] | (static_cast<uint16_t>(new_pay[k + 1u]) << 8));
                const uint32_t evl = static_cast<uint32_t>(new_pay[k + 4u]) |
                                     (static_cast<uint32_t>(new_pay[k + 5u]) << 8) |
                                     (static_cast<uint32_t>(new_pay[k + 6u]) << 16) |
                                     (static_cast<uint32_t>(new_pay[k + 7u]) << 24);
                const size_t elen = 8u + static_cast<size_t>(evl);
                if (k + elen > new_pay.size()) break;
                if (eg == 0x0000u && new_pay[k + 2u] == lo && new_pay[k + 3u] == hi) {
                    new_pay.erase(new_pay.begin() + static_cast<std::ptrdiff_t>(k),
                                  new_pay.begin() + static_cast<std::ptrdiff_t>(k + elen));
                    uint32_t glen = static_cast<uint32_t>(new_pay[8]) |
                                    (static_cast<uint32_t>(new_pay[9]) << 8) |
                                    (static_cast<uint32_t>(new_pay[10]) << 16) |
                                    (static_cast<uint32_t>(new_pay[11]) << 24);
                    glen -= static_cast<uint32_t>(elen);
                    new_pay[8] = static_cast<uint8_t>(glen & 0xFFu);
                    new_pay[9] = static_cast<uint8_t>((glen >> 8) & 0xFFu);
                    new_pay[10] = static_cast<uint8_t>((glen >> 16) & 0xFFu);
                    new_pay[11] = static_cast<uint8_t>((glen >> 24) & 0xFFu);
                    break;
                }
                k += elen;
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->cmd_strip_group_len) {
            if (new_pay.size() >= 12u) {
                new_pay.erase(new_pay.begin(), new_pay.begin() + 12);
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->cmd_bad_group_len && new_pay.size() >= 12u) {
            uint32_t glen = static_cast<uint32_t>(new_pay[8]) |
                            (static_cast<uint32_t>(new_pay[9]) << 8) |
                            (static_cast<uint32_t>(new_pay[10]) << 16) |
                            (static_cast<uint32_t>(new_pay[11]) << 24);
            glen += 4u;
            new_pay[8] = static_cast<uint8_t>(glen & 0xFFu);
            new_pay[9] = static_cast<uint8_t>((glen >> 8) & 0xFFu);
            new_pay[10] = static_cast<uint8_t>((glen >> 16) & 0xFFu);
            new_pay[11] = static_cast<uint8_t>((glen >> 24) & 0xFFu);
        }
        if (!is_srv_to_cli && is_cmd && arg->store_bad_prio) {
            const uint8_t prio_orig[10] = {0x00u, 0x00u, 0x00u, 0x07u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            for (size_t k = 12u; k + 10u <= new_pay.size(); ++k) {
                if (std::memcmp(new_pay.data() + k, prio_orig, 10u) == 0) {
                    new_pay[k + 8u] = 0x03u;
                    break;
                }
            }
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_dup_patient_id) {
            static const uint8_t kDupPidElem[12] = {
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '1'
            };
            new_pay.insert(new_pay.end(), kDupPidElem, kDupPidElem + sizeof(kDupPidElem));
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_dup_sq_tag) {
            static const uint8_t kDupSqElem[44] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x20u, 0x00u, 0x00u, 0x00u,
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x18u, 0x00u, 0x00u, 0x00u,
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '1',
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '2'
            };
            new_pay.insert(new_pay.end(), kDupSqElem, kDupSqElem + sizeof(kDupSqElem));
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_bad_sq_ds) {
            static const uint8_t kBadSqElem[20] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x04u, 0x00u, 0x00u, 0x00u,
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x00u, 0x00u, 0x00u, 0x00u
            };
            new_pay.insert(new_pay.end(), kBadSqElem, kBadSqElem + sizeof(kBadSqElem));
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_sq_257_items) {
            static const uint8_t kSqHdr[12] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x08u, 0x08u, 0x00u, 0x00u
            };
            new_pay.insert(new_pay.end(), kSqHdr, kSqHdr + sizeof(kSqHdr));
            static const uint8_t kEmptyItem[8] = {
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x00u, 0x00u, 0x00u, 0x00u
            };
            for (size_t it = 0u; it < 257u; ++it) {
                new_pay.insert(new_pay.end(), kEmptyItem, kEmptyItem + sizeof(kEmptyItem));
            }
        }
        const uint32_t new_pdv_len = static_cast<uint32_t>(2u + new_pay.size());
        out.push_back(static_cast<uint8_t>((new_pdv_len >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((new_pdv_len >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((new_pdv_len >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(new_pdv_len & 0xFFu));
        out.push_back(pc_id);
        out.push_back(msg_ctrl);
        out.insert(out.end(), new_pay.begin(), new_pay.end());
    }
    if (!is_srv_to_cli && arg->req_append_trailing_pdv) {
        const uint8_t trailing[8] = {0x00u, 0x00u, 0x00u, 0x04u, 0x01u, 0x03u, 0x00u, 0x00u};
        out.insert(out.end(), trailing, trailing + sizeof(trailing));
    }
    const uint32_t new_pdu_len = static_cast<uint32_t>(out.size() - 6u);
    out[2] = static_cast<uint8_t>((new_pdu_len >> 24) & 0xFFu);
    out[3] = static_cast<uint8_t>((new_pdu_len >> 16) & 0xFFu);
    out[4] = static_cast<uint8_t>((new_pdu_len >> 8) & 0xFFu);
    out[5] = static_cast<uint8_t>(new_pdu_len & 0xFFu);
    return out;
}

static void* status_proxy_thread(void* raw) {
    auto* arg = static_cast<StatusProxyArg*>(raw);
    int cli = ::accept(arg->listen_fd, nullptr, nullptr);
    if (cli < 0) return nullptr;
    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { ::close(cli); return nullptr; }
    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(static_cast<uint16_t>(arg->upstream_port));
    ::inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
    if (::connect(srv, reinterpret_cast<sockaddr*>(&sin), sizeof(sin)) != 0) {
        ::close(cli); ::close(srv); return nullptr;
    }
    std::vector<uint8_t> cli_acc;
    std::vector<uint8_t> srv_acc;
    std::vector<uint8_t> srv_cmd_acc;
    std::vector<uint8_t> cli_cmd_acc;
    std::vector<uint8_t> cli_ds_acc;
    pollfd pfds[2]{};
    uint8_t buf[4096];
    auto send_all_fd = [&](int fd, const uint8_t* data, size_t len) -> bool {
        size_t off = 0;
        while (off < len) {
            ssize_t w = ::send(fd, data + off, len - off, 0);
            if (w <= 0) return false;
            off += static_cast<size_t>(w);
        }
        return true;
    };
    int open_mask = 3;
    while (open_mask == 3) {
        pfds[0].fd = cli; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = srv; pfds[1].events = POLLIN; pfds[1].revents = 0;
        if (::poll(pfds, 2, 3000) <= 0) break;
        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = ::recv(cli, buf, sizeof(buf), 0);
            if (n <= 0) {
                if (!cli_acc.empty() && !send_all_fd(srv, cli_acc.data(), cli_acc.size())) open_mask = 0;
                cli_acc.clear();
                ::shutdown(srv, SHUT_WR);
                open_mask &= ~1;
            } else {
                cli_acc.insert(cli_acc.end(), buf, buf + n);
                while (cli_acc.size() >= 6u) {
                    const uint32_t plen = (static_cast<uint32_t>(cli_acc[2]) << 24) |
                                          (static_cast<uint32_t>(cli_acc[3]) << 16) |
                                          (static_cast<uint32_t>(cli_acc[4]) << 8) |
                                          static_cast<uint32_t>(cli_acc[5]);
                    const size_t total = 6u + static_cast<size_t>(plen);
                    if (cli_acc.size() < total) break;
                    if (cli_acc[0] == 0x07u && total > 6u) {
                        const size_t raw_len = total - 6u;
                        const size_t cpy = (raw_len > sizeof(arg->observed_cli_abort_payload))
                                               ? sizeof(arg->observed_cli_abort_payload)
                                               : raw_len;
                        std::memcpy(arg->observed_cli_abort_payload, cli_acc.data() + 6u, cpy);
                        arg->observed_cli_abort_payload_len = raw_len;
                        arg->observed_cli_abort = 1;
                    }
                    if (cli_acc[0] == 0x01u && total >= 74u) {
                        std::vector<uint8_t> mod(cli_acc.begin(), cli_acc.begin() + static_cast<std::ptrdiff_t>(total));
                        if (arg->pause_before_assoc_forward && arg->sync_mu && arg->sync_cv) {
                            pthread_mutex_lock(arg->sync_mu);
                            arg->assoc_paused = 1;
                            pthread_cond_broadcast(arg->sync_cv);
                            while (!arg->release_assoc) {
                                pthread_cond_wait(arg->sync_cv, arg->sync_mu);
                            }
                            pthread_mutex_unlock(arg->sync_mu);
                        }
                        if (arg->has_override_rq_proto) {
                            mod[6] = static_cast<uint8_t>((arg->override_rq_proto >> 8) & 0xFFu);
                            mod[7] = static_cast<uint8_t>(arg->override_rq_proto & 0xFFu);
                        }
                        if (arg->has_override_rq_max_pdu) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x50u) {
                                    size_t spos = ipos + 4u;
                                    const size_t iend = ipos + 4u + static_cast<size_t>(ilen);
                                    while (spos + 4u <= iend) {
                                        const uint8_t stype = mod[spos];
                                        const uint16_t slen = static_cast<uint16_t>((static_cast<uint16_t>(mod[spos + 2u]) << 8) | mod[spos + 3u]);
                                        if (4u + static_cast<size_t>(slen) > iend - spos) break;
                                        if (stype == 0x51u && slen == 4u) {
                                            const uint32_t mv = arg->override_rq_max_pdu;
                                            mod[spos + 4u] = static_cast<uint8_t>((mv >> 24) & 0xFFu);
                                            mod[spos + 5u] = static_cast<uint8_t>((mv >> 16) & 0xFFu);
                                            mod[spos + 6u] = static_cast<uint8_t>((mv >> 8) & 0xFFu);
                                            mod[spos + 7u] = static_cast<uint8_t>(mv & 0xFFu);
                                        }
                                        spos += 4u + static_cast<size_t>(slen);
                                    }
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->rewrite_app_ctx_uid) {
                            size_t ipos = 74u;
                            const size_t nuid = std::strlen(arg->rewrite_app_ctx_uid);
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x10u) {
                                    mod.erase(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u),
                                              mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + ilen));
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u),
                                               arg->rewrite_app_ctx_uid,
                                               arg->rewrite_app_ctx_uid + nuid);
                                    mod[ipos + 2u] = static_cast<uint8_t>((nuid >> 8) & 0xFFu);
                                    mod[ipos + 3u] = static_cast<uint8_t>(nuid & 0xFFu);
                                    const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                    mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                    mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                    mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                    mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                    break;
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->rewrite_assoc_from && arg->rewrite_assoc_to && arg->rewrite_assoc_len > 0u) {
                            for (size_t k = 6u; k + arg->rewrite_assoc_len <= mod.size(); ++k) {
                                if (std::memcmp(mod.data() + k, arg->rewrite_assoc_from, arg->rewrite_assoc_len) == 0) {
                                    std::memcpy(mod.data() + k, arg->rewrite_assoc_to, arg->rewrite_assoc_len);
                                }
                            }
                        }
                        if (arg->echo_bad_assoc_to_ct) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x20u && ilen >= 8u && mod[ipos + 8u] == 0x30u) {
                                    const uint16_t alen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 10u]) << 8) | mod[ipos + 11u]);
                                    if ((alen == 17u || alen == 18u) &&
                                        ipos + 12u + alen <= mod.size() &&
                                        std::memcmp(mod.data() + ipos + 12u, "1.2.840.10008.1.1", 17u) == 0) {
                                        static const char kCtUid[26] = "1.2.840.10008.5.1.4.1.1.2";
                                        const uint16_t new_alen = (alen == 18u) ? 26u : 25u;
                                        mod.erase(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 12u),
                                                  mod.begin() + static_cast<std::ptrdiff_t>(ipos + 12u + alen));
                                        mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 12u), kCtUid, kCtUid + new_alen);
                                        const uint16_t nilen = static_cast<uint16_t>(ilen + new_alen - alen);
                                        mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                        mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                        mod[ipos + 10u] = 0x00u;
                                        mod[ipos + 11u] = static_cast<uint8_t>(new_alen);
                                        const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                        mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                        mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                        mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                        mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                        break;
                                    }
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->assoc_dup_pc_valid_first) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x20u) {
                                    static const uint8_t kRejPcItem[53] = {
                                        0x20u, 0x00u, 0x00u, 0x31u,
                                        0x01u, 0x00u, 0x00u, 0x00u,
                                        0x30u, 0x00u, 0x00u, 0x12u,
                                        '1','.','2','.','8','4','0','.','9','9','9','.','9','.','9','.','1','0',
                                        0x40u, 0x00u, 0x00u, 0x13u,
                                        '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1'
                                    };
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + ilen), kRejPcItem, kRejPcItem + sizeof(kRejPcItem));
                                    const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                    mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                    mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                    mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                    mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                    break;
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->assoc_truncate_item && mod.size() > 10u) {
                            mod.resize(mod.size() - 3u);
                            const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                            mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                            mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                            mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                            mod[5] = static_cast<uint8_t>(np & 0xFFu);
                        }
                        if (arg->assoc_nul_uid) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x20u && ilen >= 4u) {
                                    size_t spos = ipos + 8u;
                                    const size_t iend = ipos + 4u + static_cast<size_t>(ilen);
                                    bool done_nul = false;
                                    while (spos + 4u <= iend) {
                                        const uint8_t stype = mod[spos];
                                        const uint16_t slen = static_cast<uint16_t>((static_cast<uint16_t>(mod[spos + 2u]) << 8) | mod[spos + 3u]);
                                        if (4u + static_cast<size_t>(slen) > iend - spos) break;
                                        if (stype == 0x40u && slen >= 19u &&
                                            std::memcmp(mod.data() + spos + 4u, "1.2.840.10008.1.2.1", 19u) == 0) {
                                            static const uint8_t kNulSuf[4] = {0x00u, 'X', 'Y', 'Z'};
                                            const size_t ins = (slen == 19u) ? 4u : 3u;
                                            const size_t ins_at = spos + 4u + static_cast<size_t>(slen);
                                            mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ins_at),
                                                       kNulSuf + (slen == 19u ? 0u : 1u), kNulSuf + 4u);
                                            const uint16_t nslen = static_cast<uint16_t>(slen + ins);
                                            const uint16_t nilen = static_cast<uint16_t>(ilen + ins);
                                            mod[spos + 2u] = static_cast<uint8_t>((nslen >> 8) & 0xFFu);
                                            mod[spos + 3u] = static_cast<uint8_t>(nslen & 0xFFu);
                                            mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                            mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                            const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                            mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                            mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                            mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                            mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                            done_nul = true;
                                            break;
                                        }
                                        spos += 4u + static_cast<size_t>(slen);
                                    }
                                    if (done_nul) break;
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->dup_pc_assoc_rejected) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x20u) {
                                    static const uint8_t kRejPcItem[53] = {
                                        0x20u, 0x00u, 0x00u, 0x31u,
                                        0x01u, 0x00u, 0x00u, 0x00u,
                                        0x30u, 0x00u, 0x00u, 0x12u,
                                        '1','.','2','.','8','4','0','.','9','9','9','.','9','.','9','.','1','0',
                                        0x40u, 0x00u, 0x00u, 0x13u,
                                        '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1'
                                    };
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos), kRejPcItem, kRejPcItem + sizeof(kRejPcItem));
                                    const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                    mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                    mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                    mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                    mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                    break;
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->dup_rq_max_pdu) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod.size()) {
                                const uint8_t itype = mod[ipos];
                                const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                                if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                                if (itype == 0x50u) {
                                    static const uint8_t kExtraMaxPdu[8] = {
                                        0x51u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x10u, 0x00u
                                    };
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + static_cast<size_t>(ilen)),
                                               kExtraMaxPdu, kExtraMaxPdu + sizeof(kExtraMaxPdu));
                                    const uint16_t nilen = static_cast<uint16_t>(ilen + sizeof(kExtraMaxPdu));
                                    mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                    mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                    const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                    mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                    mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                    mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                    mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                    break;
                                }
                                ipos += 4u + static_cast<size_t>(ilen);
                            }
                        }
                        if (arg->shrink_rq_to_67) {
                            mod.resize(6u + 67u);
                            mod[2] = 0u; mod[3] = 0u; mod[4] = 0u; mod[5] = 67u;
                            arg->shrink_rq_to_67 = 0;
                        }
                        if (!send_all_fd(srv, mod.data(), mod.size())) { open_mask = 0; break; }
                    } else if (cli_acc[0] == 0x04u) {
                        arg->cli_pdata_count++;
                        if (static_cast<size_t>(plen) > arg->max_cli_pdata_plen) {
                            arg->max_cli_pdata_plen = static_cast<size_t>(plen);
                        }
                        {
                            size_t spos = 6u;
                            while (spos + 6u <= total) {
                                const uint32_t pdv_len = (static_cast<uint32_t>(cli_acc[spos]) << 24) |
                                                         (static_cast<uint32_t>(cli_acc[spos + 1u]) << 16) |
                                                         (static_cast<uint32_t>(cli_acc[spos + 2u]) << 8) |
                                                         static_cast<uint32_t>(cli_acc[spos + 3u]);
                                spos += 4u;
                                if (pdv_len < 2u || static_cast<size_t>(pdv_len) > total - spos) break;
                                const uint8_t ctrl = cli_acc[spos + 1u];
                                const size_t pay_len = static_cast<size_t>(pdv_len) - 2u;
                                if (pay_len > arg->max_cli_pdv_payload_len) arg->max_cli_pdv_payload_len = pay_len;
                                if ((pay_len & 1u) != 0u) arg->saw_odd_cli_pdv_payload = 1;
                                if (arg->capture_cstore_uids && pay_len > 0u) {
                                    if ((ctrl & 0x01u) != 0u && cli_cmd_acc.size() + pay_len <= 4096u) {
                                        cli_cmd_acc.insert(cli_cmd_acc.end(),
                                                           cli_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u),
                                                           cli_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u + pay_len));
                                    } else if ((ctrl & 0x01u) == 0u && cli_ds_acc.size() + pay_len <= 4096u) {
                                        cli_ds_acc.insert(cli_ds_acc.end(),
                                                          cli_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u),
                                                          cli_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u + pay_len));
                                    }
                                }
                                spos += static_cast<size_t>(pdv_len);
                            }
                            if (arg->capture_cstore_uids) {
                                for (size_t k = 0u; k + 8u <= cli_cmd_acc.size();) {
                                    const uint16_t cg = static_cast<uint16_t>(cli_cmd_acc[k] | (static_cast<uint16_t>(cli_cmd_acc[k + 1u]) << 8));
                                    const uint16_t ce = static_cast<uint16_t>(cli_cmd_acc[k + 2u] | (static_cast<uint16_t>(cli_cmd_acc[k + 3u]) << 8));
                                    const uint32_t cvl = static_cast<uint32_t>(cli_cmd_acc[k + 4u]) | (static_cast<uint32_t>(cli_cmd_acc[k + 5u]) << 8) |
                                                         (static_cast<uint32_t>(cli_cmd_acc[k + 6u]) << 16) | (static_cast<uint32_t>(cli_cmd_acc[k + 7u]) << 24);
                                    if (8u + static_cast<size_t>(cvl) > cli_cmd_acc.size() - k) break;
                                    if (cg == 0x0000u && (ce == 0x0002u || ce == 0x1000u) && cvl < 80u) {
                                        char* dst = (ce == 0x0002u) ? arg->cap_cmd_cls : arg->cap_cmd_inst;
                                        size_t ul = static_cast<size_t>(cvl);
                                        std::memcpy(dst, cli_cmd_acc.data() + k + 8u, ul);
                                        while (ul > 0u && (dst[ul - 1u] == '\0' || dst[ul - 1u] == ' ')) --ul;
                                        dst[ul] = '\0';
                                        if (ce == 0x0002u) arg->found_cap_cmd_cls = 1;
                                        else arg->found_cap_cmd_inst = 1;
                                    }
                                    k += 8u + static_cast<size_t>(cvl);
                                }
                                for (size_t k = 0u; k + 8u <= cli_ds_acc.size();) {
                                    const uint16_t dg = static_cast<uint16_t>(cli_ds_acc[k] | (static_cast<uint16_t>(cli_ds_acc[k + 1u]) << 8));
                                    const uint16_t de = static_cast<uint16_t>(cli_ds_acc[k + 2u] | (static_cast<uint16_t>(cli_ds_acc[k + 3u]) << 8));
                                    const char vr0 = static_cast<char>(cli_ds_acc[k + 4u]), vr1 = static_cast<char>(cli_ds_acc[k + 5u]);
                                    size_t hdr_sz = 8u;
                                    uint32_t dvl = static_cast<uint32_t>(cli_ds_acc[k + 6u] | (static_cast<uint16_t>(cli_ds_acc[k + 7u]) << 8));
                                    if ((vr0 == 'O' && (vr1 == 'B' || vr1 == 'W' || vr1 == 'F' || vr1 == 'D' || vr1 == 'L')) ||
                                        (vr0 == 'S' && vr1 == 'Q') || (vr0 == 'U' && (vr1 == 'C' || vr1 == 'N' || vr1 == 'R' || vr1 == 'T'))) {
                                        if (k + 12u > cli_ds_acc.size()) break;
                                        hdr_sz = 12u;
                                        dvl = static_cast<uint32_t>(cli_ds_acc[k + 8u]) | (static_cast<uint32_t>(cli_ds_acc[k + 9u]) << 8) |
                                              (static_cast<uint32_t>(cli_ds_acc[k + 10u]) << 16) | (static_cast<uint32_t>(cli_ds_acc[k + 11u]) << 24);
                                    }
                                    if (dvl == 0xFFFFFFFFu || hdr_sz + static_cast<size_t>(dvl) > cli_ds_acc.size() - k) break;
                                    if (dg == 0x0008u && (de == 0x0016u || de == 0x0018u) && hdr_sz == 8u && dvl < 80u) {
                                        char* dst = (de == 0x0016u) ? arg->cap_ds_cls : arg->cap_ds_inst;
                                        size_t ul = static_cast<size_t>(dvl);
                                        std::memcpy(dst, cli_ds_acc.data() + k + 8u, ul);
                                        while (ul > 0u && (dst[ul - 1u] == '\0' || dst[ul - 1u] == ' ')) --ul;
                                        dst[ul] = '\0';
                                        if (de == 0x0016u) arg->found_cap_ds_cls = 1;
                                        else arg->found_cap_ds_inst = 1;
                                    }
                                    k += hdr_sz + static_cast<size_t>(dvl);
                                }
                            }
                        }
                        if (arg->malformed_pdata_after_assoc) {
                            static const uint8_t kMalformedPdata[11] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x05u,
                                0x00u, 0x00u, 0x00u, 0x01u, 0x01u
                            };
                            if (!send_all_fd(srv, kMalformedPdata, sizeof(kMalformedPdata))) { open_mask = 0; break; }
                            arg->malformed_pdata_after_assoc = 0;
                        } else if (arg->send_zero_len_pdata_after_assoc) {
                            static const uint8_t kZeroPdata[6] = {0x04u, 0x00u, 0u, 0u, 0u, 0u};
                            if (!send_all_fd(srv, kZeroPdata, sizeof(kZeroPdata))) { open_mask = 0; break; }
                            arg->send_zero_len_pdata_after_assoc = 0;
                        } else if (arg->send_oversized_pdata_header_16385) {
                            static const uint8_t kOver16385Hdr[22] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x40u, 0x01u,
                                0x00u, 0x00u, 0x00u, 0x0Cu, 0x01u, 0x03u,
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
                            };
                            if (!send_all_fd(srv, kOver16385Hdr, sizeof(kOver16385Hdr))) { open_mask = 0; break; }
                            arg->send_oversized_pdata_header_16385 = 0;
                        } else if (arg->inject_srv_release_rq_on_pdata) {
                            static const uint8_t kRelRqToCli[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0u, 0u, 0u, 0u
                            };
                            if (!send_all_fd(cli, kRelRqToCli, sizeof(kRelRqToCli))) { open_mask = 0; break; }
                            arg->inject_srv_release_rq_on_pdata = 0;
                        } else {
                        const auto mod = rebuild_pdata_pdu(cli_acc.data(), total, false, arg);
                        if (mod.empty() || !send_all_fd(srv, mod.data(), mod.size())) { open_mask = 0; break; }
                        if (arg->req_release_mid_cmd) {
                            static const uint8_t kRelRq[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u
                            };
                            if (!send_all_fd(srv, kRelRq, sizeof(kRelRq))) { open_mask = 0; break; }
                        } else if (arg->req_echo_declare_empty_ds) {
                            static const uint8_t kEmptyDsPdu[12] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x06u,
                                0x00u, 0x00u, 0x00u, 0x02u, 0x01u, 0x02u
                            };
                            if (!send_all_fd(srv, kEmptyDsPdu, sizeof(kEmptyDsPdu))) { open_mask = 0; break; }
                        }
                        }
                    } else if (cli_acc[0] == 0x05u) {
                        arg->observed_cli_release_rq = 1;
                        if (arg->bad_release_rq_mode == 1) {
                            static const uint8_t kBadRelShort[11] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x05u,
                                0x00u, 0x00u, 0x00u, 0x00u, 0x01u
                            };
                            if (!send_all_fd(srv, kBadRelShort, sizeof(kBadRelShort))) { open_mask = 0; break; }
                        } else if (arg->bad_release_rq_mode == 2) {
                            static const uint8_t kBadRelNonZero[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u,
                                0x00u, 0x00u, 0x00u, 0x01u
                            };
                            if (!send_all_fd(srv, kBadRelNonZero, sizeof(kBadRelNonZero))) { open_mask = 0; break; }
                        } else if (!send_all_fd(srv, cli_acc.data(), total)) {
                            open_mask = 0;
                            break;
                        }
                    } else if (!send_all_fd(srv, cli_acc.data(), total)) {
                        open_mask = 0;
                        break;
                    }
                    cli_acc.erase(cli_acc.begin(), cli_acc.begin() + static_cast<std::ptrdiff_t>(total));
                }
            }
        }
        if (pfds[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = ::recv(srv, buf, sizeof(buf), 0);
            if (n <= 0) {
                if (!srv_acc.empty() && !send_all_fd(cli, srv_acc.data(), srv_acc.size())) open_mask = 0;
                srv_acc.clear();
                ::shutdown(cli, SHUT_WR);
                open_mask &= ~2;
            } else {
                srv_acc.insert(srv_acc.end(), buf, buf + n);
                while (srv_acc.size() >= 6u) {
                    const uint32_t plen = (static_cast<uint32_t>(srv_acc[2]) << 24) |
                                          (static_cast<uint32_t>(srv_acc[3]) << 16) |
                                          (static_cast<uint32_t>(srv_acc[4]) << 8) |
                                          static_cast<uint32_t>(srv_acc[5]);
                    const size_t total = 6u + static_cast<size_t>(plen);
                    if (srv_acc.size() < total) break;
                    arg->observed_srv_pdu_type = srv_acc[0];
                    if ((srv_acc[0] == 0x03u || srv_acc[0] == 0x07u) && total > 6u) {
                        const size_t raw_len = total - 6u;
                        const size_t cpy = (raw_len > sizeof(arg->observed_srv_pdu_payload))
                                               ? sizeof(arg->observed_srv_pdu_payload)
                                               : raw_len;
                        std::memcpy(arg->observed_srv_pdu_payload, srv_acc.data() + 6u, cpy);
                        arg->observed_srv_pdu_payload_len = raw_len;
                    }
                    if (srv_acc[0] == 0x02u && arg->delay_ac_ms > 0) {
                        (void)::poll(nullptr, 0, arg->delay_ac_ms);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->has_override_ac_proto) {
                        srv_acc[6] = static_cast<uint8_t>((arg->override_ac_proto >> 8) & 0xFFu);
                        srv_acc[7] = static_cast<uint8_t>(arg->override_ac_proto & 0xFFu);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->has_override_ac_max_pdu) {
                        size_t ipos = 74u;
                        while (ipos + 4u <= total) {
                            const uint8_t itype = srv_acc[ipos];
                            const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(srv_acc[ipos + 2u]) << 8) | srv_acc[ipos + 3u]);
                            if (4u + static_cast<size_t>(ilen) > total - ipos) break;
                            if (itype == 0x50u) {
                                size_t spos = ipos + 4u;
                                const size_t iend = ipos + 4u + static_cast<size_t>(ilen);
                                while (spos + 4u <= iend) {
                                    const uint8_t stype = srv_acc[spos];
                                    const uint16_t slen = static_cast<uint16_t>((static_cast<uint16_t>(srv_acc[spos + 2u]) << 8) | srv_acc[spos + 3u]);
                                    if (4u + static_cast<size_t>(slen) > iend - spos) break;
                                    if (stype == 0x51u && slen == 4u) {
                                        const uint32_t mv = arg->override_ac_max_pdu;
                                        srv_acc[spos + 4u] = static_cast<uint8_t>((mv >> 24) & 0xFFu);
                                        srv_acc[spos + 5u] = static_cast<uint8_t>((mv >> 16) & 0xFFu);
                                        srv_acc[spos + 6u] = static_cast<uint8_t>((mv >> 8) & 0xFFu);
                                        srv_acc[spos + 7u] = static_cast<uint8_t>(mv & 0xFFu);
                                    }
                                    spos += 4u + static_cast<size_t>(slen);
                                }
                            }
                            ipos += 4u + static_cast<size_t>(ilen);
                        }
                    }
                    if (srv_acc[0] == 0x04u && arg->delay_rsp_ms > 0) {
                        (void)::poll(nullptr, 0, arg->delay_rsp_ms);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->ac_dup_pc1_rejected) {
                        std::vector<uint8_t> mod(srv_acc.begin(), srv_acc.begin() + static_cast<std::ptrdiff_t>(total));
                        size_t ipos = 74u;
                        while (ipos + 4u <= mod.size()) {
                            const uint8_t itype = mod[ipos];
                            const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                            if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                            if (itype == 0x21u) {
                                uint8_t extra_pc[29] = {
                                    0x21u, 0x00u, 0x00u, 0x19u,
                                    0x01u, 0x00u, 0x03u, 0x00u,
                                    0x40u, 0x00u, 0x00u, 0x11u,
                                    '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2'
                                };
                                if (arg->ac_dup_pc1_rejected == 2) {
                                    extra_pc[4] = 0x03u;
                                    extra_pc[6] = 0x00u;
                                } else if (arg->ac_dup_pc1_rejected == 3) {
                                    extra_pc[4] = 0x03u;
                                    extra_pc[6] = 0x03u;
                                }
                                mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + static_cast<size_t>(ilen)),
                                           extra_pc, extra_pc + sizeof(extra_pc));
                                const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                break;
                            }
                            ipos += 4u + static_cast<size_t>(ilen);
                        }
                        if (!send_all_fd(cli, mod.data(), mod.size())) { open_mask = 0; break; }
                    } else if (srv_acc[0] == 0x02u && total >= 74u && arg->ac_ts_mode > 0) {
                        std::vector<uint8_t> mod(srv_acc.begin(), srv_acc.begin() + static_cast<std::ptrdiff_t>(total));
                        size_t ipos = 74u;
                        while (ipos + 4u <= mod.size()) {
                            const uint8_t itype = mod[ipos];
                            const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                            if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                            if (itype == 0x21u && ilen >= 4u && mod[ipos + 4u] == 1u) {
                                if (arg->ac_ts_mode == 1) {
                                    static const uint8_t kDupTs[21] = {
                                        0x40u, 0x00u, 0x00u, 0x11u,
                                        '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2'
                                    };
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + static_cast<size_t>(ilen)),
                                               kDupTs, kDupTs + sizeof(kDupTs));
                                    const uint16_t nilen = static_cast<uint16_t>(ilen + sizeof(kDupTs));
                                    mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                    mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                } else if (arg->ac_ts_mode == 2) {
                                    std::vector<uint8_t> over_ts(69u, static_cast<uint8_t>('1'));
                                    over_ts[0] = 0x40u; over_ts[1] = 0x00u;
                                    over_ts[2] = 0x00u; over_ts[3] = 0x41u;
                                    std::memcpy(over_ts.data() + 4u, "1.2.", 4u);
                                    mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + static_cast<size_t>(ilen)),
                                               over_ts.begin(), over_ts.end());
                                    const uint16_t nilen = static_cast<uint16_t>(ilen + over_ts.size());
                                    mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                    mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                } else if (arg->ac_ts_mode == 3) {
                                    size_t spos = ipos + 8u;
                                    const size_t item_end = ipos + 4u + static_cast<size_t>(ilen);
                                    while (spos + 4u <= item_end) {
                                        const uint8_t stype = mod[spos];
                                        const uint16_t slen = static_cast<uint16_t>((static_cast<uint16_t>(mod[spos + 2u]) << 8) | mod[spos + 3u]);
                                        if (4u + static_cast<size_t>(slen) > item_end - spos) break;
                                        if (stype == 0x40u) {
                                            static const uint8_t kNulBad[4] = {0x00u, 'B', 'A', 'D'};
                                            mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(spos + 4u + static_cast<size_t>(slen)),
                                                       kNulBad, kNulBad + 4u);
                                            const uint16_t nslen = static_cast<uint16_t>(slen + 4u);
                                            const uint16_t nilen = static_cast<uint16_t>(ilen + 4u);
                                            mod[spos + 2u] = static_cast<uint8_t>((nslen >> 8) & 0xFFu);
                                            mod[spos + 3u] = static_cast<uint8_t>(nslen & 0xFFu);
                                            mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                            mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                            break;
                                        }
                                        spos += 4u + static_cast<size_t>(slen);
                                    }
                                } else if (arg->ac_ts_mode == 4 || arg->ac_ts_mode == 5) {
                                    size_t spos = ipos + 8u;
                                    const size_t item_end = ipos + 4u + static_cast<size_t>(ilen);
                                    while (spos + 4u <= item_end) {
                                        const uint8_t stype = mod[spos];
                                        const uint16_t slen = static_cast<uint16_t>((static_cast<uint16_t>(mod[spos + 2u]) << 8) | mod[spos + 3u]);
                                        if (4u + static_cast<size_t>(slen) > item_end - spos) break;
                                        if (stype == 0x40u) {
                                            const uint16_t new_slen = (arg->ac_ts_mode == 4) ? 65u : 0u;
                                            mod.erase(mod.begin() + static_cast<std::ptrdiff_t>(spos + 4u),
                                                      mod.begin() + static_cast<std::ptrdiff_t>(spos + 4u + static_cast<size_t>(slen)));
                                            if (arg->ac_ts_mode == 4) {
                                                std::vector<uint8_t> repl(65u, static_cast<uint8_t>(' '));
                                                std::memcpy(repl.data(), "1.2.840.10008.1.2", 17u);
                                                mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(spos + 4u),
                                                           repl.begin(), repl.end());
                                            }
                                            const uint16_t nilen = static_cast<uint16_t>(
                                                static_cast<int>(ilen) + static_cast<int>(new_slen) - static_cast<int>(slen));
                                            mod[spos + 2u] = static_cast<uint8_t>((new_slen >> 8) & 0xFFu);
                                            mod[spos + 3u] = static_cast<uint8_t>(new_slen & 0xFFu);
                                            mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                            mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                            break;
                                        }
                                        spos += 4u + static_cast<size_t>(slen);
                                    }
                                }
                                const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                break;
                            }
                            ipos += 4u + static_cast<size_t>(ilen);
                        }
                        if (!send_all_fd(cli, mod.data(), mod.size())) { open_mask = 0; break; }
                    } else if (srv_acc[0] == 0x02u && total >= 74u && arg->dup_ac_max_pdu) {
                        std::vector<uint8_t> mod(srv_acc.begin(), srv_acc.begin() + static_cast<std::ptrdiff_t>(total));
                        size_t ipos = 74u;
                        while (ipos + 4u <= mod.size()) {
                            const uint8_t itype = mod[ipos];
                            const uint16_t ilen = static_cast<uint16_t>((static_cast<uint16_t>(mod[ipos + 2u]) << 8) | mod[ipos + 3u]);
                            if (4u + static_cast<size_t>(ilen) > mod.size() - ipos) break;
                            if (itype == 0x50u) {
                                static const uint8_t kExtraMaxPdu[8] = {
                                    0x51u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x10u, 0x00u
                                };
                                mod.insert(mod.begin() + static_cast<std::ptrdiff_t>(ipos + 4u + static_cast<size_t>(ilen)),
                                           kExtraMaxPdu, kExtraMaxPdu + sizeof(kExtraMaxPdu));
                                const uint16_t nilen = static_cast<uint16_t>(ilen + sizeof(kExtraMaxPdu));
                                mod[ipos + 2u] = static_cast<uint8_t>((nilen >> 8) & 0xFFu);
                                mod[ipos + 3u] = static_cast<uint8_t>(nilen & 0xFFu);
                                const uint32_t np = static_cast<uint32_t>(mod.size() - 6u);
                                mod[2] = static_cast<uint8_t>((np >> 24) & 0xFFu);
                                mod[3] = static_cast<uint8_t>((np >> 16) & 0xFFu);
                                mod[4] = static_cast<uint8_t>((np >> 8) & 0xFFu);
                                mod[5] = static_cast<uint8_t>(np & 0xFFu);
                                break;
                            }
                            ipos += 4u + static_cast<size_t>(ilen);
                        }
                        if (!send_all_fd(cli, mod.data(), mod.size())) { open_mask = 0; break; }
                    } else if (srv_acc[0] == 0x04u) {
                        arg->srv_pdata_count++;
                        if (static_cast<size_t>(plen) > arg->max_srv_pdata_plen) {
                            arg->max_srv_pdata_plen = static_cast<size_t>(plen);
                        }
                        {
                            size_t spos = 6u;
                            bool last_cmd = false;
                            while (spos + 6u <= total) {
                                const uint32_t pdv_len = (static_cast<uint32_t>(srv_acc[spos]) << 24) |
                                                         (static_cast<uint32_t>(srv_acc[spos + 1u]) << 16) |
                                                         (static_cast<uint32_t>(srv_acc[spos + 2u]) << 8) |
                                                         static_cast<uint32_t>(srv_acc[spos + 3u]);
                                spos += 4u;
                                if (pdv_len < 2u || static_cast<size_t>(pdv_len) > total - spos) break;
                                const uint8_t ctrl = srv_acc[spos + 1u];
                                const size_t pay_len = static_cast<size_t>(pdv_len) - 2u;
                                if ((pay_len & 1u) != 0u) arg->saw_odd_srv_pdv_payload = 1;
                                if ((ctrl & 0x01u) != 0u) {
                                    if (pay_len > 0u && srv_cmd_acc.size() + pay_len <= 65536u) {
                                        srv_cmd_acc.insert(
                                            srv_cmd_acc.end(),
                                            srv_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u),
                                            srv_acc.begin() + static_cast<std::ptrdiff_t>(spos + 2u + pay_len));
                                    }
                                    if ((ctrl & 0x02u) != 0u) last_cmd = true;
                                }
                                spos += static_cast<size_t>(pdv_len);
                            }
                            for (size_t i = 0u; i + 10u <= srv_cmd_acc.size(); ++i) {
                                if (srv_cmd_acc[i] == 0x00u && srv_cmd_acc[i + 1u] == 0x00u &&
                                    srv_cmd_acc[i + 2u] == 0x00u && srv_cmd_acc[i + 3u] == 0x09u &&
                                    srv_cmd_acc[i + 4u] == 0x02u && srv_cmd_acc[i + 5u] == 0x00u &&
                                    srv_cmd_acc[i + 6u] == 0x00u && srv_cmd_acc[i + 7u] == 0x00u) {
                                    arg->observed_status = static_cast<uint16_t>(
                                        srv_cmd_acc[i + 8u] | (static_cast<uint16_t>(srv_cmd_acc[i + 9u]) << 8));
                                    arg->found_status = 1;
                                    break;
                                }
                            }
                            if (last_cmd) srv_cmd_acc.clear();
                        }
                        const auto mod = rebuild_pdata_pdu(srv_acc.data(), total, true, arg);
                        if (mod.empty() || !send_all_fd(cli, mod.data(), mod.size())) { open_mask = 0; break; }
                        if (arg->rsp_append_dummy_ds) {
                            static const uint8_t kDummyDsPdu[24] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x12u,
                                0x00u, 0x00u, 0x00u, 0x0Eu,
                                0x01u, 0x02u,
                                0x10u, 0x00u, 0x10u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u,
                                'B', 'A', 'D', ' '
                            };
                            if (!send_all_fd(cli, kDummyDsPdu, sizeof(kDummyDsPdu))) { open_mask = 0; break; }
                        }
                    } else if (!send_all_fd(cli, srv_acc.data(), total)) {
                        open_mask = 0;
                        break;
                    }
                    srv_acc.erase(srv_acc.begin(), srv_acc.begin() + static_cast<std::ptrdiff_t>(total));
                }
            }
        }
    }
    ::close(srv);
    ::close(cli);
    return nullptr;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    if (std::strcmp(salus_rt_pacs_backend_name(), "kcenon::pacs+pacs_bridge") != 0) return 2;
    const char* store_dir = argv[1];
    int32_t srv = salus_rt_dimse_store_scp_start_bind("127.0.0.1", "KC_STR", 0, store_dir);
    if (srv < 1) return 3;
    int32_t port = salus_rt_dimse_scp_port(srv);
    if (port < 1) return 4;

    int32_t ds = salus_rt_dicom_new();
    if (ds < 1) return 5;
    if (salus_rt_dicom_set_tag(ds, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 6;
    if (salus_rt_dicom_set_tag(ds, "00080018", "UI", "1.2.840.999.1.726") != SALUS_PACS_OK) return 7;
    if (salus_rt_dicom_set_tag(ds, "00100010", "PN", "Kim^Live") != SALUS_PACS_OK) return 8;
    if (salus_rt_dimse_c_store("127.0.0.1", port, "KC_SCU", "KC_STR", ds, 3000) != SALUS_PACS_OK) return 9;
    if (salus_rt_dimse_scp_received_count(srv) != 1) return 10;
    // Idempotent identical resend succeeds (with parent-dir fsync).
    if (salus_rt_dimse_c_store("127.0.0.1", port, "KC_SCU", "KC_STR", ds, 3000) != SALUS_PACS_OK) return 11;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 12;

    // Different content under same SOP UID must return 0xC001 without overwriting stored file.
    int32_t ds_conflict = salus_rt_dicom_new();
    if (ds_conflict < 1) return 13;
    if (salus_rt_dicom_set_tag(ds_conflict, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 14;
    if (salus_rt_dicom_set_tag(ds_conflict, "00080018", "UI", "1.2.840.999.1.726") != SALUS_PACS_OK) return 15;
    if (salus_rt_dicom_set_tag(ds_conflict, "00100010", "PN", "Conflict^Live") != SALUS_PACS_OK) return 16;
    uint16_t proxy_port = 0;
    int proxy_fd = open_loopback_proxy_listener(&proxy_port);
    if (proxy_fd < 0) return 17;
    StatusProxyArg px{port, proxy_fd, 0, 0};
    pthread_t px_th;
    if (::pthread_create(&px_th, nullptr, status_proxy_thread, &px) != 0) return 18;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port), "KC_SCU", "KC_STR", ds_conflict, 3000) == SALUS_PACS_OK) return 19;
    ::pthread_join(px_th, nullptr);
    ::close(proxy_fd);
    if (!px.found_status || px.observed_status != 0xC001u) return 20;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 21;
    (void)salus_rt_dicom_free(ds_conflict);

    char stored_dcm[1024];
    std::snprintf(stored_dcm, sizeof(stored_dcm), "%s/1.2.840.999.1.726.dcm", store_dir);
    int32_t ds_readback = salus_rt_dicom_read_part10(stored_dcm);
    if (ds_readback < 1) return 22;
    const char* kept_name = salus_rt_dicom_get_tag(ds_readback, "00100010");
    if (!kept_name || std::strcmp(kept_name, "Kim^Live") != 0) return 23;
    (void)salus_rt_dicom_free(ds_readback);

    // Pre-existing symlink target must fail with 0xA700 (not 0xC001) and leave target untouched.
    char sym_target[1024], sym_link[1024];
    std::snprintf(sym_target, sizeof(sym_target), "%s/sentinel.txt", store_dir);
    std::snprintf(sym_link, sizeof(sym_link), "%s/1.2.840.999.1.727.dcm", store_dir);
    FILE* sf = std::fopen(sym_target, "wb");
    if (!sf) return 24;
    std::fwrite("SENTINEL", 1, 8, sf);
    std::fclose(sf);
    if (::symlink(sym_target, sym_link) != 0) return 25;

    int32_t ds_sym = salus_rt_dicom_new();
    if (ds_sym < 1) return 26;
    if (salus_rt_dicom_set_tag(ds_sym, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 27;
    if (salus_rt_dicom_set_tag(ds_sym, "00080018", "UI", "1.2.840.999.1.727") != SALUS_PACS_OK) return 28;
    if (salus_rt_dicom_set_tag(ds_sym, "00100010", "PN", "Sym^Live") != SALUS_PACS_OK) return 29;
    uint16_t proxy_port2 = 0;
    int proxy_fd2 = open_loopback_proxy_listener(&proxy_port2);
    if (proxy_fd2 < 0) return 30;
    StatusProxyArg px2{port, proxy_fd2, 0, 0};
    pthread_t px_th2;
    if (::pthread_create(&px_th2, nullptr, status_proxy_thread, &px2) != 0) return 31;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port2), "KC_SCU", "KC_STR", ds_sym, 3000) == SALUS_PACS_OK) return 32;
    ::pthread_join(px_th2, nullptr);
    ::close(proxy_fd2);
    (void)salus_rt_dicom_free(ds_sym);
    if (!px2.found_status || px2.observed_status != 0xA700u) return 33;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 34;

    FILE* sf_chk = std::fopen(sym_target, "rb");
    if (!sf_chk) return 35;
    char sbuf[16];
    size_t sr = std::fread(sbuf, 1, sizeof(sbuf), sf_chk);
    std::fclose(sf_chk);
    if (sr != 8 || std::memcmp(sbuf, "SENTINEL", 8) != 0) return 36;

    // Dataset (0008,0018) SOP Instance UID != command Affected SOP Instance UID -> 0xA900, neither path written.
    int32_t ds_mis_inst = salus_rt_dicom_new();
    if (ds_mis_inst < 1) return 38;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 39;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00080018", "UI", "1.2.840.999.1.728") != SALUS_PACS_OK) return 40;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00100010", "PN", "Mis^Inst") != SALUS_PACS_OK) return 41;
    uint16_t proxy_port3 = 0;
    int proxy_fd3 = open_loopback_proxy_listener(&proxy_port3);
    if (proxy_fd3 < 0) return 42;
    StatusProxyArg px3{port, proxy_fd3, 0, 0, "1.2.840.999.1.728", "1.2.840.999.1.999"};
    pthread_t px_th3;
    if (::pthread_create(&px_th3, nullptr, status_proxy_thread, &px3) != 0) return 43;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port3), "KC_SCU", "KC_STR", ds_mis_inst, 3000) == SALUS_PACS_OK) return 44;
    ::pthread_join(px_th3, nullptr);
    ::close(proxy_fd3);
    (void)salus_rt_dicom_free(ds_mis_inst);
    if (!px3.found_status || px3.observed_status != 0xA900u) return 45;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 46;
    char mis_a[1024], mis_b[1024];
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.728.dcm", store_dir);
    std::snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.999.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 47; }
    if (FILE* f = std::fopen(mis_b, "rb")) { std::fclose(f); return 48; }

    // Dataset (0008,0016) SOP Class UID != command Affected SOP Class UID -> 0xA900, not written.
    int32_t ds_mis_cls = salus_rt_dicom_new();
    if (ds_mis_cls < 1) return 49;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 50;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00080018", "UI", "1.2.840.999.1.730") != SALUS_PACS_OK) return 51;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00100010", "PN", "Mis^Cls") != SALUS_PACS_OK) return 52;
    uint16_t proxy_port4 = 0;
    int proxy_fd4 = open_loopback_proxy_listener(&proxy_port4);
    if (proxy_fd4 < 0) return 53;
    StatusProxyArg px4{port, proxy_fd4, 0, 0, "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4"};
    pthread_t px_th4;
    if (::pthread_create(&px_th4, nullptr, status_proxy_thread, &px4) != 0) return 54;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port4), "KC_SCU", "KC_STR", ds_mis_cls, 3000) == SALUS_PACS_OK) return 55;
    ::pthread_join(px_th4, nullptr);
    ::close(proxy_fd4);
    (void)salus_rt_dicom_free(ds_mis_cls);
    if (!px4.found_status || px4.observed_status != 0xA900u) return 56;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 57;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.730.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 58; }

    // Embedded NUL in dataset SOP Instance UID ("1.2.840.999.1\0BAD") vs command ("1.2.840.999.1") -> 0xA900, not written.
    int32_t ds_nul_uid = salus_rt_dicom_new();
    if (ds_nul_uid < 1) return 59;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 60;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00080018", "UI", "1.2.840.999.1.732") != SALUS_PACS_OK) return 61;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00100010", "PN", "Nul^Live") != SALUS_PACS_OK) return 62;
    uint16_t proxy_port5 = 0;
    int proxy_fd5 = open_loopback_proxy_listener(&proxy_port5);
    if (proxy_fd5 < 0) return 63;
    StatusProxyArg px5{
        port, proxy_fd5, 0, 0,
        "1.2.840.999.1.732", "1.2.840.999.1\0BAD", 17,
        "1.2.840.999.1.732", "1.2.840.999.1\0\0\0\0", 17
    };
    pthread_t px_th5;
    if (::pthread_create(&px_th5, nullptr, status_proxy_thread, &px5) != 0) return 64;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port5), "KC_SCU", "KC_STR", ds_nul_uid, 3000) == SALUS_PACS_OK) return 65;
    ::pthread_join(px_th5, nullptr);
    ::close(proxy_fd5);
    (void)salus_rt_dicom_free(ds_nul_uid);
    if (!px5.found_status || px5.observed_status != 0xA900u) return 66;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 67;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.dcm", store_dir);
    std::snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.732.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 68; }
    if (FILE* f = std::fopen(mis_b, "rb")) { std::fclose(f); return 69; }

    // Non-UI VR (Explicit-VR 'UN') on (0008,0018) SOP Instance UID -> 0xA900, not written.
    int32_t ds_un_uid = salus_rt_dicom_new();
    if (ds_un_uid < 1) return 70;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 71;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00080018", "UI", "1.2.840.999.1.734") != SALUS_PACS_OK) return 72;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00100010", "PN", "Un^Live") != SALUS_PACS_OK) return 73;
    uint16_t proxy_port6 = 0;
    int proxy_fd6 = open_loopback_proxy_listener(&proxy_port6);
    if (proxy_fd6 < 0) return 74;
    const char un_src[27] = "\x08\x00\x18\x00UI\x12\x00" "1.2.840.999.1.734";
    const char un_dst[27] = "\x08\x00\x18\x00UN\x00\x00\x0e\x00\x00\x00" "1.2.840.999.99";
    StatusProxyArg px6{
        port, proxy_fd6, 0, 0,
        un_src, un_dst, 26,
        nullptr, nullptr, 0
    };
    pthread_t px_th6;
    if (::pthread_create(&px_th6, nullptr, status_proxy_thread, &px6) != 0) return 75;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port6), "KC_SCU", "KC_STR", ds_un_uid, 3000) == SALUS_PACS_OK) return 76;
    ::pthread_join(px_th6, nullptr);
    ::close(proxy_fd6);
    (void)salus_rt_dicom_free(ds_un_uid);
    if (!px6.found_status || px6.observed_status != 0xA900u) return 77;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 78;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.734.dcm", store_dir);
    std::snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.99.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 79; }
    if (FILE* f = std::fopen(mis_b, "rb")) { std::fclose(f); return 80; }

    // Matching command + dataset SOP Class UID (MR) on CT-negotiated Presentation Context -> 0x0122.
    int32_t ds_pc_mis = salus_rt_dicom_new();
    if (ds_pc_mis < 1) return 81;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 82;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00080018", "UI", "1.2.840.999.1.736") != SALUS_PACS_OK) return 83;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00100010", "PN", "Pc^Live") != SALUS_PACS_OK) return 84;
    uint16_t proxy_port7 = 0;
    int proxy_fd7 = open_loopback_proxy_listener(&proxy_port7);
    if (proxy_fd7 < 0) return 85;
    StatusProxyArg px7{
        port, proxy_fd7, 0, 0,
        "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4", 26,
        "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4", 26
    };
    pthread_t px_th7;
    if (::pthread_create(&px_th7, nullptr, status_proxy_thread, &px7) != 0) return 86;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port7), "KC_SCU", "KC_STR", ds_pc_mis, 3000) == SALUS_PACS_OK) return 87;
    ::pthread_join(px_th7, nullptr);
    ::close(proxy_fd7);
    (void)salus_rt_dicom_free(ds_pc_mis);
    if (!px7.found_status || px7.observed_status != 0x0122u) return 88;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 89;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.736.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 90; }

    // Duplicate top-level (0008,0018) SOP Instance UID element (mismatch then match) -> 0xA900.
    int32_t ds_dup_uid = salus_rt_dicom_new();
    if (ds_dup_uid < 1) return 91;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080014", "UI", "1.2.840.999.1.999") != SALUS_PACS_OK) return 92;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 93;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080018", "UI", "1.2.840.999.1.738") != SALUS_PACS_OK) return 94;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00100010", "PN", "Dup^Live") != SALUS_PACS_OK) return 95;
    uint16_t proxy_port8 = 0;
    int proxy_fd8 = open_loopback_proxy_listener(&proxy_port8);
    if (proxy_fd8 < 0) return 96;
    StatusProxyArg px8{
        port, proxy_fd8, 0, 0,
        "\x08\x00\x14\x00UI", "\x08\x00\x18\x00UI", 6,
        nullptr, nullptr, 0
    };
    pthread_t px_th8;
    if (::pthread_create(&px_th8, nullptr, status_proxy_thread, &px8) != 0) return 97;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port8), "KC_SCU", "KC_STR", ds_dup_uid, 3000) == SALUS_PACS_OK) return 98;
    ::pthread_join(px_th8, nullptr);
    ::close(proxy_fd8);
    (void)salus_rt_dicom_free(ds_dup_uid);
    if (!px8.found_status || px8.observed_status != 0xA900u) return 99;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 100;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.738.dcm", store_dir);
    std::snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.999.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 101; }
    if (FILE* f = std::fopen(mis_b, "rb")) { std::fclose(f); return 102; }

    // Explicit-VR stray top-level (FFFE,E0DD) delimiter before trailing tag -> 0xC000, not written.
    int32_t ds_exp_delim = salus_rt_dicom_new();
    if (ds_exp_delim < 1) return 103;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 104;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00080018", "UI", "1.2.840.999.1.740") != SALUS_PACS_OK) return 105;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00100010", "PN", "") != SALUS_PACS_OK) return 106;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00100020", "LO", "TRAILING") != SALUS_PACS_OK) return 107;
    uint16_t proxy_port9 = 0;
    int proxy_fd9 = open_loopback_proxy_listener(&proxy_port9);
    if (proxy_fd9 < 0) return 108;
    StatusProxyArg px9{
        port, proxy_fd9, 0, 0,
        "\x10\x00\x10\x00PN\x00\x00", "\xfe\xff\xdd\xe0\x00\x00\x00\x00", 8,
        nullptr, nullptr, 0,
        nullptr, nullptr, 0
    };
    pthread_t px_th9;
    if (::pthread_create(&px_th9, nullptr, status_proxy_thread, &px9) != 0) return 109;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port9), "KC_SCU", "KC_STR", ds_exp_delim, 3000) == SALUS_PACS_OK) return 110;
    ::pthread_join(px_th9, nullptr);
    ::close(proxy_fd9);
    (void)salus_rt_dicom_free(ds_exp_delim);
    if (!px9.found_status || px9.observed_status != 0xC000u) return 111;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 112;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.740.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 113; }

    // Implicit-VR stray top-level (FFFE,E0DD) delimiter before trailing tag -> 0xC000, not written.
    int32_t ds_imp_delim = salus_rt_dicom_new();
    if (ds_imp_delim < 1) return 114;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 115;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00080018", "UI", "1.2.840.999.1.742") != SALUS_PACS_OK) return 116;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00100010", "PN", "") != SALUS_PACS_OK) return 117;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00100020", "LO", "TRAILING") != SALUS_PACS_OK) return 118;
    uint16_t proxy_port10 = 0;
    int proxy_fd10 = open_loopback_proxy_listener(&proxy_port10);
    if (proxy_fd10 < 0) return 119;
    StatusProxyArg px10{
        port, proxy_fd10, 0, 0,
        "\x10\x00\x10\x00\x00\x00\x00\x00", "\xfe\xff\xdd\xe0\x00\x00\x00\x00", 8,
        nullptr, nullptr, 0,
        "1.2.840.10008.1.2.1", "1.2.840.10008.1.2.9", 19
    };
    pthread_t px_th10;
    if (::pthread_create(&px_th10, nullptr, status_proxy_thread, &px10) != 0) return 120;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port10), "KC_SCU", "KC_STR", ds_imp_delim, 3000) == SALUS_PACS_OK) return 121;
    ::pthread_join(px_th10, nullptr);
    ::close(proxy_fd10);
    (void)salus_rt_dicom_free(ds_imp_delim);
    if (!px10.found_status || px10.observed_status != 0xC000u) return 122;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 123;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.742.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 124; }

    // Presentation Context ID 0 in A-ASSOCIATE-RQ rejected during negotiation.
    int32_t ds_pc0 = salus_rt_dicom_new();
    if (ds_pc0 < 1) return 125;
    if (salus_rt_dicom_set_tag(ds_pc0, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 126;
    if (salus_rt_dicom_set_tag(ds_pc0, "00080018", "UI", "1.2.840.999.1.744") != SALUS_PACS_OK) return 127;
    if (salus_rt_dicom_set_tag(ds_pc0, "00100010", "PN", "PcZero^Live") != SALUS_PACS_OK) return 128;
    uint16_t proxy_port11 = 0;
    int proxy_fd11 = open_loopback_proxy_listener(&proxy_port11);
    if (proxy_fd11 < 0) return 129;
    StatusProxyArg px11{
        port, proxy_fd11, 0, 0,
        nullptr, nullptr, 0,
        nullptr, nullptr, 0,
        "\x01\x00\x00\x00\x30\x00", "\x00\x00\x00\x00\x30\x00", 6
    };
    pthread_t px_th11;
    if (::pthread_create(&px_th11, nullptr, status_proxy_thread, &px11) != 0) return 130;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port11), "KC_SCU", "KC_STR", ds_pc0, 3000) == SALUS_PACS_OK) return 131;
    ::pthread_join(px_th11, nullptr);
    ::close(proxy_fd11);
    (void)salus_rt_dicom_free(ds_pc0);
    if (px11.observed_srv_pdu_type != 0x03u || px11.observed_srv_pdu_payload_len != 4u ||
        std::memcmp(px11.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 134;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 132;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.744.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 133; }

    // Rejected PC ID 1 reused in a later accepted PC proposal -> A-ASSOCIATE-RJ (0x03).
    int32_t ds_pc_reuse = salus_rt_dicom_new();
    if (ds_pc_reuse < 1) return 135;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 136;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00080018", "UI", "1.2.840.999.1.745") != SALUS_PACS_OK) return 137;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00100010", "PN", "PcReuse^Live") != SALUS_PACS_OK) return 138;
    uint16_t proxy_port12 = 0;
    int proxy_fd12 = open_loopback_proxy_listener(&proxy_port12);
    if (proxy_fd12 < 0) return 139;
    StatusProxyArg px12{port, proxy_fd12, 0, 0};
    px12.dup_pc_assoc_rejected = 1;
    pthread_t px_th12;
    if (::pthread_create(&px_th12, nullptr, status_proxy_thread, &px12) != 0) return 140;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port12), "KC_SCU", "KC_STR", ds_pc_reuse, 3000) == SALUS_PACS_OK) return 141;
    ::pthread_join(px_th12, nullptr);
    ::close(proxy_fd12);
    (void)salus_rt_dicom_free(ds_pc_reuse);
    if (px12.observed_srv_pdu_type != 0x03u || px12.observed_srv_pdu_payload_len != 4u ||
        std::memcmp(px12.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 142;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 143;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.745.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 144; }

    // Fragmented message with command context_id=0 and dataset context_id=1 -> A-ABORT (0x07).
    int32_t ds_frag0 = salus_rt_dicom_new();
    if (ds_frag0 < 1) return 145;
    if (salus_rt_dicom_set_tag(ds_frag0, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 146;
    if (salus_rt_dicom_set_tag(ds_frag0, "00080018", "UI", "1.2.840.999.1.746") != SALUS_PACS_OK) return 147;
    if (salus_rt_dicom_set_tag(ds_frag0, "00100010", "PN", "FragZero^Live") != SALUS_PACS_OK) return 148;
    uint16_t proxy_port13 = 0;
    int proxy_fd13 = open_loopback_proxy_listener(&proxy_port13);
    if (proxy_fd13 < 0) return 149;
    StatusProxyArg px13{port, proxy_fd13, 0, 0};
    px13.force_cmd_pc_zero = 1;
    pthread_t px_th13;
    if (::pthread_create(&px_th13, nullptr, status_proxy_thread, &px13) != 0) return 150;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port13), "KC_SCU", "KC_STR", ds_frag0, 3000) == SALUS_PACS_OK) return 151;
    ::pthread_join(px_th13, nullptr);
    ::close(proxy_fd13);
    (void)salus_rt_dicom_free(ds_frag0);
    if (px13.observed_srv_pdu_type != 0x07u || px13.observed_srv_pdu_payload_len != 4u ||
        std::memcmp(px13.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 152;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 153;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.746.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 154; }

    // Command-level stray (FFFE,E0DD) delimiter in C-STORE-RQ -> 0xC000, not written.
    int32_t ds_cmd_delim = salus_rt_dicom_new();
    if (ds_cmd_delim < 1) return 155;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 156;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00080018", "UI", "1.2.840.999.1.747") != SALUS_PACS_OK) return 157;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00100010", "PN", "CmdDelim^Live") != SALUS_PACS_OK) return 158;
    uint16_t proxy_port14 = 0;
    int proxy_fd14 = open_loopback_proxy_listener(&proxy_port14);
    if (proxy_fd14 < 0) return 159;
    StatusProxyArg px14{port, proxy_fd14, 0, 0};
    px14.append_cmd_bytes = "\xfe\xff\xdd\xe0\x00\x00\x00\x00"; px14.append_cmd_len = 8u;
    pthread_t px_th14;
    if (::pthread_create(&px_th14, nullptr, status_proxy_thread, &px14) != 0) return 160;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port14), "KC_SCU", "KC_STR", ds_cmd_delim, 3000) == SALUS_PACS_OK) return 161;
    ::pthread_join(px_th14, nullptr);
    ::close(proxy_fd14);
    (void)salus_rt_dicom_free(ds_cmd_delim);
    if (!px14.found_status || px14.observed_status != 0xC000u) return 162;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 163;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.747.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 164; }

    // Command-level stray (FFFE,E0DD) delimiter in C-ECHO-RQ -> 0xC000.
    uint16_t proxy_port15 = 0;
    int proxy_fd15 = open_loopback_proxy_listener(&proxy_port15);
    if (proxy_fd15 < 0) return 165;
    StatusProxyArg px15{port, proxy_fd15, 0, 0};
    px15.append_cmd_bytes = "\xfe\xff\xdd\xe0\x00\x00\x00\x00"; px15.append_cmd_len = 8u;
    pthread_t px_th15;
    if (::pthread_create(&px_th15, nullptr, status_proxy_thread, &px15) != 0) return 166;
    if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(proxy_port15), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 167;
    ::pthread_join(px_th15, nullptr);
    ::close(proxy_fd15);
    if (!px15.found_status || px15.observed_status != 0xC000u) return 168;

    // Command-level duplicate (0000,0002) with mismatched MR UID in C-STORE-RQ -> 0xC000 (precedence over 0x0122).
    int32_t ds_cmd_dup = salus_rt_dicom_new();
    if (ds_cmd_dup < 1) return 169;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 170;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00080018", "UI", "1.2.840.999.1.748") != SALUS_PACS_OK) return 171;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00100010", "PN", "CmdDup^Live") != SALUS_PACS_OK) return 172;
    const char dup_mr_cmd[34] = "\x00\x00\x02\x00\x1a\x00\x00\x00" "1.2.840.10008.5.1.4.1.1.4";
    uint16_t proxy_port16 = 0;
    int proxy_fd16 = open_loopback_proxy_listener(&proxy_port16);
    if (proxy_fd16 < 0) return 173;
    StatusProxyArg px16{port, proxy_fd16, 0, 0};
    px16.append_cmd_bytes = dup_mr_cmd; px16.append_cmd_len = 34u;
    pthread_t px_th16;
    if (::pthread_create(&px_th16, nullptr, status_proxy_thread, &px16) != 0) return 174;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port16), "KC_SCU", "KC_STR", ds_cmd_dup, 3000) == SALUS_PACS_OK) return 175;
    ::pthread_join(px_th16, nullptr);
    ::close(proxy_fd16);
    (void)salus_rt_dicom_free(ds_cmd_dup);
    if (!px16.found_status || px16.observed_status != 0xC000u) return 176;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 177;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.748.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 178; }

    // Command-level duplicate (0000,0002) in C-ECHO-RQ -> 0xC000.
    const char dup_echo_cmd[26] = "\x00\x00\x02\x00\x12\x00\x00\x00" "1.2.840.10008.1.1";
    uint16_t proxy_port17 = 0;
    int proxy_fd17 = open_loopback_proxy_listener(&proxy_port17);
    if (proxy_fd17 < 0) return 179;
    StatusProxyArg px17{port, proxy_fd17, 0, 0};
    px17.append_cmd_bytes = dup_echo_cmd; px17.append_cmd_len = 26u;
    pthread_t px_th17;
    if (::pthread_create(&px_th17, nullptr, status_proxy_thread, &px17) != 0) return 180;
    if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(proxy_port17), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 181;
    ::pthread_join(px_th17, nullptr);
    ::close(proxy_fd17);
    if (!px17.found_status || px17.observed_status != 0xC000u) return 182;

    // Empty C-STORE dataset (0-byte final dataset PDV) -> 0xC000, not written.
    int32_t ds_empty_raw = salus_rt_dicom_new();
    if (ds_empty_raw < 1) return 183;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 184;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00080018", "UI", "1.2.840.999.1.749") != SALUS_PACS_OK) return 185;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00100010", "PN", "EmptyRaw^Live") != SALUS_PACS_OK) return 186;
    uint16_t proxy_port18 = 0;
    int proxy_fd18 = open_loopback_proxy_listener(&proxy_port18);
    if (proxy_fd18 < 0) return 187;
    StatusProxyArg px18{port, proxy_fd18, 0, 0};
    px18.strip_ds_payload = 1;
    pthread_t px_th18;
    if (::pthread_create(&px_th18, nullptr, status_proxy_thread, &px18) != 0) return 188;
    if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(proxy_port18), "KC_SCU", "KC_STR", ds_empty_raw, 3000) == SALUS_PACS_OK) return 189;
    ::pthread_join(px_th18, nullptr);
    ::close(proxy_fd18);
    (void)salus_rt_dicom_free(ds_empty_raw);
    if (!px18.found_status || px18.observed_status != 0xC000u) return 190;
    if (salus_rt_dimse_scp_received_count(srv) != 2) return 191;
    std::snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.749.dcm", store_dir);
    if (FILE* f = std::fopen(mis_a, "rb")) { std::fclose(f); return 192; }

    // SCU malformed response rejection for both C-ECHO and C-STORE (dup SOP, wrong MessageID, wrong PC, unexpected DS, 4B status, 4B mid).
    const char mid1_bytes[11] = "\x00\x00\x20\x01\x02\x00\x00\x00\x01\x00";
    const char mid2_bytes[11] = "\x00\x00\x20\x01\x02\x00\x00\x00\x02\x00";
    const char dup_ct_cmd[34] = "\x00\x00\x02\x00\x1a\x00\x00\x00" "1.2.840.10008.5.1.4.1.1.2";
    for (int mode = 0; mode < 6; ++mode) {
        uint16_t ep = 0;
        int efd = open_loopback_proxy_listener(&ep);
        if (efd < 0) { std::fprintf(stderr, "scu mode=%d echo listen\n", mode); return 230 + mode; }
        StatusProxyArg epx{port, efd, 0, 0};
        if (mode == 0) { epx.rsp_append_cmd_bytes = dup_echo_cmd; epx.rsp_append_cmd_len = 26u; }
        else if (mode == 1) { epx.rsp_rewrite_cmd_from = mid1_bytes; epx.rsp_rewrite_cmd_to = mid2_bytes; epx.rsp_rewrite_cmd_len = 10u; }
        else if (mode == 2) { epx.rsp_override_pc = 3u; }
        else if (mode == 3) { epx.rsp_append_dummy_ds = 1; }
        else if (mode == 4) { epx.rsp_widen_status_4b = 1; }
        else { epx.rsp_widen_mid_4b = 1; }
        pthread_t eth;
        if (::pthread_create(&eth, nullptr, status_proxy_thread, &epx) != 0) {
            std::fprintf(stderr, "scu mode=%d echo pthread\n", mode);
            return 230 + mode;
        }
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(ep), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) {
            std::fprintf(stderr, "scu mode=%d echo unexpected ok\n", mode);
            return 230 + mode;
        }
        ::pthread_join(eth, nullptr);
        ::close(efd);
        if (!epx.found_status || epx.observed_status != 0x0000u) {
            std::fprintf(stderr, "scu mode=%d echo status mismatch\n", mode);
            return 230 + mode;
        }
        if (mode == 2 && (!epx.observed_cli_abort || epx.observed_cli_abort_payload_len != 4u ||
                          std::memcmp(epx.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0)) {
            std::fprintf(stderr, "scu mode=2 echo missing cli abort\n");
            return 232;
        }

        int32_t ds_rsp = salus_rt_dicom_new();
        if (ds_rsp < 1) { std::fprintf(stderr, "scu mode=%d ds new\n", mode); return 230 + mode; }
        char sop_i[64];
        std::snprintf(sop_i, sizeof(sop_i), "1.2.840.999.1.76%d", mode);
        if (salus_rt_dicom_set_tag(ds_rsp, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rsp, "00080018", "UI", sop_i) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rsp, "00100010", "PN", "ScuRsp^Live") != SALUS_PACS_OK) {
            std::fprintf(stderr, "scu mode=%d ds tags\n", mode);
            return 230 + mode;
        }
        uint16_t sp = 0;
        int sfd = open_loopback_proxy_listener(&sp);
        if (sfd < 0) { std::fprintf(stderr, "scu mode=%d store listen\n", mode); return 230 + mode; }
        StatusProxyArg spx{port, sfd, 0, 0};
        if (mode == 0) { spx.rsp_append_cmd_bytes = dup_ct_cmd; spx.rsp_append_cmd_len = 34u; }
        else if (mode == 1) { spx.rsp_rewrite_cmd_from = mid1_bytes; spx.rsp_rewrite_cmd_to = mid2_bytes; spx.rsp_rewrite_cmd_len = 10u; }
        else if (mode == 2) { spx.rsp_override_pc = 3u; }
        else if (mode == 3) { spx.rsp_append_dummy_ds = 1; }
        else if (mode == 4) { spx.rsp_widen_status_4b = 1; }
        else { spx.rsp_widen_mid_4b = 1; }
        pthread_t sth;
        if (::pthread_create(&sth, nullptr, status_proxy_thread, &spx) != 0) {
            std::fprintf(stderr, "scu mode=%d store pthread\n", mode);
            return 230 + mode;
        }
        if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(sp), "KC_SCU", "KC_STR", ds_rsp, 3000) == SALUS_PACS_OK) {
            std::fprintf(stderr, "scu mode=%d store unexpected ok\n", mode);
            return 230 + mode;
        }
        ::pthread_join(sth, nullptr);
        ::close(sfd);
        (void)salus_rt_dicom_free(ds_rsp);
        if (!spx.found_status || spx.observed_status != 0x0000u) {
            std::fprintf(stderr, "scu mode=%d store status mismatch\n", mode);
            return 230 + mode;
        }
        if (mode == 2 && (!spx.observed_cli_abort || spx.observed_cli_abort_payload_len != 4u ||
                          std::memcmp(spx.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0)) {
            std::fprintf(stderr, "scu mode=2 store missing cli abort\n");
            return 232;
        }
    }

    // Duplicate PC-1 item (1) and unsolicited PC-3 item (2=accepted, 3=rejected) in A-ASSOCIATE-AC -> SCU rejects association.
    for (int ac_pc_mode = 1; ac_pc_mode <= 3; ++ac_pc_mode) {
        uint16_t p19 = 0;
        int fd19 = open_loopback_proxy_listener(&p19);
        if (fd19 < 0) return 236;
        StatusProxyArg px19{port, fd19, 0, 0};
        px19.ac_dup_pc1_rejected = ac_pc_mode;
        pthread_t th19;
        if (::pthread_create(&th19, nullptr, status_proxy_thread, &px19) != 0) return 237;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(p19), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 238;
        ::pthread_join(th19, nullptr);
        ::close(fd19);
        if (px19.observed_srv_pdu_type != 0x02u || px19.found_status) return 239;
    }

    // Non-group-0000 element (0010,0010) single and repeated in SCP requests (-> 0xC000) and SCU responses (reject).
    const char non_cmd_pat[17] = "\x10\x00\x10\x00\x08\x00\x00\x00" "Bad^Cmd ";
    char non_cmd_dup[32];
    std::memcpy(non_cmd_dup, non_cmd_pat, 16u);
    std::memcpy(non_cmd_dup + 16u, non_cmd_pat, 16u);
    for (int nc_mode = 0; nc_mode < 2; ++nc_mode) {
        const char* nc_bytes = (nc_mode == 0) ? non_cmd_pat : non_cmd_dup;
        const size_t nc_len = (nc_mode == 0) ? 16u : 32u;

        uint16_t ep_nc = 0;
        int fd_ep_nc = open_loopback_proxy_listener(&ep_nc);
        if (fd_ep_nc < 0) return 254;
        StatusProxyArg px_ep_nc{port, fd_ep_nc, 0, 0};
        px_ep_nc.append_cmd_bytes = nc_bytes;
        px_ep_nc.append_cmd_len = nc_len;
        pthread_t th_ep_nc;
        if (::pthread_create(&th_ep_nc, nullptr, status_proxy_thread, &px_ep_nc) != 0) return 254;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(ep_nc), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 254;
        ::pthread_join(th_ep_nc, nullptr);
        ::close(fd_ep_nc);
        if (!px_ep_nc.found_status || px_ep_nc.observed_status != 0xC000u) return 254;

        int32_t ds_nc = salus_rt_dicom_new();
        if (ds_nc < 1) return 255;
        char sop_nc[64];
        std::snprintf(sop_nc, sizeof(sop_nc), "1.2.840.999.1.78%d", nc_mode);
        if (salus_rt_dicom_set_tag(ds_nc, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_nc, "00080018", "UI", sop_nc) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_nc, "00100010", "PN", "NonCmd^Live") != SALUS_PACS_OK) {
            return 255;
        }
        uint16_t sp_nc = 0;
        int fd_sp_nc = open_loopback_proxy_listener(&sp_nc);
        if (fd_sp_nc < 0) return 255;
        StatusProxyArg px_sp_nc{port, fd_sp_nc, 0, 0};
        px_sp_nc.append_cmd_bytes = nc_bytes;
        px_sp_nc.append_cmd_len = nc_len;
        pthread_t th_sp_nc;
        if (::pthread_create(&th_sp_nc, nullptr, status_proxy_thread, &px_sp_nc) != 0) return 255;
        if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(sp_nc), "KC_SCU", "KC_STR", ds_nc, 3000) == SALUS_PACS_OK) return 255;
        ::pthread_join(th_sp_nc, nullptr);
        ::close(fd_sp_nc);
        (void)salus_rt_dicom_free(ds_nc);
        if (!px_sp_nc.found_status || px_sp_nc.observed_status != 0xC000u) return 255;
        std::string nc_path = std::string(store_dir) + "/" + sop_nc + ".dcm";
        {
            std::FILE* f = std::fopen(nc_path.c_str(), "rb");
            if (f) { std::fclose(f); return 255; }
        }

        uint16_t er_nc = 0;
        int fd_er_nc = open_loopback_proxy_listener(&er_nc);
        if (fd_er_nc < 0) return 256;
        StatusProxyArg px_er_nc{port, fd_er_nc, 0, 0};
        px_er_nc.rsp_append_cmd_bytes = nc_bytes;
        px_er_nc.rsp_append_cmd_len = nc_len;
        pthread_t th_er_nc;
        if (::pthread_create(&th_er_nc, nullptr, status_proxy_thread, &px_er_nc) != 0) return 256;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(er_nc), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 256;
        ::pthread_join(th_er_nc, nullptr);
        ::close(fd_er_nc);
        if (!px_er_nc.found_status || px_er_nc.observed_status != 0x0000u) return 256;

        int32_t ds_rnc = salus_rt_dicom_new();
        if (ds_rnc < 1) return 257;
        char sop_rnc[64];
        std::snprintf(sop_rnc, sizeof(sop_rnc), "1.2.840.999.1.79%d", nc_mode);
        if (salus_rt_dicom_set_tag(ds_rnc, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rnc, "00080018", "UI", sop_rnc) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rnc, "00100010", "PN", "NonCmdRsp^Live") != SALUS_PACS_OK) {
            return 257;
        }
        uint16_t sr_nc = 0;
        int fd_sr_nc = open_loopback_proxy_listener(&sr_nc);
        if (fd_sr_nc < 0) return 257;
        StatusProxyArg px_sr_nc{port, fd_sr_nc, 0, 0};
        px_sr_nc.rsp_append_cmd_bytes = nc_bytes;
        px_sr_nc.rsp_append_cmd_len = nc_len;
        pthread_t th_sr_nc;
        if (::pthread_create(&th_sr_nc, nullptr, status_proxy_thread, &px_sr_nc) != 0) return 257;
        if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(sr_nc), "KC_SCU", "KC_STR", ds_rnc, 3000) == SALUS_PACS_OK) return 257;
        ::pthread_join(th_sr_nc, nullptr);
        ::close(fd_sr_nc);
        (void)salus_rt_dicom_free(ds_rnc);
        if (!px_sr_nc.found_status || px_sr_nc.observed_status != 0x0000u) return 257;
    }

    // A-RELEASE-RQ during incomplete DIMSE command assembly -> SCP sends A-ABORT (0x07).
    {
        uint16_t p20 = 0;
        int fd20 = open_loopback_proxy_listener(&p20);
        if (fd20 < 0) return 240;
        StatusProxyArg px20{port, fd20, 0, 0};
        px20.req_release_mid_cmd = 1;
        pthread_t th20;
        if (::pthread_create(&th20, nullptr, status_proxy_thread, &px20) != 0) return 241;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(p20), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 242;
        ::pthread_join(th20, nullptr);
        ::close(fd20);
        if (px20.found_status || px20.observed_srv_pdu_type != 0x07u ||
            px20.observed_srv_pdu_payload_len != 4u ||
            std::memcmp(px20.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 243;
    }

    // C-ECHO-RQ declaring a dataset (CommandDataSetType=0x0000 + empty final dataset PDV) -> A-ABORT (0x07).
    {
        uint16_t p21 = 0;
        int fd21 = open_loopback_proxy_listener(&p21);
        if (fd21 < 0) return 244;
        StatusProxyArg px21{port, fd21, 0, 0};
        px21.req_echo_declare_empty_ds = 1;
        pthread_t th21;
        if (::pthread_create(&th21, nullptr, status_proxy_thread, &px21) != 0) return 245;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(p21), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 246;
        ::pthread_join(th21, nullptr);
        ::close(fd21);
        if (px21.found_status || px21.observed_srv_pdu_type != 0x07u ||
            px21.observed_srv_pdu_payload_len != 4u ||
            std::memcmp(px21.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 247;
    }

    // C-ECHO-RQ missing CommandDataSetType (0000,0800) -> SCP sends A-ABORT (0x07).
    {
        uint16_t p22 = 0;
        int fd22 = open_loopback_proxy_listener(&p22);
        if (fd22 < 0) return 248;
        StatusProxyArg px22{port, fd22, 0, 0};
        px22.req_echo_strip_dst = 1;
        pthread_t th22;
        if (::pthread_create(&th22, nullptr, status_proxy_thread, &px22) != 0) return 249;
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(p22), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) return 250;
        ::pthread_join(th22, nullptr);
        ::close(fd22);
        if (px22.found_status || px22.observed_srv_pdu_type != 0x07u ||
            px22.observed_srv_pdu_payload_len != 4u ||
            std::memcmp(px22.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 251;
    }

    // Malformed A-ASSOCIATE-AC TS subitems: 1=dup valid TS, 2=valid+oversized TS, 3=embedded NUL in TS UID, 4=single 65B TS, 5=single 0B TS.
    for (int ac_mode = 1; ac_mode <= 5; ++ac_mode) {
        uint16_t pm = 0;
        int fdm = open_loopback_proxy_listener(&pm);
        if (fdm < 0) { std::fprintf(stderr, "ac_mode=%d listen\n", ac_mode); return 252; }
        StatusProxyArg pxm{port, fdm, 0, 0};
        pxm.ac_ts_mode = ac_mode;
        pthread_t thm;
        if (::pthread_create(&thm, nullptr, status_proxy_thread, &pxm) != 0) {
            std::fprintf(stderr, "ac_mode=%d pthread\n", ac_mode);
            return 252;
        }
        if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pm), "KC_SCU", "KC_STR", 3000) == SALUS_PACS_OK) {
            std::fprintf(stderr, "ac_mode=%d echo unexpected ok\n", ac_mode);
            return 252;
        }
        ::pthread_join(thm, nullptr);
        ::close(fdm);
        if (pxm.observed_srv_pdu_type != 0x02u || pxm.found_status) {
            std::fprintf(stderr, "ac_mode=%d bad pdu\n", ac_mode);
            return 252;
        }
    }

    if (salus_rt_dimse_scp_stop(srv) != SALUS_PACS_OK) return 37;
    (void)salus_rt_dicom_free(ds);

    // R22 PACS validation parity: C-ECHO/C-STORE required elements, trailing PDV abort, truncated SQ dataset, and shared timeout budget.
    {
        int32_t r22_store = salus_rt_dimse_store_scp_start_bind("127.0.0.1", "KC_R22", 0, store_dir);
        if (r22_store < 1) return 260;
        int32_t r22_port = salus_rt_dimse_scp_port(r22_store);
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 261;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.cmd_strip_elem = 0x0110u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 261;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 261;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 261;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 262;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_cmd_from = "1.2.840.10008.1.1"; px.rewrite_cmd_to = "1.2.840.10008.5.1"; px.rewrite_cmd_len = 17u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 262;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 262;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u) return 262;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 263;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.echo_bad_assoc_to_ct = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 263;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 263;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u) return 263;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 264;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.req_append_trailing_pdv = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 264;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 264;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 264;
        }
        const int64_t before_r22_cnt = salus_rt_dimse_scp_received_count(r22_store);
        for (int sm = 0; sm < 4; ++sm) {
            int32_t dss = salus_rt_dicom_new();
            if (dss < 1) return 270 + sm;
            char sop_r22[64];
            std::snprintf(sop_r22, sizeof(sop_r22), "1.2.840.999.722.%d", sm);
            if (salus_rt_dicom_set_tag(dss, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dss, "00080018", "UI", sop_r22) != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dss, "00100010", "PN", "KcR22^Case") != SALUS_PACS_OK) return 270 + sm;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 270 + sm;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            if (sm == 0) px.cmd_strip_elem = 0x0110u;
            else if (sm == 1) px.cmd_strip_elem = 0x0700u;
            else if (sm == 2) px.store_bad_prio = 1;
            else px.append_bad_sq_ds = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 270 + sm;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dss, 3000) == SALUS_PACS_OK) return 270 + sm;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dss);
            if (sm == 0 || sm == 3) {
                if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                    px.observed_srv_pdu_payload_len != 4u ||
                    std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 270 + sm;
            } else {
                if (!px.found_status || px.observed_status != 0xC000u) return 270 + sm;
            }
            std::string p_bad = std::string(store_dir) + "/" + sop_r22 + ".dcm";
            std::FILE* f = std::fopen(p_bad.c_str(), "rb"); if (f) { std::fclose(f); return 270 + sm; }
        }
        if (salus_rt_dimse_scp_received_count(r22_store) != before_r22_cnt) return 275;
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 276;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.delay_ac_ms = 350; px.delay_rsp_ms = 350;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 276;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 500) == SALUS_PACS_OK) return 276;
            ::pthread_join(th, nullptr); ::close(pfd);
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 277;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.delay_ac_ms = 350; px.delay_rsp_ms = 350;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 277;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 2500) != SALUS_PACS_OK) return 277;
            ::pthread_join(th, nullptr); ::close(pfd);
        }
        {
            int32_t dsto = salus_rt_dicom_new();
            if (dsto < 1) return 278;
            if (salus_rt_dicom_set_tag(dsto, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsto, "00080018", "UI", "1.2.840.999.722.900") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsto, "00100010", "PN", "KcSplit^Timeout") != SALUS_PACS_OK) return 278;
            uint16_t pp1 = 0; int pfd1 = open_loopback_proxy_listener(&pp1);
            if (pfd1 < 0) return 278;
            StatusProxyArg px1{r22_port, pfd1, 0, 0}; px1.delay_ac_ms = 350; px1.delay_rsp_ms = 350;
            pthread_t th1; if (::pthread_create(&th1, nullptr, status_proxy_thread, &px1) != 0) return 278;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp1), "KC_SCU", "KC_R22", dsto, 500) == SALUS_PACS_OK) return 278;
            ::pthread_join(th1, nullptr); ::close(pfd1);

            uint16_t pp2 = 0; int pfd2 = open_loopback_proxy_listener(&pp2);
            if (pfd2 < 0) return 279;
            StatusProxyArg px2{r22_port, pfd2, 0, 0}; px2.delay_ac_ms = 350; px2.delay_rsp_ms = 350;
            pthread_t th2; if (::pthread_create(&th2, nullptr, status_proxy_thread, &px2) != 0) return 279;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp2), "KC_SCU", "KC_R22", dsto, 2500) != SALUS_PACS_OK) return 279;
            ::pthread_join(th2, nullptr); ::close(pfd2);
            (void)salus_rt_dicom_free(dsto);
        }

        // R23: C++ Part 10 strict_validate_sq boundary & undefined-length item overrun checks.
        {
            uint8_t bad_sq[512]; std::memset(bad_sq, 0, sizeof(bad_sq));
            std::memcpy(bad_sq + 128u, "DICM", 4u);
            size_t p = 132u;
            const char* ts = "1.2.840.10008.1.2.1";
            bad_sq[p++] = 0x02; bad_sq[p++] = 0x00; bad_sq[p++] = 0x10; bad_sq[p++] = 0x00;
            bad_sq[p++] = 'U'; bad_sq[p++] = 'I'; bad_sq[p++] = 20; bad_sq[p++] = 0;
            std::memcpy(bad_sq + p, ts, 19u); p += 20u;
            const uint8_t sq_elem[20] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x04u, 0x00u, 0x00u, 0x00u,
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x00u, 0x00u, 0x00u, 0x00u
            };
            std::memcpy(bad_sq + p, sq_elem, sizeof(sq_elem)); p += sizeof(sq_elem);
            std::string bad_p10 = std::string(store_dir) + "/kc_bad_sq.dcm";
            std::FILE* bf = std::fopen(bad_p10.c_str(), "wb");
            if (!bf) return 281;
            std::fwrite(bad_sq, 1u, p, bf); std::fclose(bf);
            if (salus_rt_dicom_read_part10(bad_p10.c_str()) != SALUS_PACS_ERR_BAD_DICM) return 281;

            size_t pu = 158u;
            uint8_t undef_sq[512]; std::memset(undef_sq, 0, sizeof(undef_sq));
            std::memcpy(undef_sq, bad_sq, pu);
            const uint8_t sq_undef[12] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0xFFu, 0xFFu, 0xFFu, 0xFFu
            };
            std::memcpy(undef_sq + pu, sq_undef, sizeof(sq_undef)); pu += sizeof(sq_undef);
            const uint8_t bad_item[12] = {
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x10u, 0x00u, 0x10u, 0x00u
            };
            std::memcpy(undef_sq + pu, bad_item, sizeof(bad_item)); pu += sizeof(bad_item);
            std::string undef_p10 = std::string(store_dir) + "/kc_undef_sq.dcm";
            std::FILE* uf = std::fopen(undef_p10.c_str(), "wb");
            if (!uf) return 282;
            std::fwrite(undef_sq, 1u, pu, uf); std::fclose(uf);
            if (salus_rt_dicom_read_part10(undef_p10.c_str()) != SALUS_PACS_ERR_BAD_DICM) return 282;
        }
        // R23: Reversed duplicate PC ID -> 0x03; truncated & embedded-NUL A-ASSOCIATE-RQ -> 0x07.
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 283;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.assoc_dup_pc_valid_first = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 283;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 283;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 283;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 284;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.assoc_truncate_item = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 284;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 284;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 284;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 285;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.assoc_nul_uid = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 285;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 285;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 285;
        }
        // R23: Missing & bad (0000,0000) Group Length -> A-ABORT (0x07).
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 286;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.cmd_strip_group_len = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 286;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 286;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 286;
        }
        {
            int32_t dgl = salus_rt_dicom_new();
            if (dgl < 1) return 287;
            if (salus_rt_dicom_set_tag(dgl, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dgl, "00080018", "UI", "1.2.840.999.723.1") != SALUS_PACS_OK) return 287;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 287;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.cmd_bad_group_len = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 287;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dgl, 3000) == SALUS_PACS_OK) return 287;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dgl);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 287;
        }
        // R23: Duplicate (0010,0020) top-level & nested SQ, plus leading-zero UID -> 0xC000 & no file persisted.
        for (int dm = 0; dm < 2; ++dm) {
            int32_t dd = salus_rt_dicom_new();
            if (dd < 1) return 288 + dm;
            char sop_d[64]; std::snprintf(sop_d, sizeof(sop_d), "1.2.840.999.723.%d", 10 + dm);
            if (salus_rt_dicom_set_tag(dd, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dd, "00080018", "UI", sop_d) != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dd, "00100020", "LO", "KC-23") != SALUS_PACS_OK) return 288 + dm;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 288 + dm;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            if (dm == 0) px.append_dup_patient_id = 1; else px.append_dup_sq_tag = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 288 + dm;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dd, 3000) == SALUS_PACS_OK) return 288 + dm;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dd);
            if (!px.found_status || px.observed_status != 0xC000u) return 288 + dm;
            std::string dp = std::string(store_dir) + "/" + sop_d + ".dcm";
            std::FILE* f = std::fopen(dp.c_str(), "rb"); if (f) { std::fclose(f); return 288 + dm; }
        }
        {
            int32_t dlz = salus_rt_dicom_new();
            if (dlz < 1) return 290;
            if (salus_rt_dicom_set_tag(dlz, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dlz, "00080018", "UI", "1.02.3") != SALUS_PACS_OK) return 290;
            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "KC_SCU", "KC_R22", dlz, 3000) != SALUS_PACS_ERR_INVALID) return 290;
            (void)salus_rt_dicom_free(dlz);

            int32_t dw = salus_rt_dicom_new();
            if (dw < 1) return 291;
            if (salus_rt_dicom_set_tag(dw, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dw, "00080018", "UI", "1.2.840.999.723.90") != SALUS_PACS_OK) return 291;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 291;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_cmd_from = "1.2.840.999.723.90"; px.rewrite_cmd_to = "1.2.840.099.723.90"; px.rewrite_cmd_len = 18u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 291;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dw, 3000) == SALUS_PACS_OK) return 291;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dw);
            if (!px.found_status || px.observed_status != 0xC000u) return 291;
        }
        // R23: >64-byte UID rejected by SCU before connecting + continuously-ready slow stream stops at deadline.
        {
            int32_t dlong = salus_rt_dicom_new();
            if (dlong < 1) return 292;
            const char* long_uid = "1.2.840.1234567890.1234567890.1234567890.1234567890.1234567890.12345";
            if (salus_rt_dicom_set_tag(dlong, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dlong, "00080018", "UI", long_uid) != SALUS_PACS_OK) return 292;
            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "KC_SCU", "KC_R22", dlong, 3000) != SALUS_PACS_ERR_INVALID) return 292;
            (void)salus_rt_dicom_free(dlong);
        }
        {
            uint16_t sp = 0; int lfd = open_loopback_proxy_listener(&sp);
            if (lfd < 0) return 293;
            std::thread sth([lfd]() {
                int c = ::accept(lfd, nullptr, nullptr);
                if (c >= 0) {
#ifdef SO_NOSIGPIPE
                    int one = 1; (void)::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
                    uint8_t rbuf[512]; (void)::recv(c, rbuf, sizeof(rbuf), 0);
                    uint8_t hdr[6] = {0x02u, 0x00u, 0x00u, 0x80u, 0x00u, 0x00u};
                    (void)::send(c, hdr, sizeof(hdr), 0);
                    uint8_t blk[1024]; std::memset(blk, 0, sizeof(blk));
                    for (int k = 0; k < 250; ++k) {
#ifdef MSG_NOSIGNAL
                        ssize_t w = ::send(c, blk, sizeof(blk), MSG_NOSIGNAL);
#else
                        ssize_t w = ::send(c, blk, sizeof(blk), 0);
#endif
                        if (w <= 0) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    ::close(c);
                }
            });
            const auto t0 = std::chrono::steady_clock::now();
            const int32_t sr_rc = salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(sp), "KC_SCU", "KC_R22", 200);
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            sth.join(); ::close(lfd);
            if (sr_rc == SALUS_PACS_OK || elapsed_ms > 1500) return 293;
        }
        // R24: Wrong Called AE -> A-ASSOCIATE-RJ (0x03) with exact 4-byte payload {0x00, 0x01, 0x01, 0x07}.
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 294;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_assoc_from = "KC_R22          ";
            px.rewrite_assoc_to   = "BAD_KC          ";
            px.rewrite_assoc_len  = 16u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 294;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 294;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x07", 4u) != 0) return 294;
        }
        // R24: Truncated trailing cmd elem & non-zero (FFFE,E0DD) cmd delimiter -> A-ABORT (0x07);
        // C-STORE with 257 SQ items -> 0xA700 and not persisted.
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 295;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.append_cmd_bytes = "\x10\x00\x10\x00"; px.append_cmd_len = 4u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 295;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 295;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 295;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 296;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.append_cmd_bytes = "\xfe\xff\xdd\xe0\x04\x00\x00\x00"; px.append_cmd_len = 8u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 296;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 296;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 296;
        }
        {
            int32_t dsq = salus_rt_dicom_new();
            if (dsq < 1) return 297;
            if (salus_rt_dicom_set_tag(dsq, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsq, "00080018", "UI", "1.2.840.999.724.257") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsq, "00100010", "PN", "KcSqFull^257") != SALUS_PACS_OK) return 297;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 297;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.append_sq_257_items = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 297;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dsq, 5000) == SALUS_PACS_OK) return 297;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dsq);
            if (!px.found_status || px.observed_status != 0xA700u) return 298;
            std::string dp = std::string(store_dir) + "/1.2.840.999.724.257.dcm";
            std::FILE* f = std::fopen(dp.c_str(), "rb"); if (f) { std::fclose(f); return 298; }
        }
        // R24: Deterministic proxy-synchronized C-STORE dataset snapshot consistency.
        {
            int32_t ds_snap = salus_rt_dicom_new();
            if (ds_snap < 1) return 299;
            if (salus_rt_dicom_set_tag(ds_snap, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00080018", "UI", "1.2.840.999.724.700") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00100010", "PN", "BEFORE^SNAP") != SALUS_PACS_OK) return 299;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 299;
            pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
            pthread_cond_t scv = PTHREAD_COND_INITIALIZER;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.sync_mu = &smu; px.sync_cv = &scv; px.pause_before_assoc_forward = 1;
            pthread_t px_th;
            if (::pthread_create(&px_th, nullptr, status_proxy_thread, &px) != 0) return 299;
            R24SnapStoreArg sa{"127.0.0.1", static_cast<int32_t>(pp), ds_snap, -1};
            pthread_t st_th;
            if (::pthread_create(&st_th, nullptr, r24_snap_store_thread, &sa) != 0) return 299;
            pthread_mutex_lock(&smu);
            while (!px.assoc_paused) {
                pthread_cond_wait(&scv, &smu);
            }
            pthread_mutex_unlock(&smu);
            if (salus_rt_dicom_set_tag(ds_snap, "00080018", "UI", "1.2.840.999.724.701") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00100010", "PN", "AFTER^MUT") != SALUS_PACS_OK) return 300;
            pthread_mutex_lock(&smu);
            px.release_assoc = 1;
            pthread_cond_broadcast(&scv);
            pthread_mutex_unlock(&smu);
            ::pthread_join(st_th, nullptr);
            ::pthread_join(px_th, nullptr);
            ::close(pfd);
            pthread_cond_destroy(&scv);
            pthread_mutex_destroy(&smu);
            if (sa.rc != SALUS_PACS_OK) { (void)salus_rt_dicom_free(ds_snap); return 300; }

            std::string p700 = std::string(store_dir) + "/1.2.840.999.724.700.dcm";
            std::string p701 = std::string(store_dir) + "/1.2.840.999.724.701.dcm";
            if (std::FILE* f701_pre = std::fopen(p701.c_str(), "rb")) {
                std::fclose(f701_pre);
                (void)salus_rt_dicom_free(ds_snap);
                return 301;
            }
            int32_t rx700 = salus_rt_dicom_read_part10(p700.c_str());
            if (rx700 < 1) { (void)salus_rt_dicom_free(ds_snap); return 301; }
            const char* u700 = salus_rt_dicom_get_tag(rx700, "00080018");
            const bool ok_u700 = (u700 && std::strcmp(u700, "1.2.840.999.724.700") == 0);
            const char* pn700 = salus_rt_dicom_get_tag(rx700, "00100010");
            const bool ok700 = ok_u700 && (pn700 && std::strcmp(pn700, "BEFORE^SNAP") == 0);
            (void)salus_rt_dicom_free(rx700);
            if (!ok700) { (void)salus_rt_dicom_free(ds_snap); return 301; }

            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "KC_SCU", "KC_R22", ds_snap, 5000) != SALUS_PACS_OK) {
                (void)salus_rt_dicom_free(ds_snap);
                return 302;
            }
            (void)salus_rt_dicom_free(ds_snap);
            int32_t rx701 = salus_rt_dicom_read_part10(p701.c_str());
            if (rx701 < 1) return 303;
            const char* u701 = salus_rt_dicom_get_tag(rx701, "00080018");
            const bool ok_u701 = (u701 && std::strcmp(u701, "1.2.840.999.724.701") == 0);
            const char* pn701 = salus_rt_dicom_get_tag(rx701, "00100010");
            const bool ok701 = ok_u701 && (pn701 && std::strcmp(pn701, "AFTER^MUT") == 0);
            (void)salus_rt_dicom_free(rx701);
            if (!ok701) return 304;
        }
        // R25 (MAJOR-09..13): RQ validation precedence, AE NUL, AppCtx 1.2.840.10008.3.1.1.9, Max PDU 32/8,
        // malformed A-RELEASE-RQ, non-success A-RELEASE-RQ, and missing-SOP-UID consecutive stores.
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 305;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_assoc_from = "KC_R22          ";
            px.rewrite_assoc_to   = "BAD_KC          ";
            px.rewrite_assoc_len  = 16u;
            px.assoc_truncate_item = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 305;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 305;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 305;
        }
        {
            static const char kAeNul[17] = "KC_\0R22         ";
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 306;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_assoc_from = "KC_R22          ";
            px.rewrite_assoc_to   = kAeNul;
            px.rewrite_assoc_len  = 16u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 306;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 306;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 306;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 307;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.rewrite_app_ctx_uid = "1.2.840.10008.3.1.1.9";
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 307;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 307;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x02", 4u) != 0) return 307;
        }
        {
            int32_t dm = salus_rt_dicom_new();
            if (dm < 1) return 308;
            std::string long_desc(140u, 'A');
            if (salus_rt_dicom_set_tag(dm, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dm, "00080018", "UI", "1.2.840.999.725.32") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dm, "00081030", "LO", long_desc.c_str()) != SALUS_PACS_OK) return 308;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 308;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 32u;
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 32u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 308;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dm, 5000) != SALUS_PACS_OK) return 308;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(dm);
            if (!px.found_status || px.observed_status != 0x0000u ||
                !px.observed_cli_release_rq ||
                px.cli_pdata_count < 2 || px.max_cli_pdata_plen == 0u || px.max_cli_pdata_plen > 32u ||
                px.srv_pdata_count < 2 || px.max_srv_pdata_plen == 0u || px.max_srv_pdata_plen > 32u) return 308;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 309;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 8u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 309;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 309;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 309;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 310;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 8u;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 310;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 310;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x02u) return 310;
        }
        for (int brm = 1; brm <= 2; ++brm) {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 310 + brm;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.bad_release_rq_mode = brm;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 310 + brm;
            (void)salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000);
            ::pthread_join(th, nullptr); ::close(pfd);
            if (!px.observed_cli_release_rq || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 310 + brm;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 313;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.echo_bad_assoc_to_ct = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 313;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 313;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u || !px.observed_cli_release_rq) return 313;
        }
        {
            int32_t ds_ns = salus_rt_dicom_new();
            if (ds_ns < 1) return 314;
            if (salus_rt_dicom_set_tag(ds_ns, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_ns, "00080018", "UI", "1.2.840.999.725.14") != SALUS_PACS_OK) return 314;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 314;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.store_bad_prio = 1;
            pthread_t th; if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 314;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", ds_ns, 3000) == SALUS_PACS_OK) return 314;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(ds_ns);
            if (!px.found_status || px.observed_status != 0xC000u || !px.observed_cli_release_rq) return 314;
        }
        {
            const int64_t before_uid_cnt = salus_rt_dimse_scp_received_count(r22_store);
            for (int r = 0; r < 2; ++r) {
                int32_t dn = salus_rt_dicom_new();
                if (dn < 1) return 315;
                if (r == 0) {
                    if (salus_rt_dicom_set_tag(dn, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) {
                        (void)salus_rt_dicom_free(dn);
                        return 315;
                    }
                }
                if (salus_rt_dicom_set_tag(dn, "00100010", "PN",
                                           (r == 0) ? "MissingUid^One" : "MissingUid^Two") != SALUS_PACS_OK) {
                    (void)salus_rt_dicom_free(dn);
                    return 315;
                }
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { (void)salus_rt_dicom_free(dn); return 315; }
                StatusProxyArg px{r22_port, pfd, 0, 0}; px.capture_cstore_uids = 1;
                pthread_t th;
                if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) {
                    ::close(pfd); (void)salus_rt_dicom_free(dn); return 315;
                }
                if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", dn, 3000) != SALUS_PACS_OK) {
                    ::pthread_join(th, nullptr); ::close(pfd); (void)salus_rt_dicom_free(dn);
                    return 315;
                }
                ::pthread_join(th, nullptr); ::close(pfd);
                (void)salus_rt_dicom_free(dn);
                if (!px.found_cap_cmd_cls || !px.found_cap_cmd_inst ||
                    !px.found_cap_ds_cls || !px.found_cap_ds_inst ||
                    std::strcmp(px.cap_cmd_cls, px.cap_ds_cls) != 0 ||
                    std::strcmp(px.cap_cmd_inst, px.cap_ds_inst) != 0) {
                    std::fprintf(stderr, "FAIL code=315 r=%d cmd=(%s,%s) ds=(%s,%s)\n",
                                 r, px.cap_cmd_cls, px.cap_cmd_inst, px.cap_ds_cls, px.cap_ds_inst);
                    return 315;
                }
            }
            if (salus_rt_dimse_scp_received_count(r22_store) != before_uid_cnt + 2) return 315;
        }
        // R26: Protocol version != 0x0001, duplicate 0x51 Max PDU, and malformed P-DATA-TF -> A-ABORT.
        {
            const uint16_t bad_vers[2] = {0u, 2u};
            for (int vi = 0; vi < 2; ++vi) {
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { std::fprintf(stderr, "FAIL code=%d\n", 324 + vi); return 24 + vi; }
                StatusProxyArg px{r22_port, pfd, 0, 0};
                px.has_override_rq_proto = 1; px.override_rq_proto = bad_vers[vi];
                pthread_t th;
                if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) { std::fprintf(stderr, "FAIL code=%d\n", 324 + vi); return 24 + vi; }
                if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) {
                    std::fprintf(stderr, "FAIL code=%d rq proto=%u accepted\n", 324 + vi, static_cast<unsigned>(bad_vers[vi]));
                    return 24 + vi;
                }
                ::pthread_join(th, nullptr); ::close(pfd);
                if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                    px.observed_srv_pdu_payload_len != 4u ||
                    std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) {
                    std::fprintf(stderr, "FAIL code=%d rq proto=%u srv_pdu=%u\n", 324 + vi, static_cast<unsigned>(bad_vers[vi]), static_cast<unsigned>(px.observed_srv_pdu_type));
                    return 24 + vi;
                }
            }
            for (int vi = 0; vi < 2; ++vi) {
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { std::fprintf(stderr, "FAIL code=326\n"); return 26; }
                StatusProxyArg px{r22_port, pfd, 0, 0};
                px.has_override_ac_proto = 1; px.override_ac_proto = bad_vers[vi];
                pthread_t th;
                if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) { std::fprintf(stderr, "FAIL code=326\n"); return 26; }
                if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) {
                    std::fprintf(stderr, "FAIL code=326 ac proto=%u accepted\n", static_cast<unsigned>(bad_vers[vi]));
                    return 26;
                }
                ::pthread_join(th, nullptr); ::close(pfd);
                if (px.found_status || px.observed_srv_pdu_type != 0x02u) {
                    std::fprintf(stderr, "FAIL code=326 ac proto=%u bad pdu=%u\n", static_cast<unsigned>(bad_vers[vi]), static_cast<unsigned>(px.observed_srv_pdu_type));
                    return 26;
                }
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { std::fprintf(stderr, "FAIL code=327\n"); return 27; }
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.dup_rq_max_pdu = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) { std::fprintf(stderr, "FAIL code=327\n"); return 27; }
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) {
                std::fprintf(stderr, "FAIL code=327 dup rq max_pdu accepted\n");
                return 27;
            }
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) {
                std::fprintf(stderr, "FAIL code=327 dup rq max_pdu srv_pdu=%u\n", static_cast<unsigned>(px.observed_srv_pdu_type));
                return 27;
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { std::fprintf(stderr, "FAIL code=328\n"); return 28; }
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.dup_ac_max_pdu = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) { std::fprintf(stderr, "FAIL code=328\n"); return 28; }
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) {
                std::fprintf(stderr, "FAIL code=328 dup ac max_pdu accepted\n");
                return 28;
            }
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x02u) {
                std::fprintf(stderr, "FAIL code=328 dup ac max_pdu srv_pdu=%u\n", static_cast<unsigned>(px.observed_srv_pdu_type));
                return 28;
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { std::fprintf(stderr, "FAIL code=329\n"); return 29; }
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.malformed_pdata_after_assoc = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) { std::fprintf(stderr, "FAIL code=329\n"); return 29; }
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) {
                std::fprintf(stderr, "FAIL code=329 malformed pdata accepted\n");
                return 29;
            }
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) {
                std::fprintf(stderr, "FAIL code=329 malformed pdata srv_pdu=%u\n", static_cast<unsigned>(px.observed_srv_pdu_type));
                return 29;
            }
        }
        // R27: zero-len P-DATA, 67B RQ, A-RELEASE-RQ during response wait, 16385B P-DATA prealloc check, odd MaxPDU=17
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 330;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.send_zero_len_pdata_after_assoc = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 330;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 330;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 330;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 331;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.shrink_rq_to_67 = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 331;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 331;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 331;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 332;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.inject_srv_release_rq_on_pdata = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 332;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 332;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (!px.observed_cli_abort || px.observed_cli_abort_payload_len != 4u ||
                std::memcmp(px.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0) return 332;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 333;
            StatusProxyArg px{r22_port, pfd, 0, 0}; px.send_oversized_pdata_header_16385 = 1;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 333;
            if (salus_rt_dimse_c_echo("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", 3000) == SALUS_PACS_OK) return 333;
            ::pthread_join(th, nullptr); ::close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                std::memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 333;
        }
        {
            int32_t d17 = salus_rt_dicom_new();
            if (d17 < 1) return 334;
            char desc17[128];
            std::memset(desc17, 'E', sizeof(desc17) - 1u);
            desc17[sizeof(desc17) - 1u] = '\0';
            if (salus_rt_dicom_set_tag(d17, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(d17, "00080018", "UI", "1.2.840.999.27.17") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(d17, "00081030", "LO", desc17) != SALUS_PACS_OK) return 334;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 334;
            StatusProxyArg px{r22_port, pfd, 0, 0};
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 17u;
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 17u;
            pthread_t th;
            if (::pthread_create(&th, nullptr, status_proxy_thread, &px) != 0) return 334;
            if (salus_rt_dimse_c_store("127.0.0.1", static_cast<int32_t>(pp), "KC_SCU", "KC_R22", d17, 5000) != SALUS_PACS_OK) return 334;
            ::pthread_join(th, nullptr); ::close(pfd);
            (void)salus_rt_dicom_free(d17);
            if (!px.found_status || px.observed_status != 0x0000u ||
                px.saw_odd_cli_pdv_payload || px.saw_odd_srv_pdv_payload ||
                px.max_cli_pdv_payload_len == 0u || px.max_cli_pdv_payload_len > 10u ||
                px.max_cli_pdata_plen == 0u || px.max_cli_pdata_plen > 17u ||
                px.max_srv_pdata_plen == 0u || px.max_srv_pdata_plen > 17u ||
                px.cli_pdata_count < 10 || px.srv_pdata_count < 5) return 334;
        }
        if (salus_rt_dimse_scp_stop(r22_store) != SALUS_PACS_OK) return 280;
    }
    std::puts("KCENON_PACS_3WAY_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pacs_3way_") as tmp:
            td = Path(tmp)
            store_dir = td / "store"
            store_dir.mkdir()
            harness_cpp = td / "pacs_3way.cpp"
            harness_bin = td / "pacs_3way"
            harness_cpp.write_text(cpp_src, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(harness_bin), str(store_dir)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon pacs 3-way failed rc={run.returncode}:\n{run.stderr}")
            self.assertIn("KCENON_PACS_3WAY_OK", run.stdout)

    def test_kcenon_pacs_plain_first_tls_atexit_teardown(self):
        if not live_link_enabled("libsalus_rt_kcenon_pacs.a"):
            self.skipTest("kcenon pacs static library not built (run tools/kcenon_deps.py --fetch --build --adapter pacs)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "salus_pacs_helpers", str(ROOT / "tests/prototype/test_rt_pacs_bridge_abi.py")
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        if not helpers.find_openssl_flags():
            self.skipTest("OpenSSL 3 development headers not found")

        link_args = json.loads(
            subprocess.run(_deps_build_cmd("pacs"), capture_output=True, text=True, check=True).stdout
        )["link_args"]
        sal_src = (
            "module pacs_plain_first_exit;\n"
            "import salus.dicom;\n"
            "import salus.env;\n"
            "export fn main() -> i32 {\n"
            '    let plain_h = dicom::echo_scp_start_bind("127.0.0.1", "PL_SCP", 0);\n'
            "    if plain_h < 1 { return 10; }\n"
            '    let tls_h = dicom::store_scp_start_tls("KC_TLS", 0, env::arg(0), env::arg(1), env::arg(2), env::arg(3));\n'
            "    if tls_h < 1 { return 11; }\n"
            "    let tls_p = dicom::scp_port(tls_h);\n"
            '    if dicom::c_echo_tls("127.0.0.1", tls_p, "SCU", "KC_TLS", env::arg(3), env::arg(4), env::arg(5), 5000) != 0 { return 12; }\n'
            '    io::println("SALUS_TEST_OK");\n'
            "    return 0;\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pacs_atexit_") as tmp:
            td = Path(tmp)
            (td / "store").mkdir()
            certs = helpers.generate_mtls_certs(td)
            assert certs is not None
            src = td / "plain_first.sal"
            exe = td / "plain_first_bin"
            src.write_text(sal_src, encoding="utf-8")
            cmd = _salus_build_cmd("-o", str(exe))
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run(
                [str(exe), str(td / "store"), certs["server_cert"], certs["server_key"],
                 certs["ca"], certs["client_cert"], certs["client_key"]],
                capture_output=True, text=True, timeout=15, env=_run_env(),
            )
            self.assertEqual(run.returncode, 0, f"plain-first PACS TLS atexit failed:\n{run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, run.stdout + run.stderr)

    def test_kcenon_ordered_pool_first_cancel_pending(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        import shutil
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        meta = json.loads(subprocess.run(_deps_build_cmd("pool"), capture_output=True, text=True, check=True).stdout)
        link_args = meta["link_args"]
        rt_lib = _rt_lib_path()
        cpp_src = r"""
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
};
static int32_t gate_cb(void* raw) {
    auto* g = static_cast<Gate*>(raw);
    std::unique_lock<std::mutex> l(g->mu);
    g->entered = true;
    g->cv.notify_all();
    g->cv.wait(l, [&] { return g->release; });
    return 11;
}
static int32_t count_cb(void* raw) {
    static_cast<std::atomic<int>*>(raw)->fetch_add(1, std::memory_order_relaxed);
    return 22;
}
int main() {
    const int32_t prios[] = {SALUS_RT_PRIO_HIGH, SALUS_RT_PRIO_NORMAL};
    const int32_t cnts[] = {2};
    int32_t op = salus_rt_pool_create_ordered(1, prios, cnts);
    if (op < 1) return 1;
    Gate g;
    int64_t jr = 0, jq = 0;
    std::atomic<int> queued_ran{0};
    if (salus_rt_pool_submit(op, SALUS_RT_PRIO_HIGH, gate_cb, &g, &jr) != SALUS_RT_OK) return 2;
    {
        std::unique_lock<std::mutex> l(g.mu);
        if (!g.cv.wait_for(l, std::chrono::seconds(5), [&] { return g.entered; })) return 3;
    }
    if (salus_rt_pool_submit(op, SALUS_RT_PRIO_NORMAL, count_cb, &queued_ran, &jq) != SALUS_RT_OK) return 4;
    if (salus_rt_pool_cancel_pending(op) != SALUS_RT_OK) return 5;
    {
        std::lock_guard<std::mutex> l(g.mu);
        g.release = true;
        g.cv.notify_all();
    }
    int32_t out = 0;
    if (salus_rt_pool_wait(op, jr, &out) != SALUS_RT_OK || out != 11) return 6;
    if (salus_rt_pool_wait(op, jq, &out) != SALUS_RT_ERR_PANIC) return 7;
    if (queued_ran.load(std::memory_order_relaxed) != 0) return 8;
    if (salus_rt_pool_destroy(op) != SALUS_RT_OK) return 9;
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_ord_first_") as tmp:
            td = Path(tmp)
            harness_cpp = td / "ord_first.cpp"
            harness_bin = td / "ord_first"
            harness_cpp.write_text(cpp_src, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"ordered-first pool cancel failed rc={run.returncode}:\n{run.stderr}")

    def test_kcenon_normal_exit_cross_adapter_ordering(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a") or not live_link_enabled("libsalus_rt_kcenon_observability.a"):
            self.skipTest("kcenon pool and observability static libraries required")
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        pool_args = json.loads(subprocess.run(_deps_build_cmd("pool"), capture_output=True, text=True, check=True).stdout)["link_args"]
        obs_args = json.loads(subprocess.run(_deps_build_cmd("observability"), capture_output=True, text=True, check=True).stdout)["link_args"]
        adapter_args = [a for a in (pool_args + obs_args) if "libsalus_rt_kcenon_" in a]
        upstream_args = list(dict.fromkeys(a for a in (pool_args + obs_args) if "libsalus_rt_kcenon_" not in a))
        rt_lib = _rt_lib_path()
        cpp_src = r"""
#include "salus_rt_observability.h"
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <unistd.h>

struct LogCtx {
    int32_t log_handle = -1;
    std::atomic<int> in_flight{0};
    std::atomic<int> completed{0};
    std::atomic<int> api_failures{0};
};

struct OuterShutdownAuditGuard {
    LogCtx* ctx = nullptr;
    ~OuterShutdownAuditGuard() {
        if (!ctx) return;
        if (ctx->api_failures.load(std::memory_order_acquire) != 0) _exit(91);
        if (ctx->completed.load(std::memory_order_acquire) < 2) _exit(92);
        // After quiesce and atexit teardown, calls must fail closed cleanly (no UAF).
        if (salus_rt_metric_counter_inc("cross_adapter_post", 1) != SALUS_OBS_ERR_IO) _exit(93);
        if (salus_rt_log_write(ctx->log_handle, 1, "post", "patient_name=Alice_CROSS") != SALUS_OBS_ERR_NOT_FOUND) _exit(94);
        const int32_t post_ph = salus_rt_pool_create(1);
        if (post_ph != SALUS_RT_ERR_CLOSED) _exit(95);
    }
};

static int32_t worker_log_cb(void* raw) {
    auto* ctx = static_cast<LogCtx*>(raw);
    ctx->in_flight.fetch_add(1, std::memory_order_acq_rel);
    for (int i = 0; i < 4; ++i) {
        if (salus_rt_log_write(ctx->log_handle, 1, "worker", "patient_name=Alice_CROSS status=ok") != SALUS_OBS_OK) {
            ctx->api_failures.fetch_add(1, std::memory_order_acq_rel);
        }
        if (salus_rt_metric_counter_inc("cross_adapter_ticks", 1) != SALUS_OBS_OK) {
            ctx->api_failures.fetch_add(1, std::memory_order_acq_rel);
        }
        if (salus_rt_metric_hist_observe_ms("cross_adapter_ms", 2) != SALUS_OBS_OK) {
            ctx->api_failures.fetch_add(1, std::memory_order_acq_rel);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ctx->completed.fetch_add(1, std::memory_order_release);
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    static OuterShutdownAuditGuard outer_guard;
    static LogCtx ctx;
    outer_guard.ctx = &ctx;

    const bool obs_first = (argv[2][0] == 'o');
    int32_t ph = -1;
    int32_t lh = -1;
    if (obs_first) {
        // Construct ObsState BEFORE KcenonPoolRegistry so reverse atexit destroys KcenonPoolRegistry first.
        lh = salus_rt_log_open(argv[1]);
        if (lh < 1) return 3;
        if (salus_rt_metric_counter_inc("cross_adapter_boot", 1) != 0) return 4;
        ph = salus_rt_pool_create(2);
        if (ph < 1) return 2;
    } else {
        // Construct KcenonPoolRegistry BEFORE ObsState so reverse atexit hits ObsState first.
        ph = salus_rt_pool_create(2);
        if (ph < 1) return 2;
        lh = salus_rt_log_open(argv[1]);
        if (lh < 1) return 3;
        if (salus_rt_metric_counter_inc("cross_adapter_boot", 1) != 0) return 4;
    }

    ctx.log_handle = lh;
    for (int i = 0; i < 32; ++i) {
        int64_t jid = 0;
        if (salus_rt_pool_submit(ph, SALUS_RT_PRIO_NORMAL, worker_log_cb, &ctx, &jid) != SALUS_RT_OK) {
            return 5;
        }
    }
    while (ctx.in_flight.load(std::memory_order_acquire) < 2 ||
           ctx.completed.load(std::memory_order_acquire) < 1) {
        std::this_thread::yield();
    }
    // Intentionally return without closing log or destroying pool: tests normal-exit quiesce.
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_cross_exit_") as tmp:
            td = Path(tmp)
            harness_cpp = td / "cross_exit.cpp"
            harness_bin = td / "cross_exit"
            harness_cpp.write_text(cpp_src, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(adapter_args)
            cmd.extend(upstream_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            for mode in ("pool_first", "obs_first"):
                for run_idx in range(8):
                    run_log = td / f"worker_{mode}_{run_idx}.log"
                    run = subprocess.run([str(harness_bin), str(run_log), mode], capture_output=True, text=True, timeout=15, env=_run_env())
                    self.assertEqual(run.returncode, 0, f"cross-adapter exit {mode} run {run_idx} failed rc={run.returncode}:\n{run.stderr}")
                    log_lines = run_log.read_text(encoding="utf-8").splitlines()
                    self.assertGreaterEqual(len(log_lines), 8, f"too few log lines for {mode} run {run_idx}: {len(log_lines)}")
                    for lidx, line in enumerate(log_lines):
                        self.assertNotIn("Alice_CROSS", line, f"leak in {mode} run {run_idx} line {lidx}: {line!r}")
                        self.assertIn("[REDACTED_PHI]", line, f"missing redaction in {mode} run {run_idx} line {lidx}: {line!r}")

    def test_kcenon_cpujobpool_self_shutdown_and_reentrant_dtor(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        cxx = None
        for cand in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
            if cand and shutil.which(cand):
                cxx = shutil.which(cand)
                break
        if not cxx:
            self.skipTest("no C++ compiler found")

        meta = json.loads(subprocess.run(_deps_build_cmd("pool"), capture_output=True, text=True, check=True).stdout)
        link_args = meta["link_args"]
        rt_lib = _rt_lib_path()
        proto_dir = ROOT / "compiler/prototype"
        cpp_src = r"""
#include "cpu_job_pool.hpp"
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

using salus::coop::CpuJobPool;

namespace {
const CpuJobPool::ExternalPoolOps kKcenonOps{
    +[]() { return salus_rt_pool_backend_name(); },
    +[](std::int32_t w) { return salus_rt_pool_create(w); },
    +[](std::int32_t w, const std::int32_t* p, const std::int32_t* c) {
        return salus_rt_pool_create_ordered(w, p, c);
    },
    +[](std::int32_t h, std::int32_t p, void* ctx, std::int64_t* out_id) {
        return salus_rt_pool_submit_with_claim(h, p, &CpuJobPool::external_trampoline, ctx, out_id);
    },
    +[](std::int32_t h, std::int64_t jid) { return salus_rt_pool_cancel_job(h, jid); },
    +[](std::int32_t h) { return salus_rt_pool_cancel_pending(h); },
    +[](std::int32_t h) { return salus_rt_pool_peak_active(h); },
    +[](std::int32_t h) { return salus_rt_pool_claims(h); },
    +[](std::int32_t h) { return salus_rt_pool_queued_count(h); },
    +[](std::int32_t h) { return salus_rt_pool_destroy(h); },
    +[](std::int32_t h, std::int64_t jid, std::int32_t* out) {
        return salus_rt_pool_wait(h, jid, out);
    },
};

struct ReentrantCapture {
    CpuJobPool* pool = nullptr;
    std::atomic<int>* dtor_calls = nullptr;
    std::atomic<int>* true_returns = nullptr;
    std::mutex* gate_mu = nullptr;
    std::condition_variable* gate_cv = nullptr;
    bool* gate_release = nullptr;
    ~ReentrantCapture() {
        if (pool) {
            dtor_calls->fetch_add(1, std::memory_order_relaxed);
            if (pool->try_shut_down()) {
                true_returns->fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (gate_mu && gate_cv && gate_release) {
            {
                std::lock_guard<std::mutex> l(*gate_mu);
                *gate_release = true;
            }
            gate_cv->notify_all();
        }
    }
};
}  // namespace

int main() {
    CpuJobPool::set_external_backend(&kKcenonOps);

    // 1. Worker self try_shut_down() returns false without self-join.
    {
        CpuJobPool pool(2);
        auto fut = pool.submit([&]() -> int { return pool.try_shut_down() ? 1 : 0; });
        if (fut.get() != 0) return 1;
        if (!pool.try_shut_down()) return 2;
    }

    // 2. Reentrant capture destructor inside try_shut_down() returns false.
    {
        std::mutex g_mu;
        std::condition_variable g_cv;
        bool g_entered = false;
        bool g_release = false;
        std::atomic<int> dtor_calls{0};
        std::atomic<int> true_returns{0};

        CpuJobPool pool(1, {{salus::JobPriority::High, salus::JobPriority::Normal}});
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, salus::JobPriority::High, [&](CpuJobPool::Claim) -> int {
            std::unique_lock<std::mutex> l(g_mu);
            g_entered = true;
            g_cv.notify_all();
            g_cv.wait(l, [&] { return g_release; });
            return 10;
        }});
        auto f0 = std::move(pool.submit_prioritized(0, std::move(b0)).front());
        {
            std::unique_lock<std::mutex> l(g_mu);
            if (!g_cv.wait_for(l, std::chrono::seconds(5), [&] { return g_entered; })) return 10;
        }
        std::future<int> f1;
        {
            auto cap = std::make_shared<ReentrantCapture>();
            cap->pool = &pool;
            cap->dtor_calls = &dtor_calls;
            cap->true_returns = &true_returns;
            cap->gate_mu = &g_mu;
            cap->gate_cv = &g_cv;
            cap->gate_release = &g_release;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back(CpuJobPool::Job{2, salus::JobPriority::Normal, [cap](CpuJobPool::Claim) -> int { return 20; }});
            f1 = std::move(pool.submit_prioritized(0, std::move(b1)).front());
        }
        if (!pool.try_shut_down()) return 11;
        if (dtor_calls.load() != 1 || true_returns.load() != 0) return 12;
        if (f0.get() != 10) return 13;
        (void)f1;
    }

    // 3. Worker calls cancel_pending() destroying queued capture whose dtor calls try_shut_down() -> false.
    {
        std::mutex m;
        std::condition_variable cv;
        bool allow = false;
        std::atomic<int> dtor_calls{0};
        std::atomic<int> true_returns{0};
        CpuJobPool pool(1, {{salus::JobPriority::High, salus::JobPriority::Normal}});
        std::future<int> f_queued;
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, salus::JobPriority::High, [&](CpuJobPool::Claim) -> int {
            {
                std::unique_lock<std::mutex> l(m);
                cv.wait(l, [&] { return allow; });
            }
            pool.cancel_pending();
            return 30;
        }});
        auto f0 = std::move(pool.submit_prioritized(0, std::move(b0)).front());
        {
            auto cap = std::make_shared<ReentrantCapture>();
            cap->pool = &pool;
            cap->dtor_calls = &dtor_calls;
            cap->true_returns = &true_returns;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back(CpuJobPool::Job{2, salus::JobPriority::Normal, [cap](CpuJobPool::Claim) -> int { return 31; }});
            f_queued = std::move(pool.submit_prioritized(0, std::move(b1)).front());
        }
        {
            std::lock_guard<std::mutex> l(m);
            allow = true;
        }
        cv.notify_all();
        if (f0.get() != 30) return 20;
        if (dtor_calls.load() != 1 || true_returns.load() != 0) return 21;
        if (!pool.try_shut_down()) return 22;
        (void)f_queued;
    }

    // 4 & 5 (MAJOR-07): kcenon worker releases last std::shared_ptr<CpuJobPool> via reset and via lambda drop.
    {
        auto sp = std::make_shared<CpuJobPool>(1);
        auto f = sp->submit([pool_copy = sp]() mutable -> int {
            pool_copy.reset();
            return 51;
        });
        sp.reset();
        if (f.get() != 51) return 30;
    }
    {
        auto sp = std::make_shared<CpuJobPool>(2);
        auto f = sp->submit([pool_copy = sp]() -> int {
            (void)pool_copy;
            return 52;
        });
        sp.reset();
        if (f.get() != 52) return 31;
    }

    CpuJobPool::set_external_backend(nullptr);
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_cpujobpool_") as tmp:
            td = Path(tmp)
            harness_cpp = td / "cpujobpool_live.cpp"
            harness_bin = td / "cpujobpool_live"
            harness_cpp.write_text(cpp_src, encoding="utf-8")
            cmd = [
                cxx, "-std=c++20", "-pthread", "-O2",
                f"-I{ROOT / 'runtime/abi'}",
                f"-I{proto_dir / 'runtime'}",
                f"-I{proto_dir / 'frontend'}",
                str(harness_cpp),
            ]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=15, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon CpuJobPool guard test failed rc={run.returncode}:\n{run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
