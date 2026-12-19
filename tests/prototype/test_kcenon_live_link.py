#!/usr/bin/env python3
"""Live-linked kcenon static library integration tests for Salus native binaries.

Manifest/resolver tests always run (zero external dependencies).
Live static-link tests run whenever built kcenon archives are present under
.salus-build/kcenon-build or when SALUS_TEST_KCENON_LIVE=1 is set.
"""
import json
import os
import re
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
KCENON_BUILD_DIR = ROOT / (
    ".salus-build/kcenon-build-asan"
    if os.environ.get("SALUS_TEST_SANITIZERS", "").strip() == "1"
    else ".salus-build/kcenon-build"
)
SANITIZERS_ENABLED = os.environ.get("SALUS_TEST_SANITIZERS", "").strip() == "1"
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
    cmd = [sys.executable, "-B", str(DEPS_TOOL), "--build", "--adapter", adapter_name]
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
            if os.name == "posix":
                self.assertEqual(audit_file.stat().st_mode & 0o777, 0o600, "kcenon audit log must be 0600")
                self.assertEqual(ops_file.stat().st_mode & 0o777, 0o600, "kcenon ops log must be 0600")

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
            if ds.get_sha256("7FE00010") != px_sha { return 21; }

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

    def test_kcenon_thread_exec_live_10k_tasks_and_local_set(self):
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
#include "salus_rt_exec.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_set>

struct SendTask {
    std::atomic<int>* completed;
    std::mutex* tid_mu;
    std::unordered_set<std::thread::id>* tids;
    int step = 0;
};

static int32_t send_poll(void* raw, salus_rt_poll_context* cx) {
    auto* t = static_cast<SendTask*>(raw);
    if (t->step == 0) {
        t->step = 1;
        salus_rt_waker_wake(cx->waker);
        return SALUS_RT_POLL_PENDING;
    }
    {
        std::lock_guard<std::mutex> lock(*t->tid_mu);
        t->tids->insert(std::this_thread::get_id());
    }
    t->completed->fetch_add(1, std::memory_order_relaxed);
    return SALUS_RT_POLL_READY;
}
static void send_drop(void* raw) { delete static_cast<SendTask*>(raw); }

struct LocalTask {
    std::thread::id caller_tid;
    std::atomic<int>* completed;
    std::atomic<int>* wrong_tid;
    int step = 0;
};

static int32_t local_poll(void* raw, salus_rt_poll_context* cx) {
    auto* t = static_cast<LocalTask*>(raw);
    if (std::this_thread::get_id() != t->caller_tid) {
        t->wrong_tid->fetch_add(1, std::memory_order_relaxed);
    }
    if (t->step == 0) {
        t->step = 1;
        salus_rt_waker_wake(cx->waker);
        return SALUS_RT_POLL_PENDING;
    }
    t->completed->fetch_add(1, std::memory_order_relaxed);
    return SALUS_RT_POLL_READY;
}
static void local_drop(void* raw) { delete static_cast<LocalTask*>(raw); }

int main() {
    if (std::strcmp(salus_rt_exec_backend_name(), "kcenon::thread") != 0) return 1;
    const int32_t h = salus_rt_exec_create(4);
    if (h < 1 || salus_rt_exec_worker_count(h) != 4) return 2;

    constexpr int kSend = 10000;
    constexpr int kLocal = 400;
    std::atomic<int> send_done{0};
    std::mutex tid_mu;
    std::unordered_set<std::thread::id> worker_tids;
    for (int i = 0; i < kSend; ++i) {
        auto* task = new SendTask{&send_done, &tid_mu, &worker_tids};
        if (salus_rt_exec_spawn_send(h, send_poll, send_drop, task, nullptr) != SALUS_RT_EXEC_OK) {
            send_drop(task);
            return 3;
        }
    }
    std::atomic<int> local_done{0};
    std::atomic<int> wrong_tid{0};
    const std::thread::id caller = std::this_thread::get_id();
    for (int i = 0; i < kLocal; ++i) {
        auto* task = new LocalTask{caller, &local_done, &wrong_tid};
        if (salus_rt_exec_spawn_local(h, local_poll, local_drop, task, nullptr) != SALUS_RT_EXEC_OK) {
            local_drop(task);
            return 4;
        }
    }

    uint64_t total_completed = 0;
    if (salus_rt_exec_run_until_idle(h, &total_completed) != SALUS_RT_EXEC_OK) return 5;
    if (send_done.load() != kSend) return 6;
    if (local_done.load() != kLocal || wrong_tid.load() != 0) return 7;
    if (total_completed != static_cast<uint64_t>(kSend + kLocal)) return 8;
    if (worker_tids.empty() || worker_tids.size() > 4) return 9;
    if (salus_rt_exec_live_tasks(h) != 0) return 10;
    if (salus_rt_exec_destroy(h) != SALUS_RT_EXEC_OK) return 11;
    if (salus_rt_exec_destroy(h) != SALUS_RT_EXEC_ERR_NOT_FOUND) return 12;
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="salus_kcenon_exec_abi_") as tmp:
            harness_cpp = Path(tmp) / "exec_harness.cpp"
            harness_bin = Path(tmp) / "exec_harness"
            harness_cpp.write_text(cpp_harness, encoding="utf-8")
            cmd = [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ROOT / 'runtime/abi'}", str(harness_cpp)]
            if SANITIZERS_ENABLED:
                cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"])
            cmd.extend(link_args)
            cmd.extend([str(rt_lib), "-o", str(harness_bin)])
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, f"kcenon exec ABI compile failed:\n{comp.stderr}")
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=30, env=_run_env())
            self.assertEqual(run.returncode, 0, f"kcenon exec ABI harness failed rc={run.returncode}:\n{run.stderr}")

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


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
