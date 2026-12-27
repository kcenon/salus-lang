#!/usr/bin/env python3
"""Exercise a selected Salus toolchain on Class B fixtures with stdlib imports, UCUM units, Phi<T>, unsafe boundaries, and native runtime linkage (#71, #27, #485)."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))


def _build_traceability_from_matrix(
    matrix: dict,
    observed_sites_by_fn: dict[str, int],
    *,
    include_ids: set[str] | None = None,
) -> list[dict]:
    req_impls: dict[str, list[str]] = {}
    req_tests: dict[str, list[str]] = {}
    mir_total_by_fn: dict[str, int] = {}

    for fn in matrix["functions"]:
        fn_name = fn["name"]
        mir_total_by_fn[fn_name] = int(fn["mir_decision_points"])
        for row in (*fn["requirements"], *fn["risk_controls"]):
            rid = row["id"]
            if include_ids is not None and rid not in include_ids:
                continue
            req_impls.setdefault(rid, []).append(fn_name)
        for vid in fn["verifies"]:
            if include_ids is not None and vid not in include_ids:
                continue
            req_tests.setdefault(vid, []).append(fn_name)

    rows = []
    for rid in sorted(set(req_impls) | set(req_tests)):
        impls = req_impls.get(rid, [])
        tests = req_tests.get(rid, [])
        covered = sum(observed_sites_by_fn.get(fn, 0) for fn in impls)
        total = sum(mir_total_by_fn.get(fn, 0) for fn in impls)
        pct = round((covered / total) * 100.0, 1) if total > 0 else 0.0
        rows.append({
            "id": rid,
            "implementations": impls,
            "tests": tests,
            "mir_decision_covered": covered,
            "mir_decision_total": total,
            "mir_decision_pct": pct,
            "complete": bool(impls and tests and total > 0 and covered == total),
        })
    return rows


def _collect_entry_branch_outcomes(trace_stderr: str, source_name: str) -> dict[int, set[str]]:
    """Parse MIR branch trace events for the entry source file, supporting both JSON and legacy lines."""
    outcomes_by_line: dict[int, set[str]] = {}
    for line in trace_stderr.splitlines():
        if not line.startswith("hit "):
            continue
        payload = line[4:].strip()
        if payload.startswith("{"):
            try:
                evt = json.loads(payload)
            except json.JSONDecodeError:
                continue
            point = str(evt.get("point", ""))
            if point not in ("mir.branch.true", "mir.branch.false"):
                continue
            evt_file = evt.get("file")
            evt_path = str(evt.get("path", ""))
            if evt_file == 0 or Path(evt_path).name == source_name:
                line_no = int(evt["line"])
                outcomes_by_line.setdefault(line_no, set()).add(point.rsplit(".", 1)[1])
            continue
        match = re.match(r"^mir\.branch\.(true|false) (\d+):\d+$", payload)
        if match:
            edge, line_str = match.groups()
            outcomes_by_line.setdefault(int(line_str), set()).add(edge)
    return outcomes_by_line


DEFAULT_COMPILER = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus"))
TOOL_VERSION = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
SAMPLE_CLASS_B_SOURCE = r"""#![safety_class(B)]
module sample_infusion_guard;

import salus.math;
import salus.hl7;

#[req("REQ-INF-01")]
#[risk_control("RC-DOSE-LIMIT", hazard = "H-SAMPLE-01")]
fn check_rate(volume: f64[mL], duration: f64[h]) -> bool {
    if duration <= 0.0[h] {
        return false;
    }
    if volume <= 0.0[mL] {
        return false;
    }
    let raw_rate: f64[mL/h] = volume / duration;
    let ratio: f64 = math::clamp_f64(raw_rate / 1.0[mL/h], 0.0, 1000.0);
    let bounded: f64[mL/h] = ratio * 1.0[mL/h];
    if bounded <= 500.0[mL/h] { true } else { false }
}

#[req("REQ-INF-02")]
#[risk_control("RC-PHI-ISOLATION", hazard = "H-SAMPLE-02")]
fn extract_order_control_id(raw_hl7: str) -> str {
    match hl7::parse(raw_hl7) {
        Err(_) => "INVALID_HL7",
        Ok(msg) => {
            match msg.patient_id_phi() {
                None => return "MISSING_MRN",
                Some(mrn) => {
                    let mrn_raw: str = mrn.reveal("qual-kit-mrn-check");
                    if text::byte_len(mrn_raw) == 0 {
                        return "MISSING_MRN";
                    }
                    msg.control_id()
                },
            }
        },
    }
}

#[test]
#[verifies("REQ-INF-01", "RC-DOSE-LIMIT")]
fn test_check_rate() {
    assert(!check_rate(100.0[mL], 0.0[h]));
    assert(!check_rate(0.0[mL], 1.0[h]));
    assert(check_rate(500.0[mL], 1.0[h]));
    assert(!check_rate(501.0[mL], 1.0[h]));
}

#[test]
#[verifies("REQ-INF-02", "RC-PHI-ISOLATION")]
fn test_extract_order_control_id() {
    let bad = extract_order_control_id("BAD");
    assert(bad == "INVALID_HL7");
    let no_pid = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261218090000||ORM^O01|ORD-0|P|2.5.1";
    let missing_pid = extract_order_control_id(no_pid);
    assert(missing_pid == "MISSING_MRN");
    let valid = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261218090000||ORM^O01|ORD-42|P|2.5.1\rPID|1||SYN-MRN-9001";
    let ok = extract_order_control_id(valid);
    assert(ok == "ORD-42");
}

fn main() {
    assert(!check_rate(100.0[mL], 0.0[h]));
    assert(!check_rate(0.0[mL], 1.0[h]));
    assert(check_rate(250.0[mL], 1.0[h]));
    assert(!check_rate(600.0[mL], 1.0[h]));
    let bad = extract_order_control_id("BAD");
    assert(bad == "INVALID_HL7");
    let no_pid = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261218090000||ORM^O01|ORD-0|P|2.5.1";
    let missing_pid = extract_order_control_id(no_pid);
    assert(missing_pid == "MISSING_MRN");
    let valid = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261218090000||ORM^O01|ORD-42|P|2.5.1\rPID|1||SYN-MRN-9001";
    let ok = extract_order_control_id(valid);
    assert(ok == "ORD-42");
    io::println("sample passed");
}
"""
SAMPLE_NATIVE_BOUNDARY_SOURCE = r"""#![safety_class(B)]
module sample_native_runtime_boundary;

import salus.audit;
import salus.crypto;
import salus.env;

#[req("REQ-INF-03")]
#[risk_control("RC-AUDIT-BOUNDARY", hazard = "H-SAMPLE-03")]
export fn audited_checksum_tag(label: str) -> str {
    let raw_sum: i32 = #[safety("qualification kit audited unsafe scalar calibration offset")] unsafe { 7 + 35 };
    let digest = crypto::sha256_hex(f"{label}:{raw_sum}");
    digest
}

fn main() {
    let argc = env::arg_count();
    assert(argc >= 1);
    let audit_path = env::arg(0);
    let ap_len = text::byte_len(audit_path);
    assert(ap_len > 0);
    let phi_mrn: Phi<str> = Phi::new("SYN-MRN-9002");
    let _ = phi_mrn.reveal("qual-kit-boundary-check");
    let digest = audited_checksum_tag("qual-kit-payload");
    match audit::open_raii(audit_path) {
        Err(_) => assert(false),
        Ok(h) => {
            var ah = h;
            match ah.append("qual-kit", "QUAL_CHECK", digest, 1700000000000) {
                Err(_) => assert(false),
                Ok(_) => {},
            }
        },
    }
    let vrc = audit::verify_chain(audit_path);
    assert(vrc == 0);
    io::println(f"boundary passed sha256={digest}");
}
"""
EXPECTED_IDS = {"REQ-INF-01", "RC-DOSE-LIMIT", "REQ-INF-02", "RC-PHI-ISOLATION"}


def _git_head() -> str:
    try:
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True,
                                       stderr=subprocess.DEVNULL, timeout=10).strip()
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _require(ok: bool, reason: str) -> None:
    if not ok:
        raise ValueError(reason)


def _exercise(compiler: Path, work: Path) -> dict:
    def run(*args: str, expected: int = 0, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        result = subprocess.run(args, cwd=work, env=env, capture_output=True, text=True, timeout=90)
        detail = result.stderr or result.stdout
        _require(result.returncode == expected,
                 f"{Path(args[0]).name} {' '.join(args[1:])} exited {result.returncode}: {detail[:1000]}")
        return result

    def salus(*args: str, expected: int = 0) -> subprocess.CompletedProcess[str]:
        return run(str(compiler), *args, expected=expected)

    runtime = compiler.parent / "libsalus_rt.a"
    compiler_hash, runtime_hash = _sha256(compiler), _sha256(runtime)
    version_out = salus("--version").stdout.strip()
    _require(version_out == f"salus {TOOL_VERSION}", f"unexpected salus version: {version_out!r}")
    host_platform = f"{platform.system()}-{platform.machine()}"
    safety_manual_hash = _sha256(ROOT / "docs/safety-manual.md")
    soup_inventory_hash = _sha256(ROOT / "spec/soup-inventory.md")
    kcenon_lock_hash = _sha256(ROOT / "runtime/adapters/kcenon.lock.json")
    kit_sha256 = _sha256(Path(__file__).resolve())
    usability_handoff_path = ROOT / "usability/reconciliation-cli-handoff.json"
    usability_handoff_sha256 = _sha256(usability_handoff_path)
    usability_handoff = json.loads(usability_handoff_path.read_text(encoding="utf-8"))
    source = work / "sample_infusion_guard.sal"
    source.write_text(SAMPLE_CLASS_B_SOURCE, encoding="utf-8")
    source_hash = _sha256(source)
    salus("check", source.name)

    # Class B negative controls: missing #[req], Class A import, missing allow(plaintext) reason,
    # unmarked unsafe, UCUM unit mismatch, raw Phi<T> channel output.
    invalid = work / "missing_req.sal"
    invalid.write_text("#![safety_class(B)]\nmodule negative;\nexport fn api() {}\nfn main() {}\n", encoding="utf-8")
    diagnostic = salus("check", invalid.name, expected=1).stderr
    _require("[E_PROFILE]" in diagnostic and "#[req(" in diagnostic, "Class B negative control failed")

    (work / "mod_a.sal").write_text(
        "#![safety_class(A)]\nmodule mod_a;\nexport fn helper() -> i32 { 1 }\n", encoding="utf-8"
    )
    import_a = work / "class_b_import_a.sal"
    import_a.write_text(
        '#![safety_class(B)]\nmodule class_b_import_a;\nimport mod_a;\n'
        '#[req("R1")]\nexport fn api() -> i32 { mod_a::helper() }\nfn main() {}\n',
        encoding="utf-8",
    )
    diag_import_a = salus("check", import_a.name, expected=1).stderr
    _require("[E_PROFILE]" in diag_import_a and "[CL-13]" in diag_import_a, "Class B importing Class A not rejected")

    pt_no_reason = work / "plaintext_no_reason.sal"
    pt_no_reason.write_text(
        '#![safety_class(B)]\nmodule pt_no_reason;\n'
        'fn main() {\n#[allow(plaintext, risk = "RC-1", phi = "no-phi")]\nlet x: i32 = 1;\nio::println(f"{x}");\n}\n',
        encoding="utf-8",
    )
    diag_pt = salus("check", pt_no_reason.name, expected=1).stderr
    _require("[E_TYPE]" in diag_pt and "Class B" in diag_pt, "Class B allow(plaintext) without reason not rejected")

    unmarked_unsafe = work / "unmarked_unsafe.sal"
    unmarked_unsafe.write_text(
        "#![safety_class(B)]\nmodule unmarked_unsafe;\nfn main() { let x: i32 = unsafe { 1 }; io::println(f\"{x}\"); }\n",
        encoding="utf-8",
    )
    diag_unsafe = salus("check", unmarked_unsafe.name, expected=1).stderr
    _require("[E_TYPE]" in diag_unsafe and '#[safety("' in diag_unsafe, "Unmarked unsafe block not rejected")

    unit_mismatch = work / "ucum_unit_mismatch.sal"
    unit_mismatch.write_text(
        "#![safety_class(B)]\nmodule bad_unit;\nfn main() { let x = 10.0[mg] + 5.0[mL]; io::println(x); }\n",
        encoding="utf-8",
    )
    diag_unit = salus("check", unit_mismatch.name, expected=1).stderr
    _require("[E_UNIT]" in diag_unit, "UCUM unit mismatch negative control not rejected")

    phi_leak = work / "phi_raw_channel.sal"
    phi_leak.write_text(
        '#![safety_class(B)]\nmodule bad_phi;\nfn main() { let p: Phi<str> = Phi::new("SYN-MRN-9001"); io::println(f"{p}"); }\n',
        encoding="utf-8",
    )
    diag_phi = salus("check", phi_leak.name, expected=1).stderr
    _require("[E_PHI]" in diag_phi, "Raw Phi<T> channel negative control not rejected")

    audit = json.loads(salus("audit", "--safety-class", "B", "--json", source.name).stdout)
    unsafe_inv = audit.get("unsafe_blocks")
    plaintext_allows = audit.get("plaintext_allows")
    extern_functions = audit.get("extern_functions")
    _require(
        isinstance(unsafe_inv, list)
        and isinstance(plaintext_allows, list)
        and isinstance(extern_functions, list),
        "unexpected salus audit output",
    )
    unsafe_violations = [f"{b.get('function', '?')}:{b.get('line', '?')}" for b in unsafe_inv]
    profile_errors: list[str] = []
    _require(
        not unsafe_violations and not plaintext_allows and not extern_functions,
        "unexpected unsafe, plaintext, or extern usage in pure Class B infusion sample",
    )

    tests = json.loads(salus("test", "--engines=both", "--json", source.name).stdout)
    _require(tests["engines"] == "both" and not tests["errors"] and len(tests["cases"]) == 2,
             "expected two three-engine verification tests")
    by_test = {c["name"]: c for c in tests["cases"]}
    _require(
        by_test.get("test_check_rate", {}).get("status") == "passed"
        and set(by_test["test_check_rate"]["verifies"]) == {"REQ-INF-01", "RC-DOSE-LIMIT"}
        and by_test.get("test_extract_order_control_id", {}).get("status") == "passed"
        and set(by_test["test_extract_order_control_id"]["verifies"]) == {"REQ-INF-02", "RC-PHI-ISOLATION"},
        "expected Class B unit + PHI tests to pass",
    )

    matrix = json.loads(salus("coverage-matrix", "--json", source.name).stdout)
    by_fn = {fn["name"]: fn for fn in matrix["functions"]}
    guard = by_fn.get("check_rate")
    extractor = by_fn.get("extract_order_control_id")
    _require(guard is not None and extractor is not None, "missing sample Class B functions in coverage-matrix")
    links = guard["requirements"] + guard["risk_controls"] + extractor["requirements"] + extractor["risk_controls"]
    _require(
        guard["mir_decision_points"] == 3
        and extractor["mir_decision_points"] == 3
        and {row["id"] for row in links if row["verified"] is True} == EXPECTED_IDS,
        "unexpected MIR decisions or requirement links",
    )

    traced = salus("run", "--engine", "mir", "--trace-mir", source.name)
    outcomes_by_line = _collect_entry_branch_outcomes(traced.stderr, source.name)
    src_lines = SAMPLE_CLASS_B_SOURCE.splitlines()
    check_rate_lines = [
        i for i, text in enumerate(src_lines, 1)
        if 9 <= i <= 20 and text.lstrip().startswith("if ")
    ]
    extract_lines = [
        i for i, text in enumerate(src_lines, 1)
        if 24 <= i <= 36 and (
            text.lstrip().startswith(("Err(", "if ")) or ".unwrap_or(" in text
        )
    ]
    _require(len(check_rate_lines) == 3 and len(extract_lines) == 3, "unexpected Class B sample structure")
    for line_no in check_rate_lines + extract_lines:
        _require(
            outcomes_by_line.get(line_no) == {"true", "false"},
            f"missing MIR branch outcome at line {line_no}",
        )

    trace = _build_traceability_from_matrix(
        matrix,
        {
            "check_rate": len(check_rate_lines),
            "extract_order_control_id": len(extract_lines),
        },
        include_ids=EXPECTED_IDS,
    )
    _require(len(trace) == 4 and {row["id"] for row in trace if row["complete"]} == EXPECTED_IDS,
             "incomplete requirement traceability")

    artifact = work / "sample_infusion_guard.bin"
    salus("build", "--release", "-o", artifact.name, source.name)
    artifact_hash = _sha256(artifact)
    artifact_phi_audit = work / "sample_phi_audit.jsonl"
    artifact_env = dict(os.environ, SALUS_AUDIT_LOG=str(artifact_phi_audit))
    artifact_run = run(str(artifact), env=artifact_env)
    _require(artifact_run.stdout == traced.stdout == "sample passed\n", "unexpected sample output")
    _require("audit:qual-kit-mrn-check" in artifact_run.stderr, "missing Phi.reveal audit event in native run")
    _require(
        "SYN-MRN-9001" not in artifact_run.stdout and "SYN-MRN-9001" not in artifact_run.stderr,
        "synthetic PHI leaked in infusion guard output",
    )
    _require(artifact_phi_audit.is_file(), "missing structured Phi.reveal audit log for release sample")
    artifact_phi_audit_text = artifact_phi_audit.read_text(encoding="utf-8")
    _require(
        '"event":"phi_reveal"' in artifact_phi_audit_text
        and '"detail":"qual-kit-mrn-check"' in artifact_phi_audit_text
        and "SYN-MRN-9001" not in artifact_phi_audit_text,
        "sample release Phi.reveal structured audit log check failed",
    )

    prov = json.loads(salus("provenance", "-b", artifact.name, "--json", source.name).stdout)
    linked_source_digest = str(prov.get("source_digest", ""))
    _require(
        prov["profile"] == "release"
        and prov["reproducible"] is True
        and prov["host_release_comparison"] == "match"
        and len(linked_source_digest) == 64
        and linked_source_digest != source_hash
        and prov["binary_digest"] == artifact_hash,
        "release rebuild or digest mismatch",
    )
    commit = _git_head()
    git_dirty = bool(
        subprocess.run(
            ["git", "-C", str(ROOT), "status", "--porcelain"],
            check=True,
            text=True,
            capture_output=True,
        ).stdout.strip()
    )
    mir_digest = str(prov.get("mir_digest", ""))
    _require(
        len(mir_digest) == 64 and mir_digest == matrix.get("mir_digest"),
        "mir_digest mismatch between provenance and coverage-matrix",
    )
    prov.update(
        artifact=artifact.name,
        kit_repository_head=commit,
        kit_repository_dirty=git_dirty,
        compiler_sha256=compiler_hash,
        runtime_sha256=runtime_hash,
        tool_version=TOOL_VERSION,
        host_platform=host_platform,
        kit_sha256=kit_sha256,
        usability_handoff="usability/reconciliation-cli-handoff.json",
        usability_handoff_sha256=usability_handoff_sha256,
        safety_manual="docs/safety-manual.md",
        safety_manual_sha256=safety_manual_hash,
        soup_inventory="spec/soup-inventory.md",
        soup_inventory_sha256=soup_inventory_hash,
        kcenon_lock="runtime/adapters/kcenon.lock.json",
        kcenon_lock_sha256=kcenon_lock_hash,
        linked_issues=["#27", "#71"],
    )
    sbom = json.loads(salus("sbom", "--json", source.name).stdout)
    by_name = {c["name"]: c for c in sbom["components"]}
    component = by_name[source.name]
    linked_sal_components = [c for c in sbom["components"] if c["name"].endswith(".sal")]
    framed_sources = bytearray(b"salus-linked-sources-v1\n")
    for sal_comp in linked_sal_components:
        comp_path = work / sal_comp["name"] if sal_comp["name"] == source.name else ROOT / sal_comp["name"]
        comp_bytes = comp_path.read_bytes()
        _require(
            sal_comp["hashes"] == [{"alg": "SHA-256", "content": hashlib.sha256(comp_bytes).hexdigest()}],
            f"SBOM file hash mismatch for {sal_comp['name']}",
        )
        framed_sources.extend(f"{len(comp_bytes)}:".encode("ascii"))
        framed_sources.extend(comp_bytes)
    _require(
        hashlib.sha256(bytes(framed_sources)).hexdigest() == linked_source_digest,
        "linked source digest mismatch between SBOM files and provenance",
    )
    _require(
        sbom["bomFormat"] == "CycloneDX"
        and sbom.get("specVersion") == "1.5"
        and component["hashes"] == [{"alg": "SHA-256", "content": source_hash}]
        and "stdlib/salus/math.sal" in by_name
        and "stdlib/salus/hl7.sal" in by_name
        and "libsalus_rt" in by_name
        and "monocypher" in by_name
        and "picosha2" in by_name
        and all(c.get("scope") in ("required", "optional", "excluded") for c in sbom["components"]),
        "sample SBOM mismatch",
    )

    # Secondary fixture: verify audited #[safety("...")] unsafe block + native libsalus_rt.a linkage.
    boundary_src = work / "sample_native_runtime_boundary.sal"
    boundary_src.write_text(SAMPLE_NATIVE_BOUNDARY_SOURCE, encoding="utf-8")
    salus("check", boundary_src.name)
    boundary_audit = json.loads(salus("audit", "--safety-class", "B", "--json", boundary_src.name).stdout)
    boundary_unsafes = boundary_audit.get("unsafe_blocks", [])
    boundary_externs = boundary_audit.get("extern_functions", [])
    _require(
        len(boundary_unsafes) >= 1
        and any(u.get("function") == "audited_checksum_tag" for u in boundary_unsafes)
        and all(bool(str(u.get("rationale", "")).strip()) for u in boundary_unsafes)
        and len(boundary_externs) >= 2,
        "native boundary audit failed to record audited unsafe block and extern FFI boundary",
    )
    boundary_bin = work / "sample_native_runtime_boundary.bin"
    salus("build", "--release", "-o", boundary_bin.name, boundary_src.name)
    boundary_audit_log = work / "qual_audit.log"
    boundary_phi_audit = work / "boundary_phi_audit.jsonl"
    boundary_env = dict(os.environ, SALUS_AUDIT_LOG=str(boundary_phi_audit))
    boundary_run = run(str(boundary_bin), str(boundary_audit_log), env=boundary_env)
    _require(
        "boundary passed sha256=" in boundary_run.stdout
        and "audit:qual-kit-boundary-check" in boundary_run.stderr
        and "SYN-MRN-9002" not in boundary_run.stdout
        and "SYN-MRN-9002" not in boundary_run.stderr
        and boundary_audit_log.is_file()
        and boundary_phi_audit.is_file(),
        "native boundary executable failed runtime verification",
    )
    boundary_phi_audit_text = boundary_phi_audit.read_text(encoding="utf-8")
    _require(
        '"event":"phi_reveal"' in boundary_phi_audit_text
        and '"detail":"qual-kit-boundary-check"' in boundary_phi_audit_text
        and "SYN-MRN-9002" not in boundary_phi_audit_text,
        "native boundary Phi.reveal structured audit log check failed",
    )
    audit_log_text = boundary_audit_log.read_text(encoding="utf-8")
    _require(
        "QUAL_CHECK" in audit_log_text and "SYN-MRN-9002" not in audit_log_text,
        "native boundary audit log check failed",
    )
    boundary_prov = json.loads(salus("provenance", "-b", boundary_bin.name, "--json", boundary_src.name).stdout)
    _require(
        boundary_prov.get("reproducible") is True and boundary_prov.get("host_release_comparison") == "match",
        "native boundary provenance mismatch",
    )
    boundary_sbom = json.loads(salus("sbom", "--json", boundary_src.name).stdout)
    boundary_comps = {c["name"]: c for c in boundary_sbom.get("components", [])}
    for req_comp in ("stdlib/salus/audit.sal", "stdlib/salus/crypto.sal", "libsalus_rt", "monocypher", "picosha2"):
        _require(req_comp in boundary_comps, f"native boundary SBOM missing {req_comp}")

    def evidence(binary: str, output: str, handoff: Path, expected: int):
        return salus(
            "evidence",
            "--binary",
            binary,
            "--safety-class",
            "B",
            "--usability-handoff",
            str(handoff),
            "-o",
            output,
            source.name,
            expected=expected,
        )

    salus("build", "-o", "debug.bin", source.name)
    refused = evidence("debug.bin", "rejected", usability_handoff_path, 2)
    _require("does not match" in refused.stderr and not (work / "rejected").exists(),
             "non-release binary was not rejected")

    bad_handoff = work / "bad_handoff.json"
    bad_handoff.write_text(json.dumps({**usability_handoff, "formative_usability": ""}), encoding="utf-8")
    refused_u = evidence(artifact.name, "rejected-usability", bad_handoff, 2)
    _require("E_EVIDENCE_USABILITY" in refused_u.stderr and not (work / "rejected-usability").exists(),
             "invalid usability handoff was not rejected")

    evidence(artifact.name, "evidence", usability_handoff_path, 0)
    package = work / "evidence"
    manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
    _require(manifest["release_only"] is True and manifest["safety_class"] == "B"
             and manifest["source_digest"] == linked_source_digest and manifest["binary_digest"] == artifact_hash
             and manifest["mir_decision_points"] == matrix["total_decision_points"]
             and manifest.get("mir_digest") == mir_digest
             and manifest.get("usability_handoff") == "usability/handoff.json"
             and manifest.get("usability_handoff_sha256") == usability_handoff_sha256,
             "CLI evidence mismatch")
    _require(json.loads((package / "usability/handoff.json").read_text(encoding="utf-8")) == usability_handoff,
             "packaged usability handoff mismatch")
    _require((_sha256(compiler), _sha256(runtime), _sha256(source), _sha256(artifact)) ==
             (compiler_hash, runtime_hash, source_hash, artifact_hash), "toolchain or sample changed during execution")

    for rel, payload in (
        ("provenance.json", prov),
        ("sbom.cdx.json", sbom),
        ("traceability.json", trace),
        ("unsafe-audit.json", unsafe_inv),
    ):
        (package / rel).write_text(json.dumps(payload, indent=2, sort_keys=True), encoding="utf-8")
    evidence_manifest_sha256 = _sha256(package / "manifest.json")
    evidence_files = [
        "manifest.json",
        "provenance.json",
        "sbom.cdx.json",
        "traceability.json",
        "unsafe-audit.json",
        "usability/handoff.json",
    ]
    _require(all((package / path).is_file() for path in evidence_files), "incomplete sample package")
    integrity = json.loads(salus("verify-binary", "--provenance", "evidence/provenance.json", artifact.name).stdout)
    _require(integrity["status"] == "verified" and integrity["binary_digest"] == artifact_hash,
             "packaged provenance does not verify the sample")
    tampered_artifact = work / f"{artifact.name}.tampered"
    bin_bytes = artifact.read_bytes()
    _require(len(bin_bytes) > 0, "empty compiled artifact")
    tampered_artifact.write_bytes(bin_bytes[:-1] + bytes([bin_bytes[-1] ^ 0xFF]))
    salus("verify-binary", "--provenance", "evidence/provenance.json", tampered_artifact.name, expected=1)
    for name, data in (("tests.json", tests), ("coverage-matrix.json", matrix)):
        (work / name).write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8")
    (work / "mir-trace.log").write_text(traced.stderr, encoding="utf-8")
    for tmp_path in (
        work / "debug.bin",
        bad_handoff,
        work / "mod_a.sal",
        import_a,
        pt_no_reason,
        unmarked_unsafe,
        unit_mismatch,
        phi_leak,
        tampered_artifact,
        artifact_phi_audit,
        boundary_src,
        boundary_bin,
        boundary_audit_log,
        boundary_phi_audit,
    ):
        tmp_path.unlink()
    return {
        "status": "pass",
        "scope": "synthetic sample",
        "tool_version": TOOL_VERSION,
        "host_platform": host_platform,
        "kit_repository_head": commit,
        "kit_repository_dirty": git_dirty,
        "compiler_sha256": compiler_hash,
        "runtime_sha256": runtime_hash,
        "binary_sha256": artifact_hash,
        "mir_digest": mir_digest,
        "kit_sha256": kit_sha256,
        "evidence_manifest_sha256": evidence_manifest_sha256,
        "usability_handoff": "usability/reconciliation-cli-handoff.json",
        "usability_handoff_sha256": usability_handoff_sha256,
        "safety_manual": "docs/safety-manual.md",
        "safety_manual_sha256": safety_manual_hash,
        "soup_inventory": "spec/soup-inventory.md",
        "soup_inventory_sha256": soup_inventory_hash,
        "kcenon_lock": "runtime/adapters/kcenon.lock.json",
        "kcenon_lock_sha256": kcenon_lock_hash,
        "linked_issues": ["#27", "#71"],
        "external_ra_review": {
            "issue": "#71",
            "linked_evidence_issue": "#27",
            "status": "pending",
            "external_reviewers": 0,
            "blocking_findings": [],
        },
        "profile_errors": profile_errors,
        "unsafe_violations": unsafe_violations,
        "stdlib_imports_verified": [
            "stdlib/salus/math.sal",
            "stdlib/salus/hl7.sal",
            "stdlib/salus/audit.sal",
            "stdlib/salus/crypto.sal",
            "stdlib/salus/env.sal",
        ],
        "features_verified": [
            "class_b_stdlib_imports",
            "ucum_physical_units",
            "phi_generic_reveal",
            "audited_unsafe_boundary",
            "native_runtime_linkage",
            "reproducible_release_provenance",
        ],
        "native_boundary_check": {
            "audited_unsafe_blocks": len(boundary_unsafes),
            "extern_functions": len(boundary_externs),
            "binary_sha256": boundary_prov["binary_digest"],
        },
        "negative_controls_verified": [
            "missing_req",
            "class_b_import_a",
            "plaintext_no_reason",
            "unmarked_unsafe",
            "ucum_unit_mismatch",
            "phi_raw_channel",
            "native_evidence_debug_profile",
            "native_evidence_invalid_usability",
            "verify_binary_tampered",
        ],
        "traceability_rows": len(trace),
        "non_release_refused": True,
        "evidence_files": evidence_files,
    }


def run_qualification_kit(compiler: Path = DEFAULT_COMPILER, output_dir: Path | None = None) -> dict:
    try:
        if output_dir is not None and (output_dir.exists() or output_dir.is_symlink()):
            raise ValueError(f"choose a new output directory: {output_dir}")
        with tempfile.TemporaryDirectory(prefix="salus-qual-kit-") as tmp:
            work = Path(tmp)
            report = _exercise(compiler.resolve(), work)
            if output_dir is not None:
                shutil.copytree(work, output_dir)
                (output_dir / "report.json").write_text(json.dumps(report, indent=2, sort_keys=True), encoding="utf-8")
            return report
    except (OSError, subprocess.SubprocessError, KeyError, TypeError, ValueError) as exc:
        return {"status": "fail", "scope": "synthetic sample", "error": str(exc)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=DEFAULT_COMPILER)
    parser.add_argument("--output", type=Path, help="keep sample, binary, traces and report in a new directory")
    args = parser.parse_args()
    report = run_qualification_kit(args.compiler, args.output)
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
