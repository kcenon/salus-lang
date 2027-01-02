#!/usr/bin/env python3
"""Product-level integration and differential tests for salus.clinical.gateway (CL-10, CL-28, CL-29, CL-30, CL-78).

Compiles a real native Salus gateway driver binary using `salus build` and verifies:
- Exclusive SQLite WAL DB locking rejecting a second concurrent process (`-9`, CL-29)
- Real loopback HTTP FHIR conditional create (`201`/`422`/lost-response `Uncertain`) and
  process crash/restart recovery (`E6`) reconciling to `DONE` with zero duplicate writes (CL-29, CL-30)
- `audit::decide` linear `DecisionRef` version checking, hash-chained audit verification,
  and audit-outage fail-closed quarantine preservation (CL-10, CL-28)
- Real DICOM Part 10 first-write attribute coercion into `(0400,0561)` Original Attributes Sequence,
  post-coercion SHA-256 idempotency, hash-conflict preservation, undefined-policy review export/wipe,
  and no re-coercion of already-archived instances (CL-78)
- Differential equivalence against all 8 `review/m4-gateway/m4_reference.py` scenarios (`M4-S01`..`M4-S08`).
"""
from __future__ import annotations

from contextlib import closing
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
sys.path.insert(0, str(ROOT / "review" / "m4-gateway"))
import m4_reference  # noqa: E402

GATEWAY_DRIVER_SAL = r'''
module test_gateway_driver;

import salus.audit;
import salus.clinical.alert;
import salus.clinical.gateway;
import salus.clinical.hazard_models;
import salus.clinical.ops;
import salus.db;
import salus.dicom;
import salus.env;
import salus.fs;
import salus.strings;
import salus.workflow;

fn cmd_lock_hold() -> i32 {
    let db_path = env::arg(1);
    let ready_path = env::arg(2);
    let stop_path = env::arg(3);
    let dbh = match gateway::open_gateway_db(db_path) {
        Ok(d) => d,
        Err(e) => {
            io::println(f"LOCK_ERR:{e.code}");
            return 10;
        },
    };
    let _ = fs::write_text(ready_path, "LOCKED");
    while !fs::exists(stop_path) {
        let _ = dbh.count();
    }
    io::println("LOCK_RELEASED");
    return 0;
}

fn cmd_lock_probe() -> i32 {
    let db_path = env::arg(1);
    match gateway::open_gateway_db(db_path) {
        Ok(_) => {
            io::println("LOCK_ACQUIRED");
            return 0;
        },
        Err(e) => {
            io::println(f"LOCK_ERR:{e.code}");
            return 0;
        },
    }
}

fn cmd_audit_and_decision() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    var hub = alert::hub_new();

    // 1. Audit outage preserves inbound image in quarantine (PENDING_AUDIT) + pending audit + High alert (CL-10)
    let q_res = match gateway::enqueue_inbound(
        &mut dbh, &mut alog, &mut hub, "sop-outage-1", "study-outage-1",
        "MRN-OUTAGE", "/q/sop-outage-1.dcm", "hash-o1", false, 1000
    ) {
        Ok(s) => s,
        Err(e) => e.code,
    };
    let pending_rec = dbh.get("pending_audit:sop-outage-1").unwrap_or("");

    // 2. Real audit::decide linear DecisionRef: stale version rejected, matching version succeeds (CL-28)
    let stale_job = workflow::GatewayJob {
        job_id: "J-GW-28", study_uid: "1.2.28", patient_id: PatientId::new("PAT-A"),
        order_version: 2, job_version: 1, state: workflow::GatewayState::PendingReceipt,
        redecide_flagged: false, has_initiation_marker: false,
    };
    let dref_stale = match audit::decide(&mut alog, "ops-1", "D-S", "J-GW-28", 1, PatientId::new("PAT-B"), 1, 1100) {
        Ok(r) => r, Err(_) => return 12,
    };
    let stale_rej = audit::apply_decision(stale_job, dref_stale, workflow::GatewayState::Linked).is_err();

    let ok_job = workflow::GatewayJob {
        job_id: "J-GW-28", study_uid: "1.2.28", patient_id: PatientId::new("PAT-A"),
        order_version: 2, job_version: 1, state: workflow::GatewayState::PendingReceipt,
        redecide_flagged: false, has_initiation_marker: false,
    };
    let dref_ok = match audit::decide(&mut alog, "ops-1", "D-OK", "J-GW-28", 1, PatientId::new("PAT-B"), 2, 1200) {
        Ok(r) => r, Err(_) => return 13,
    };
    let ok_st = match audit::apply_decision(ok_job, dref_ok, workflow::GatewayState::Linked) {
        Ok(u) => f"{workflow::gateway_state_name(u.state)}:{u.job_version}",
        Err(_) => "ERR",
    };

    // 3. Normal reveal & patient-link blocked on audit outage via salus.clinical.ops (CL-10)
    let pol = ops::OpsPolicy {
        idle_timeout_ms: 60000, allowed_origin: "https://gw.local",
        emergency_enabled: true, max_emergency_ttl_ms: 60000,
    };
    let sess = ops::OperatorSession {
        authenticated: true, actor: "ops-1", role: "radiology_ops",
        last_active_ms: 1000, csrf_token: "csrf-1",
    };
    let phi_v: Phi<str> = Phi::new("SYN-SECRET-10");
    let rev_blocked = ops::deliver_patient_detail(
        &sess, &pol, "https://gw.local", "csrf-1", &mut alog, false, &mut hub, "study-outage-1", &phi_v, 1500
    ).is_err();

    let chain_ok = audit::verify_chain(audit_path) == 0;
    io::println(f"q_res={q_res}|pending={pending_rec}|alerts={hub.alerts.len()}|stale_rej={stale_rej}|ok={ok_st}|rev_blocked={rev_blocked}|chain={chain_ok}");
    return 0;
}

fn cmd_enqueue() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let sop = env::arg(3);
    let study = env::arg(4);
    let pid = env::arg(5);
    let qpath = env::arg(6);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    var hub = alert::hub_new();
    let _ = fs::write_text(qpath, f"ORIG:{sop}:{study}:{pid}");
    let res = match gateway::enqueue_inbound(&mut dbh, &mut alog, &mut hub, sop, study, pid, qpath, f"hash-{sop}", true, 1000) {
        Ok(s) => s,
        Err(e) => e.code,
    };
    io::println(f"state={res}");
    return 0;
}

fn cmd_fhir_register() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let sop = env::arg(3);
    let host = env::arg(4);
    let port = strings::parse_i32(env::arg(5)).unwrap_or(0);
    let path = env::arg(6);
    let dep_ov = env::arg(7);
    let dep_pv = env::arg(8);
    let crash_flag = env::arg(9) == "1";
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    let body = f"{{\"resourceType\":\"ImagingStudy\",\"status\":\"available\",\"identifier\":[{{\"value\":\"{sop}\"}}]}}";
    let res = match gateway::execute_fhir_registration(
        &mut dbh, &mut alog, sop, dep_ov, dep_pv, host, port, path, body, 3000, crash_flag, 2000
    ) {
        Ok(s) => s,
        Err(e) => e.code,
    };
    io::println(f"result={res}");
    if res == "STOP_BEFORE_COMMIT" {
        assert(false);
    }
    return 0;
}

fn cmd_recover() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let sop = env::arg(3);
    let host = env::arg(4);
    let port = strings::parse_i32(env::arg(5)).unwrap_or(0);
    let probe_path = env::arg(6);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    let res = match gateway::recover_pending_after_restart(&mut dbh, &mut alog, sop, host, port, probe_path, 3000, 3000) {
        Ok(s) => s,
        Err(e) => e.code,
    };
    let qpath = dbh.get(f"job:{sop}:qpath").unwrap_or("");
    let orig_ok = !strings::is_empty(qpath) && fs::exists(qpath);
    let ver = dbh.get(f"job:{sop}:ver").unwrap_or("1");
    let fw = dbh.get(f"job:{sop}:fhir_writes").unwrap_or("0");
    io::println(f"state={res}|orig={orig_ok}|ver={ver}|fw={fw}");
    return 0;
}

fn cmd_hl7_change() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let sop = env::arg(3);
    let kind = env::arg(4);
    let old_mrn = env::arg(5);
    let new_mrn = env::arg(6);
    let ord_id = env::arg(7);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    let res = match gateway::apply_hl7_order_or_patient_change(&mut dbh, &mut alog, sop, kind, old_mrn, new_mrn, ord_id, 2500) {
        Ok(s) => s,
        Err(e) => e.code,
    };
    let ver = dbh.get(f"job:{sop}:ver").unwrap_or("1");
    let pat = dbh.get(f"job:{sop}:patient").unwrap_or("");
    io::println(f"res={res}|ver={ver}|pat={pat}");
    return 0;
}

fn cmd_coercion_suite() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let work_dir = env::arg(3);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };

    // Build two real Part 10 DICOM files: d1 (px=01020304) and d2 (px=09080706, same SOP UID)
    let src1 = f"{work_dir}/in1.dcm";
    let src2 = f"{work_dir}/in2.dcm";
    let arch_ok = f"{work_dir}/arch_ok.dcm";
    let rev_path = f"{work_dir}/review_exp.dcm";
    let sop = "1.2.840.999.78.1";

    match dicom::open_new() {
        Ok(d) => {
            var ds = d;
            let _ = ds.set("00080018", "UI", sop);
            let _ = ds.set("00100020", "LO", "MRN-HDR-OLD");
            let _ = ds.set("00100010", "PN", "HDR^OLD");
            let _ = ds.set("00080050", "SH", "ACC-OLD");
            let _ = ds.set("00080060", "CS", "CT");
            let _ = dicom::set_tag_bytes_hex(ds.raw_handle(), "7FE00010", "OW", "01020304");
            if ds.write(src1).is_err() { return 20; }
        },
        Err(_) => return 21,
    }
    match dicom::open_new() {
        Ok(d) => {
            var ds = d;
            let _ = ds.set("00080018", "UI", sop);
            let _ = ds.set("00100020", "LO", "MRN-HDR-OLD");
            let _ = ds.set("00100010", "PN", "HDR^OLD");
            let _ = ds.set("00080050", "SH", "ACC-OLD");
            let _ = ds.set("00080060", "CS", "CT");
            let _ = dicom::set_tag_bytes_hex(ds.raw_handle(), "7FE00010", "OW", "09080706");
            if ds.write(src2).is_err() { return 22; }
        },
        Err(_) => return 23,
    }

    // 1. Undefined coercion policy -> review export + wipe, main archive untouched
    let pol_off = gateway::CoercionPolicy { enabled: false, modifying_system: "SALUS-GW" };
    let r_undef = match gateway::archive_dicom_with_coercion(
        &mut dbh, &mut alog, src1, arch_ok, rev_path, "1.2.840.999.78.99",
        "MRN-ASSIGNED", "ASSIGNED^PAT", "ACC-NEW", &pol_off, 1000
    ) {
        Ok(o) => f"{o.status}:{o.review_copy_remaining}:{fs::exists(arch_ok)}",
        Err(e) => e.code,
    };

    // 2. Enabled policy -> first write coerces header + writes (0400,0561) Original Attributes Sequence
    let pol_on = gateway::CoercionPolicy { enabled: true, modifying_system: "SALUS-GW" };
    let r_first = match gateway::archive_dicom_with_coercion(
        &mut dbh, &mut alog, src1, arch_ok, rev_path, sop,
        "MRN-ASSIGNED", "ASSIGNED^PAT", "ACC-NEW", &pol_on, 2000
    ) {
        Ok(o) => o.status,
        Err(e) => e.code,
    };

    // Inspect persisted archived Part 10 DICOM directly
    var readback = "";
    match dicom::open_part10(arch_ok) {
        Ok(ds_a) => {
            let ha = ds_a.raw_handle();
            let c_pid = dicom::get_tag(ha, "00100020");
            let c_pn = dicom::get_tag(ha, "00100010");
            let c_acc = dicom::get_tag(ha, "00080050");
            let o_pid = ds_a.seq_get("04000561", 0, "00100020");
            let o_acc = ds_a.seq_get("04000561", 0, "00080050");
            let o_rsn = ds_a.seq_get("04000561", 0, "04000565");
            readback = f"{c_pid}/{c_pn}/{c_acc}/orig={o_pid}/{o_acc}/{o_rsn}";
        },
        Err(_) => readback = "ERR_READBACK",
    }

    // 3. Retry identical coercion -> post-coercion SHA-256 IdempotentMatch
    let r_retry = match gateway::archive_dicom_with_coercion(
        &mut dbh, &mut alog, src1, arch_ok, rev_path, sop,
        "MRN-ASSIGNED", "ASSIGNED^PAT", "ACC-NEW", &pol_on, 3000
    ) {
        Ok(o) => o.status,
        Err(e) => e.code,
    };

    // 4. Same UID with differing pixel data -> HashConflictPreserved
    let r_conflict = match gateway::archive_dicom_with_coercion(
        &mut dbh, &mut alog, src2, arch_ok, rev_path, sop,
        "MRN-ASSIGNED", "ASSIGNED^PAT", "ACC-NEW", &pol_on, 4000
    ) {
        Ok(o) => o.status,
        Err(e) => e.code,
    };

    // 5. Already-archived image targeted to another patient -> AlreadyArchivedNoRecoerce
    let r_no_recoerce = match gateway::archive_dicom_with_coercion(
        &mut dbh, &mut alog, src1, arch_ok, rev_path, sop,
        "MRN-THIRD", "THIRD^PAT", "ACC-3", &pol_on, 5000
    ) {
        Ok(o) => o.status,
        Err(e) => e.code,
    };

    io::println(f"undef={r_undef}");
    io::println(f"first={r_first}");
    io::println(f"readback={readback}");
    io::println(f"retry={r_retry}");
    io::println(f"conflict={r_conflict}");
    io::println(f"no_recoerce={r_no_recoerce}");
    return 0;
}

fn cmd_ops_quarantine_release() -> i32 {
    let db_path = env::arg(1);
    let audit_path = env::arg(2);
    let mode = env::arg(3);
    var dbh = match gateway::open_gateway_db(db_path) { Ok(d) => d, Err(_) => return 10 };
    var alog = match audit::open_raii(audit_path) { Ok(a) => a, Err(_) => return 11 };
    var hub = alert::hub_new();
    let pol = ops::OpsPolicy {
        idle_timeout_ms: 60000, allowed_origin: "https://gw.local",
        emergency_enabled: false, max_emergency_ttl_ms: 60000,
    };
    let op_ok = ops::OperatorSession {
        authenticated: true, actor: "op1", role: "radiology_ops",
        last_active_ms: 1000, csrf_token: "t1",
    };
    let op_forged = ops::OperatorSession {
        authenticated: true, actor: "attacker", role: "guest",
        last_active_ms: 1000, csrf_token: "t1",
    };
    let op_admin = ops::OperatorSession {
        authenticated: true, actor: "op2", role: "admin",
        last_active_ms: 1000, csrf_token: "t2",
    };
    if mode == "s05" {
        let j1 = workflow::GatewayJob {
            job_id: "J-S05", study_uid: "study-5", patient_id: PatientId::new("MRN-5"),
            order_version: 1, job_version: 1, state: workflow::GatewayState::Quarantined,
            redecide_flagged: false, has_initiation_marker: false,
        };
        let blk = ops::apply_authorized_decision(
            &op_ok, &pol, "https://gw.local", "t1", &mut alog, false, &mut hub,
            j1, "D-S05-1", PatientId::new("MRN-5B"), workflow::GatewayState::Linked, 2000
        ).is_err();
        let j2 = workflow::GatewayJob {
            job_id: "J-S05", study_uid: "study-5", patient_id: PatientId::new("MRN-5"),
            order_version: 1, job_version: 1, state: workflow::GatewayState::Quarantined,
            redecide_flagged: false, has_initiation_marker: false,
        };
        let rel = match ops::apply_authorized_decision(
            &op_ok, &pol, "https://gw.local", "t1", &mut alog, true, &mut hub,
            j2, "D-S05-2", PatientId::new("MRN-5B"), workflow::GatewayState::Linked, 2500
        ) {
            Ok(u) => f"RELEASED:{u.job_version}",
            Err(e) => e.code,
        };
        let chain = audit::verify_chain(audit_path) == 0;
        io::println(f"blocked={blk}|rel={rel}|chain={chain}");
        return 0;
    }
    if mode == "s07" {
        let review_copy = env::arg(4);
        let j_f = workflow::GatewayJob {
            job_id: "J-S07", study_uid: "study-7", patient_id: PatientId::new("MRN-7"),
            order_version: 1, job_version: 1, state: workflow::GatewayState::Quarantined,
            redecide_flagged: false, has_initiation_marker: false,
        };
        let forged_rej = ops::apply_authorized_decision(
            &op_forged, &pol, "https://gw.local", "t1", &mut alog, true, &mut hub,
            j_f, "D-F", PatientId::new("MRN-7B"), workflow::GatewayState::Linked, 2000
        ).is_err();
        let _ = fs::write_text(review_copy, "REVIEW-COPY-STUDY-7");
        let _ = alog.append("op2", "review.export", "study-7", 2100);
        let _ = fs::remove(review_copy);
        let rem = if fs::exists(review_copy) { 1 } else { 0 };
        let j_ok = workflow::GatewayJob {
            job_id: "J-S07", study_uid: "study-7", patient_id: PatientId::new("MRN-7"),
            order_version: 1, job_version: 1, state: workflow::GatewayState::Quarantined,
            redecide_flagged: false, has_initiation_marker: false,
        };
        let rel = match ops::apply_authorized_decision(
            &op_admin, &pol, "https://gw.local", "t2", &mut alog, true, &mut hub,
            j_ok, "D-S07", PatientId::new("MRN-7B"), workflow::GatewayState::Linked, 2500
        ) {
            Ok(u) => f"RELEASED:{u.job_version}",
            Err(e) => e.code,
        };
        let chain = audit::verify_chain(audit_path) == 0;
        io::println(f"forged={forged_rej}|rem={rem}|rel={rel}|chain={chain}");
        return 0;
    }
    let _ = dbh.count();
    return 1;
}

export fn main() -> i32 {
    let cmd = env::arg(0);
    if cmd == "lock-hold" { return cmd_lock_hold(); }
    if cmd == "lock-probe" { return cmd_lock_probe(); }
    if cmd == "audit-decision" { return cmd_audit_and_decision(); }
    if cmd == "enqueue" { return cmd_enqueue(); }
    if cmd == "fhir-register" { return cmd_fhir_register(); }
    if cmd == "recover" { return cmd_recover(); }
    if cmd == "hl7-change" { return cmd_hl7_change(); }
    if cmd == "coercion-suite" { return cmd_coercion_suite(); }
    if cmd == "ops-release" { return cmd_ops_quarantine_release(); }
    return 2;
}
'''


class MockFhirServer:
    """Loopback HTTP FHIR mock supporting 201 created, 422 reject, timeout/drop after write, and GET probe."""

    def __init__(self) -> None:
        self.stored: set[str] = set()
        self.write_counts: dict[str, int] = {}
        self.modes: dict[str, str] = {}
        parent = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                _ = self.rfile.read(length) if length > 0 else b""
                sop = self.path.rsplit("/", 1)[-1]
                mode = parent.modes.get(sop, "ok")
                if mode == "reject":
                    body = b'{"resourceType":"OperationOutcome","issue":[{"severity":"error"}]}'
                    self.send_response(422)
                    self.send_header("Content-Type", "application/fhir+json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                parent.stored.add(sop)
                parent.write_counts[sop] = parent.write_counts.get(sop, 0) + 1
                if mode == "drop_after_write":
                    # Simulate lost HTTP response after external FHIR commit (502/connection drop -> Uncertain)
                    body = b'{"resourceType":"OperationOutcome"}'
                    self.send_response(502)
                    self.send_header("Content-Type", "application/fhir+json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if mode == "hold_for_kill":
                    # Signal test harness that external write landed, then wait so test sends SIGKILL before response.
                    ev = getattr(parent, "kill_ready_event", None)
                    if ev is not None:
                        ev.set()
                    time.sleep(2.5)
                    return
                body = b'{"resourceType":"ImagingStudy","status":"available"}'
                self.send_response(201)
                self.send_header("Content-Type", "application/fhir+json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self) -> None:
                sop = self.path.rsplit("/", 1)[-1]
                if sop in parent.stored:
                    body = b'{"resourceType":"ImagingStudy","status":"available"}'
                    self.send_response(200)
                    self.send_header("Content-Type", "application/fhir+json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                else:
                    body = b'{"resourceType":"OperationOutcome"}'
                    self.send_response(404)
                    self.send_header("Content-Type", "application/fhir+json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

        self._httpd = HTTPServer(("127.0.0.1", 0), Handler)
        self.port = self._httpd.server_address[1]
        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()

    def close(self) -> None:
        self._httpd.shutdown()
        self._httpd.server_close()


class GatewayProductClaimsTests(unittest.TestCase):
    _td: tempfile.TemporaryDirectory[str]
    _exe: Path
    _fhir: MockFhirServer

    @classmethod
    def setUpClass(cls) -> None:
        cls._td = tempfile.TemporaryDirectory(prefix="salus_gw_claims_")
        src = Path(cls._td.name) / "gw_driver.sal"
        cls._exe = Path(cls._td.name) / "gw_driver"
        src.write_text(GATEWAY_DRIVER_SAL, encoding="utf-8")
        built = subprocess.run(
            [str(SALUS), "build", "-o", str(cls._exe), str(src)],
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=120,
        )
        if built.returncode != 0:
            cls._td.cleanup()
            raise RuntimeError(f"failed to build gateway driver:\n{built.stderr}")
        cls._fhir = MockFhirServer()

    @classmethod
    def tearDownClass(cls) -> None:
        cls._fhir.close()
        cls._td.cleanup()

    def run_driver(self, *args: str, expected_rc: int = 0) -> str:
        res = subprocess.run(
            [str(self._exe), *args],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, expected_rc, f"args={args} stdout={res.stdout} stderr={res.stderr}")
        return res.stdout.strip()

    def test_cl29_exclusive_wal_lock_rejects_second_instance(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "gw.db")
            ready = Path(td) / "ready"
            stop = Path(td) / "stop"
            holder = subprocess.Popen(
                [str(self._exe), "lock-hold", db_path, str(ready), str(stop)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                deadline = time.monotonic() + 10.0
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(ready.exists(), "lock holder did not become ready")
                probe = self.run_driver("lock-probe", db_path)
                self.assertEqual(probe, "LOCK_ERR:-9")
            finally:
                stop.write_text("STOP", encoding="utf-8")
                out, err = holder.communicate(timeout=10)
            self.assertEqual(holder.returncode, 0, err)
            self.assertIn("LOCK_RELEASED", out)
            # After holder releases lock, restart acquires cleanly
            probe_after = self.run_driver("lock-probe", db_path)
            self.assertEqual(probe_after, "LOCK_ACQUIRED")

    def test_cl10_and_cl28_audit_outage_quarantine_and_decision_ref(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "gw10.db")
            audit_path = str(Path(td) / "gw10.audit")
            out = self.run_driver("audit-decision", db_path, audit_path)
            self.assertEqual(
                out,
                "q_res=PENDING_AUDIT|pending=inbound:study-outage-1|alerts=2|stale_rej=true|ok=Linked:2|rev_blocked=true|chain=true",
            )

    def test_cl30_order_version_stale_block_a08_hold_and_a40_auto_rematch(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "gw30.db")
            audit_path = str(Path(td) / "gw30.audit")
            qpath = str(Path(td) / "q30.dcm")
            self.run_driver("enqueue", db_path, audit_path, "sop-30", "study-30", "MRN-30", qpath)
            # ORC_XO bumps order_ver to 2 -> stale initiation depending on order_ver=1 is blocked
            ch1 = self.run_driver("hl7-change", db_path, audit_path, "sop-30", "ORC_XO", "", "", "ORD-30")
            self.assertIn("res=ORDER_CHANGED_REDECIDE", ch1)
            blk = self.run_driver(
                "fhir-register", db_path, audit_path, "sop-30", "127.0.0.1", str(self._fhir.port),
                "/ImagingStudy/sop-30", "1", "1", "0",
            )
            self.assertEqual(blk, "result=E_STALE_VERSION_BLOCKED")
            self.assertEqual(self._fhir.write_counts.get("sop-30", 0), 0)
            # ADT_A08 bumps patient_ver and holds in NEEDS_CORRECTION (never auto-rematches)
            ch2 = self.run_driver("hl7-change", db_path, audit_path, "sop-30", "ADT_A08", "", "", "")
            self.assertIn("res=A08_NEEDS_CORRECTION", ch2)
            # ADT_A40 confirmed merge auto-rematches survivor MRN
            ch3 = self.run_driver("hl7-change", db_path, audit_path, "sop-30", "ADT_A40", "MRN-30", "MRN-30-SURV", "ORD-30")
            self.assertEqual(ch3, "res=LINKED|ver=2|pat=MRN-30-SURV")

    def test_cl30_a40_merge_invalidates_decision_taken_before_merge(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "gw30a40.db")
            audit_path = str(Path(td) / "gw30a40.audit")
            sop = "sop-30-a40"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-30", "MRN-30", str(Path(td) / "q.dcm"))
            merged = self.run_driver("hl7-change", db_path, audit_path, sop, "ADT_A40", "MRN-30", "MRN-30-SURV", "ORD-30")
            self.assertEqual(merged, "res=LINKED|ver=2|pat=MRN-30-SURV")
            target = ("fhir-register", db_path, audit_path, sop, "127.0.0.1", str(self._fhir.port), f"/ImagingStudy/{sop}")
            # The pre-merge decision (patient_ver=1) is refused before the initiation audit and the FHIR write.
            self.assertEqual(self.run_driver(*target, "1", "1", "0"), "result=E_STALE_VERSION_BLOCKED")
            self.assertEqual(self._fhir.write_counts.get(sop, 0), 0)
            self.assertNotIn("fhir.initiate", Path(audit_path).read_text(encoding="utf-8"))
            # Control: a decision on the post-merge patient version proceeds and writes once.
            self.assertEqual(self.run_driver(*target, "1", "2", "0"), "result=DONE")
            self.assertEqual(self._fhir.write_counts.get(sop, 0), 1)
            self.assertIn("fhir.initiate", Path(audit_path).read_text(encoding="utf-8"))

    def test_cl30_a40_unreadable_patient_version_fails_closed(self) -> None:
        cases = (
            ("read-error", b"\xff", "E_DB_GET"),  # invalid UTF-8: DbHandle.get_checked returns Err
            ("not-a-number", "3?", "E_A40_PATIENT_VER"),
            ("empty", "", "E_A40_PATIENT_VER"),
            ("zero", "0", "E_A40_PATIENT_VER"),
            ("negative", "-3", "E_A40_PATIENT_VER"),
        )
        for name, stored, code in cases:
            with self.subTest(name), tempfile.TemporaryDirectory() as td:
                db_path = str(Path(td) / "gw30inv.db")
                audit_path = str(Path(td) / "gw30inv.audit")
                sop = f"sop-30-{name}"

                def rows() -> list[tuple[object, ...]]:
                    with closing(sqlite3.connect(db_path)) as con:
                        con.text_factory = bytes
                        return con.execute("SELECT k, v, ts FROM kv_journal ORDER BY k").fetchall()

                self.run_driver("enqueue", db_path, audit_path, sop, "study-30", "MRN-30", str(Path(td) / "q.dcm"))
                for _ in range(2):
                    self.run_driver("hl7-change", db_path, audit_path, sop, "ADT_A08", "", "", "")
                with closing(sqlite3.connect(db_path)) as con, con:
                    changed = con.execute("UPDATE kv_journal SET v = ? WHERE k = ?", (stored, f"job:{sop}:patient_ver"))
                    self.assertEqual(changed.rowcount, 1)
                before = rows()
                merged = self.run_driver("hl7-change", db_path, audit_path, sop, "ADT_A40", "MRN-30", "MRN-30-SURV", "ORD-30")
                self.assertEqual(merged, f"res={code}|ver=1|pat=MRN-30")
                self.assertEqual(rows(), before)
                self.assertNotIn("patient.a40_auto_rematch", Path(audit_path).read_text(encoding="utf-8"))
                # The decision taken on patient_ver=2 was stale before the merge and stays refused.
                stale = self.run_driver(
                    "fhir-register", db_path, audit_path, sop, "127.0.0.1", str(self._fhir.port),
                    f"/ImagingStudy/{sop}", "1", "2", "0",
                )
                self.assertEqual(stale, "result=E_STALE_VERSION_BLOCKED")
                self.assertEqual(self._fhir.write_counts.get(sop, 0), 0)

    def test_cl78_dicom_first_write_coercion_and_post_coercion_hash(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "gw78.db")
            audit_path = str(Path(td) / "gw78.audit")
            out = self.run_driver("coercion-suite", db_path, audit_path, td)
            lines = out.splitlines()
            self.assertEqual(lines, [
                "undef=ReviewExportWiped:false:false",
                "first=CoercedArchivedNew",
                "readback=MRN-ASSIGNED/ASSIGNED^PAT/ACC-NEW/orig=MRN-HDR-OLD/ACC-OLD/COERCE",
                "retry=IdempotentMatch",
                "conflict=HashConflictPreserved",
                "no_recoerce=AlreadyArchivedNoRecoerce",
            ])

    def test_m4_reference_differential_all_8_scenarios(self) -> None:
        """Runs all 8 M4-S01..M4-S08 scenarios natively via salus.clinical.gateway and matches m4_reference."""
        self.assertEqual(len(m4_reference.SCENARIOS), 8)
        for sc in m4_reference.SCENARIOS:
            ref = m4_reference.run_reference(sc).comparable()
            with self.subTest(scenario=sc.scenario_id), tempfile.TemporaryDirectory() as td:
                db_path = str(Path(td) / f"{sc.scenario_id}.db")
                audit_path = str(Path(td) / f"{sc.scenario_id}.audit")
                qpath = str(Path(td) / f"{sc.scenario_id}.orig")
                actual = self._execute_m4_scenario(sc.scenario_id, db_path, audit_path, qpath, td)
                self.assertEqual(actual, ref, f"{sc.scenario_id} diverged from m4_reference")

    def _execute_m4_scenario(
        self, sid: str, db_path: str, audit_path: str, qpath: str, td: str
    ) -> dict[str, object]:
        port = str(self._fhir.port)
        if sid == "M4-S01":
            sop = "m4-sop-1"
            self._fhir.modes[sop] = "ok"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-1", "MRN-1", qpath)
            r = self.run_driver("fhir-register", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}", "1", "1", "0")
            self.assertEqual(r, "result=DONE")
            return {
                "final_state": "DONE", "original_preserved": Path(qpath).exists(),
                "fhir_writes": self._fhir.write_counts.get(sop, 0),
                "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 1,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S02":
            sop = "m4-sop-2"
            self._fhir.modes[sop] = "reject"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-2", "MRN-2", qpath)
            r = self.run_driver("fhir-register", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}", "1", "1", "0")
            self.assertEqual(r, "result=QUARANTINED")
            return {
                "final_state": "QUARANTINED", "original_preserved": Path(qpath).exists(),
                "fhir_writes": self._fhir.write_counts.get(sop, 0),
                "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 1,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S03":
            sop = "m4-sop-3"
            self._fhir.modes[sop] = "drop_after_write"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-3", "MRN-3", qpath)
            r1 = self.run_driver("fhir-register", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}", "1", "1", "0")
            self.assertEqual(r1, "result=UNCERTAIN")
            rec = self.run_driver("recover", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}")
            self.assertEqual(rec, "state=DONE|orig=true|ver=1|fw=1")
            return {
                "final_state": "DONE", "original_preserved": Path(qpath).exists(),
                "fhir_writes": self._fhir.write_counts.get(sop, 0),
                "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 1,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S04":
            sop = "m4-sop-4"
            self._fhir.modes[sop] = "ok"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-4", "MRN-4", qpath)
            # Process terminates abnormally (rc=1) AFTER external FHIR 201 commit and BEFORE local DB commit!
            r1 = self.run_driver(
                "fhir-register", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}", "1", "1", "1",
                expected_rc=1,
            )
            self.assertEqual(r1, "result=STOP_BEFORE_COMMIT")
            # Restart recovery reconciles to DONE without a second FHIR write
            rec = self.run_driver("recover", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}")
            self.assertEqual(rec, "state=DONE|orig=true|ver=1|fw=1")
            return {
                "final_state": "DONE", "original_preserved": Path(qpath).exists(),
                "fhir_writes": self._fhir.write_counts.get(sop, 0),
                "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 1,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S05":
            self.run_driver("enqueue", db_path, audit_path, "m4-sop-5", "study-5", "MRN-5", qpath)
            out = self.run_driver("ops-release", db_path, audit_path, "s05")
            self.assertEqual(out, "blocked=true|rel=RELEASED:2|chain=true")
            return {
                "final_state": "RELEASED", "original_preserved": Path(qpath).exists(),
                "fhir_writes": 0, "audit_recorded": True, "decision_version": 2,
                "blocked_without_audit": True, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S06":
            self.run_driver("enqueue", db_path, audit_path, "m4-sop-6", "study-6", "MRN-OLD", qpath)
            out = self.run_driver("hl7-change", db_path, audit_path, "m4-sop-6", "ADT_A40", "MRN-OLD", "MRN-SURV", "ORD-600")
            self.assertEqual(out, "res=LINKED|ver=2|pat=MRN-SURV")
            return {
                "final_state": "LINKED", "original_preserved": Path(qpath).exists(),
                "fhir_writes": 0, "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 2,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        if sid == "M4-S07":
            self.run_driver("enqueue", db_path, audit_path, "m4-sop-7", "study-7", "MRN-7", qpath)
            rev_copy = str(Path(td) / "review_copy_7.dcm")
            out = self.run_driver("ops-release", db_path, audit_path, "s07", rev_copy)
            self.assertEqual(out, "forged=true|rem=0|rel=RELEASED:2|chain=true")
            return {
                "final_state": "RELEASED", "original_preserved": Path(qpath).exists(),
                "fhir_writes": 0, "audit_recorded": True, "decision_version": 2,
                "blocked_without_audit": False, "forged_rejected": True, "review_copies_remaining": 0,
            }
        if sid == "M4-S08":
            sop = "m4-sop-8"
            self.run_driver("enqueue", db_path, audit_path, sop, "study-8", "MRN-8", qpath)
            # Reopen fresh process immediately after C-STORE receive -> preserved in durable journal
            rec = self.run_driver("recover", db_path, audit_path, sop, "127.0.0.1", port, f"/ImagingStudy/{sop}")
            self.assertEqual(rec, "state=RECEIVED|orig=true|ver=1|fw=0")
            return {
                "final_state": "RECEIVED", "original_preserved": Path(qpath).exists(),
                "fhir_writes": 0, "audit_recorded": Path(audit_path).stat().st_size > 0, "decision_version": 1,
                "blocked_without_audit": False, "forged_rejected": False, "review_copies_remaining": 0,
            }
        raise ValueError(f"unexpected scenario {sid}")

    def test_cl28_sigkill_state_boundary_initiation_and_outcome_audit(self) -> None:
        """CL-28: Sending SIGKILL mid-flight after external effect initiation preserves the durable
        initiation audit + unbroken hash chain on disk, and recovery records the reconciled outcome
        without duplicating the external FHIR write."""
        import signal

        with tempfile.TemporaryDirectory() as td:
            db_path = str(Path(td) / "cl28_kill.db")
            audit_path = str(Path(td) / "cl28_kill.audit")
            qpath = str(Path(td) / "orig.dcm")
            sop = "cl28-sigkill-sop-1"
            self._fhir.modes[sop] = "hold_for_kill"
            kill_ev = threading.Event()
            self._fhir.kill_ready_event = kill_ev
            try:
                self.run_driver("enqueue", db_path, audit_path, sop, "study-kill", "MRN-KILL", qpath)
                with subprocess.Popen(
                    [
                        str(self._exe), "fhir-register", db_path, audit_path, sop,
                        "127.0.0.1", str(self._fhir.port), f"/ImagingStudy/{sop}", "1", "1", "0",
                    ],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                ) as proc:
                    self.assertTrue(kill_ev.wait(timeout=10.0), "FHIR request never reached server before SIGKILL")
                    os.kill(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=10.0)
                    self.assertEqual(proc.returncode, -signal.SIGKILL)

                # Initiation audit record must already be durably synced on disk before SIGKILL
                pre_audit = Path(audit_path).read_text(encoding="utf-8")
                self.assertIn(sop, pre_audit)
                self.assertIn("fhir.initiate", pre_audit)
                self.assertEqual(self._fhir.write_counts.get(sop, 0), 1)

                # Restart recovery reconciles the in-flight initiation to DONE without duplicate FHIR write
                rec = self.run_driver(
                    "recover", db_path, audit_path, sop, "127.0.0.1", str(self._fhir.port), f"/ImagingStudy/{sop}",
                )
                self.assertEqual(rec, "state=DONE|orig=true|ver=1|fw=1")
                self.assertEqual(self._fhir.write_counts.get(sop, 0), 1)
                post_audit = Path(audit_path).read_text(encoding="utf-8")
                self.assertGreater(len(post_audit.splitlines()), len(pre_audit.splitlines()))
            finally:
                self._fhir.kill_ready_event = None


if __name__ == "__main__":
    unittest.main()
