#!/usr/bin/env python3
"""Capture sanitized W13 (V41-V46) evidence artifacts under review/phi-w13/."""

from __future__ import annotations

import hashlib
import json
import platform
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = Path(__file__).resolve().parent
SALUS = ROOT / "compiler/prototype/build/salus"
LOCK_PATH = ROOT / "runtime/adapters/kcenon.lock.json"
PACS_W03_REV = "28e16bcdd8b7d4c434f447d33536845165563222"

FORBIDDEN_MARKERS = (
    "SAMPLE^A",
    "SAMPLE^B",
    "합성^시험",
    "SYNTHETIC-SECRET-TOKEN",
    "Bearer ",
    "tok-canary-w03-bearer-991",
    "TEST-001",
    "TEST-002",
    "TEST-003",
    "pref_syn_",
    "evil.invalid",
)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git_rev(ref: str) -> str:
    return subprocess.check_output(
        ["git", "-C", str(ROOT), "rev-parse", ref],
        text=True,
        stderr=subprocess.DEVNULL,
    ).strip()


def run_unittest(script_rel: str) -> dict[str, Any]:
    proc = subprocess.run(
        [sys.executable, "-IB", str(ROOT / script_rel), "-v"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        timeout=300,
    )
    combined = proc.stdout + "\n" + proc.stderr
    if proc.returncode != 0:
        raise RuntimeError(f"{script_rel} failed (rc={proc.returncode}):\n{combined[-2000:]}")
    if "SKIP" in combined or "skipped=" in combined:
        raise RuntimeError(f"{script_rel} reported skipped tests:\n{combined[-1000:]}")
    ran_m = re.search(r"Ran (\d+) tests? in ([0-9.]+)s", combined)
    if not ran_m:
        raise RuntimeError(f"Could not parse test count from {script_rel}:\n{combined[-1000:]}")
    cases = re.findall(r"^(test_[a-zA-Z0-9_]+)\s+\([^)]+\)\s+\.\.\.\s+ok$", combined, re.MULTILINE)
    if len(cases) != int(ran_m.group(1)):
        raise RuntimeError(
            f"Expected {ran_m.group(1)} passing case names in {script_rel}, saw {len(cases)}"
        )
    return {
        "script": script_rel,
        "count": int(ran_m.group(1)),
        "duration_s": float(ran_m.group(2)),
        "cases": cases,
    }


def run_salus_declarative(rel_path: str) -> dict[str, Any]:
    proc = subprocess.run(
        [str(SALUS), "test", "--engines=both", "--json", rel_path],
        cwd=ROOT,
        capture_output=True,
        text=True,
        timeout=120,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"salus test failed for {rel_path}:\n{proc.stdout}\n{proc.stderr}")
    report = json.loads(proc.stdout)
    cases = report.get("cases", [])
    if report.get("errors") != [] or len(cases) < 1 or not all(c.get("status") == "passed" for c in cases):
        raise RuntimeError(f"Non-zero failures in {rel_path}: {report}")
    return {
        "fixture": rel_path,
        "passed": len(cases),
        "failed": 0,
        "errors": 0,
        "engines": report.get("engines", ""),
    }


def assert_sanitized(label: str, text: str) -> None:
    for marker in FORBIDDEN_MARKERS:
        if marker in text:
            raise RuntimeError(f"Forbidden marker {marker!r} found in {label}")
    for host_prefix in ("/Users/", "/home/"):
        if host_prefix in text:
            raise RuntimeError(f"Workstation path prefix {host_prefix!r} found in {label}")


def write_artifact(filename: str, payload: dict[str, Any]) -> None:
    out_path = OUT_DIR / filename
    text = json.dumps(payload, indent=2) + "\n"
    assert_sanitized(filename, text)
    out_path.write_text(text, encoding="utf-8")


def main() -> int:
    decoder_res = run_unittest("tests/prototype/test_pacs_v2_decoder.py")
    client_res = run_unittest("tests/prototype/test_pacs_v2_client.py")

    decl_fixtures = [
        run_salus_declarative("tests/run/declarative/pacs_v2_list_decoder.sal"),
        run_salus_declarative("tests/run/declarative/pacs_v2_contracts.sal"),
        run_salus_declarative("tests/ui/declarative/pacs_v2_phi_map_cell_reject.sal"),
        run_salus_declarative("tests/ui/declarative/pacs_v2_phi_map_impure_reject.sal"),
        run_salus_declarative("tests/ui/declarative/pacs_v2_phi_output_reject.sal"),
        run_salus_declarative("tests/ui/declarative/pacs_v2_v45_counts_impure_reject.sal"),
        run_salus_declarative("tests/ui/declarative/pacs_v2_v45_extended_reject.sal"),
    ]

    base_rev = git_rev("origin/develop")
    lock_sha256 = sha256_file(LOCK_PATH)
    captured_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    host_target = f"{platform.system()}-{platform.machine()}"

    common = {
        "schema_version": 1,
        "work_item": "W13",
        "issue_ref": "kcenon/salus-lang#580",
        "salus_base_revision": base_rev,
        "pacs_w03_spec_revision": PACS_W03_REV,
        "kcenon_lock_sha256": lock_sha256,
        "captured_at_utc": captured_at,
        "host_target": host_target,
        "configuration": {
            "backend": "standalone-tls-http",
            "engines": ["mir", "native"],
            "sanitizers": ["asan", "ubsan"],
            "release_mode_tested": True,
        },
        "status": "passed",
        "synthetic_only": True,
        "sensitive_marker_leaks": 0,
        "reviewer": "pending_independent_review",
    }

    artifacts = [
        (
            "destination.json",
            {
                **common,
                "verification_id": "V41",
                "expected_cases": [
                    "T064-capabilities-gate",
                    "V41-destination-allowlist",
                    "V41-tls-verify-and-mtls",
                    "V41-tls-profile-downgrade-reject",
                    "V41-redirect-reject",
                    "V41-cancel-and-timeout",
                    "V41-secret-bearer-wipe",
                ],
                "executed_cases": [
                    "test_pacs_v2_client::test_v41_destination_capabilities_tls_redirects_cancel_timeout_and_secret_wipe",
                    "pacs_v2_contracts.sal",
                ],
                "evidence_summary": {
                    "capabilities_probe_stops_patient_requests_on_v1_and_404": True,
                    "secret_bearer_token_zeroized_after_ffi_and_wire_send": True,
                    "raw_urls_and_tokens_absent_from_logs": True,
                    "client_suite": client_res,
                },
            },
        ),
        (
            "decoder.json",
            {
                **common,
                "verification_id": "V42",
                "expected_cases": [
                    "V42-media-type-and-utf8",
                    "V42-json-dom-schema-and-duplicate-keys",
                    "V42-missing-empty-malformed-distinction",
                    "V42-v2-headers-and-release-ref-single-occurrence",
                    "V42-w03-list-counts-detail-contracts",
                ],
                "executed_cases": [
                    *decoder_res["cases"],
                    "test_pacs_v2_client::test_v42_wire_endpoints_and_header_enforcement",
                    "pacs_v2_list_decoder.sal",
                    "pacs_v2_contracts.sal",
                ],
                "evidence_summary": {
                    "decoder_suite": decoder_res,
                    "declarative_fixtures": decl_fixtures[:2],
                },
            },
        ),
        (
            "body-limit.json",
            {
                **common,
                "verification_id": "V43",
                "expected_cases": [
                    "V43-cl-n-minus-1-n-n-plus-1",
                    "V43-cl-1gib-preallocation-reject",
                    "V43-cl-1mib-w03-boundary",
                    "V43-fragmented-13byte-tls-records",
                    "V43-declared-vs-actual-short-eof-and-extra-bytes",
                    "V43-chunked-and-close-delimited-limits",
                    "V43-header-byte-cap-and-slow-chunk-timeout",
                ],
                "executed_cases": [
                    "test_pacs_v2_client::test_v43_preallocation_body_and_header_limits",
                ],
                "evidence_summary": {
                    "max_header_bytes": 8192,
                    "max_response_body_bytes": 1048576,
                    "active_response_handles_after_rejection": 0,
                    "note": "Linked kcenon::network adapter V43 matrix is verified in #581 (W14).",
                },
            },
        ),
        (
            "handles.json",
            {
                **common,
                "verification_id": "V44",
                "expected_cases": [
                    "V44-single-close-and-double-close-error",
                    "V44-close-failure-disclosure-suppression",
                    "V44-80-sequential-requests-above-64-pool-cap",
                    "V44-decode-error-drop-no-leak",
                    "V44-panic-unwind-c-destructor-active-count-zero",
                ],
                "executed_cases": [
                    "test_pacs_v2_client::test_v44_raii_handle_lifecycle_unwind_and_close_suppression",
                ],
                "evidence_summary": {
                    "release_and_asan_ubsan_verified": True,
                    "leaked_handles_on_normal_error_and_unwind": 0,
                },
            },
        ),
        (
            "salus-types.json",
            {
                **common,
                "verification_id": "V45",
                "expected_cases": [
                    "V45-positive-phi-map-and-patient-id-match",
                    "V45-e-type-impure-call-inside-phi-map",
                    "V45-e-phi-unrevealed-output-and-secret-print",
                ],
                "executed_cases": [
                    "test_pacs_v2_decoder::test_v45_protected_types_and_compile_diagnostics",
                    "test_pacs_v2_decoder::test_w03_capabilities_counts_detail_headers_and_v45_extended_mir_native_release_asan",
                    "pacs_v2_phi_map_cell_reject.sal",
                    "pacs_v2_phi_map_impure_reject.sal",
                    "pacs_v2_phi_output_reject.sal",
                    "pacs_v2_v45_counts_impure_reject.sal",
                    "pacs_v2_v45_extended_reject.sal",
                ],
                "evidence_summary": {
                    "ui_negative_fixtures": decl_fixtures[2:],
                },
            },
        ),
        (
            "reveal.json",
            {
                **common,
                "verification_id": "V46",
                "expected_cases": [
                    "T058-release-audit-chain-verified",
                    "V46-missing-and-unwritable-salus-audit-log",
                    "T059-correlation-audit-sync-failure-preserves-receipt",
                    "T060-T062-missing-dup-mismatch-ref-blocks-disclosure",
                    "T063-prior-session-and-revocation-blocks-disclosure",
                    "V46-growing-audit-history-0-100-1000",
                ],
                "executed_cases": [
                    "test_pacs_v2_client::test_v46_reveal_audit_durability_revocation_correlation_and_growth",
                ],
                "evidence_summary": {
                    "zero_local_disclosures_on_failure": True,
                    "server_transfer_correlation_receipts_preserved": True,
                    "audit_history_sizes_verified": [0, 100, 1000],
                },
            },
        ),
    ]

    for fname, payload in artifacts:
        write_artifact(fname, payload)
    print(f"Captured {len(artifacts)} W13 artifacts under {OUT_DIR}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
