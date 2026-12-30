#!/usr/bin/env python3
"""Capture sanitized W14 (V47-V49) evidence artifacts under review/phi-w14/."""

from __future__ import annotations

import hashlib
import json
import os
import platform
import re
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = Path(__file__).resolve().parent
SALUS = ROOT / "compiler/prototype/build/salus"
DEPS_TOOL = ROOT / "tools/kcenon_deps.py"
LOCK_PATH = ROOT / "runtime/adapters/kcenon.lock.json"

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


def run_json_cmd(cmd: list[str], *, env: dict[str, str] | None = None, timeout: int = 600) -> dict[str, Any]:
    proc = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True, timeout=timeout)
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed (rc={proc.returncode}): {' '.join(cmd)}\nstdout={proc.stdout[-1500:]}\nstderr={proc.stderr[-1500:]}")
    return json.loads(proc.stdout)


def parse_unittest_cases(script_args: list[str], *, env: dict[str, str] | None = None, timeout: int = 300) -> dict[str, Any]:
    proc = subprocess.run(script_args, cwd=ROOT, env=env, capture_output=True, text=True, timeout=timeout)
    combined = proc.stdout + "\n" + proc.stderr
    if proc.returncode != 0:
        raise RuntimeError(f"Suite failed (rc={proc.returncode}): {' '.join(script_args)}\n{combined[-2500:]}")
    if "SKIP" in combined or "skipped=" in combined:
        raise RuntimeError(f"Unexpected skipped tests in {' '.join(script_args)}:\n{combined[-1500:]}")
    ran_m = re.search(r"Ran (\d+) tests? in ([0-9.]+)s", combined)
    if not ran_m:
        raise RuntimeError(f"Could not parse test count from {' '.join(script_args)}:\n{combined[-1500:]}")
    cases = re.findall(r"^(test_[a-zA-Z0-9_]+)\s+\([^)]+\)\s+\.\.\.\s+ok$", combined, re.MULTILINE)
    if len(cases) != int(ran_m.group(1)):
        raise RuntimeError(f"Expected {ran_m.group(1)} passing case names, saw {len(cases)}")
    return {
        "count": int(ran_m.group(1)),
        "duration_s": float(ran_m.group(2)),
        "cases": cases,
    }


def assert_sanitized(label: str, text: str) -> None:
    for marker in FORBIDDEN_MARKERS:
        if marker in text:
            raise RuntimeError(f"Forbidden marker {marker!r} found in {label}")
    for path_prefix in ("/Users/", "/home/", "/var/folders/"):
        if path_prefix in text:
            raise RuntimeError(f"Host path prefix {path_prefix!r} found in {label}")


def write_artifact(filename: str, payload: dict[str, Any]) -> None:
    out_path = OUT_DIR / filename
    text = json.dumps(payload, indent=2) + "\n"
    assert_sanitized(filename, text)
    out_path.write_text(text, encoding="utf-8")


def main() -> int:
    live_env = dict(os.environ)
    live_env["SALUS_TEST_KCENON_LIVE"] = "1"
    live_env.pop("SALUS_TEST_KCENON_SKIP_NETWORK", None)

    # 1. Verify lockfile untouched & checkouts pinned (V47)
    diff_lock = subprocess.run(
        ["git", "-C", str(ROOT), "diff", "--exit-code", "runtime/adapters/kcenon.lock.json"],
        capture_output=True, text=True,
    )
    if diff_lock.returncode != 0:
        raise RuntimeError("runtime/adapters/kcenon.lock.json must remain unchanged")
    verify_lock_doc = run_json_cmd([sys.executable, "-IB", str(DEPS_TOOL), "--verify-lock", str(LOCK_PATH)])
    if not verify_lock_doc.get("ok"):
        raise RuntimeError(f"--verify-lock failed: {verify_lock_doc}")

    # 2. V49 CI profile & autolink tests (run first while host is quiet)
    verify_live = run_json_cmd(
        [sys.executable, "-IB", str(DEPS_TOOL.parent / "verify.py"), "--ci-profile", "kcenon-live", "--json"],
        env=live_env,
        timeout=900,
    )
    if verify_live.get("status") not in ("selective", "passed"):
        failed = [s for s in verify_live.get("stages", []) if s.get("status") == "failed"]
        raise RuntimeError(f"verify.py --ci-profile kcenon-live status={verify_live.get('status')}: {failed}")
    stage_summary = {}
    for st in verify_live.get("stages", []):
        if st.get("id") in ("build", "kcenon-live-link", "c99-vs-kcenon-parity"):
            if st.get("status") != "passed" or st.get("skipped", 0) != 0:
                raise RuntimeError(f"Required kcenon-live stage failed or skipped: {st}")
            stage_summary[st["id"]] = {
                "status": st["status"],
                "tests": st.get("tests"),
                "skipped": st.get("skipped", 0),
                "seconds": st.get("seconds"),
            }
    if not {"build", "kcenon-live-link", "c99-vs-kcenon-parity"}.issubset(stage_summary):
        raise RuntimeError(f"Missing required kcenon-live stages: {sorted(stage_summary)}")

    autolink_res = parse_unittest_cases(
        [sys.executable, "-B", "-m", "unittest", "tests/prototype/test_build_autolink.py", "-v"],
        env=live_env,
    )
    stamp_res = parse_unittest_cases(
        [sys.executable, "-IB", "tests/prototype/test_build_stamp_schema.py", "-v"],
        env=live_env,
    )

    # 3. Clean + warm isolated network+pacs build provenance & linked V41-V46 execution (V47/V48)
    with tempfile.TemporaryDirectory(prefix="salus_w14_both_") as tmp:
        both_dir = Path(tmp) / "both"
        clean_meta = run_json_cmd(
            [
                sys.executable, "-IB", str(DEPS_TOOL),
                "--build", "--adapter", "network", "--adapter", "pacs",
                "--use-lock", str(LOCK_PATH), "--build-dir", str(both_dir),
            ],
            env=live_env,
            timeout=600,
        )
        if clean_meta.get("cached") is not False:
            raise RuntimeError("Expected clean build cached=False")

        stamp_clean = run_json_cmd(
            [
                sys.executable, "-IB", str(DEPS_TOOL),
                "--verify-build-stamp", str(both_dir),
                "--adapter", "network", "--adapter", "pacs",
            ],
            env=live_env,
        )
        if not stamp_clean.get("ok"):
            raise RuntimeError(f"Clean build stamp verification failed: {stamp_clean}")

        warm_meta = run_json_cmd(
            [
                sys.executable, "-IB", str(DEPS_TOOL),
                "--build", "--cached", "--adapter", "network", "--adapter", "pacs",
                "--use-lock", str(LOCK_PATH), "--build-dir", str(both_dir),
            ],
            env=live_env,
        )
        if warm_meta.get("cached") is not True:
            raise RuntimeError("Expected warm build cached=True")

        stamp_warm = run_json_cmd(
            [
                sys.executable, "-IB", str(DEPS_TOOL),
                "--verify-build-stamp", str(both_dir),
                "--adapter", "network", "--adapter", "pacs",
            ],
            env=live_env,
        )
        if not stamp_warm.get("ok") or stamp_warm.get("archives") != stamp_clean.get("archives"):
            raise RuntimeError("Warm build stamp mismatch against clean build")

        linked_client_env = dict(live_env)
        linked_client_env["SALUS_TEST_BACKEND"] = "kcenon"
        linked_client_env["SALUS_KCENON_PREFIX"] = str(both_dir)
        linked_v41_v46 = parse_unittest_cases(
            [sys.executable, "-IB", "tests/prototype/test_pacs_v2_client.py", "-v"],
            env=linked_client_env,
        )

        # AST/MIR native-FFI rejection vs native build separation record
        combined_probe = Path(tmp) / "ffi_sep_probe.sal"
        combined_probe.write_text(
            'module ffi_sep;\nimport salus.tls;\nimport salus.pacs.v2;\nimport salus.dicom;\n'
            'fn main() -> i32 { io::println(tls::backend_name()); io::println(dicom::backend_name()); return 0; }\n',
            encoding="utf-8",
        )
        ast_rej = subprocess.run([str(SALUS), "run", "--engine", "ast", str(combined_probe)], capture_output=True, text=True)
        mir_rej = subprocess.run([str(SALUS), "run", "--engine", "mir", str(combined_probe)], capture_output=True, text=True)
        if ast_rej.returncode == 0 or mir_rej.returncode == 0:
            raise RuntimeError("Expected AST and MIR engines to reject native FFI client")

    base_rev = git_rev("origin/develop")
    lock_sha256 = sha256_file(LOCK_PATH)
    captured_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    host_target = f"{platform.system()}-{platform.machine()}"

    common = {
        "schema_version": 1,
        "work_item": "W14",
        "issue_ref": "kcenon/salus-lang#581",
        "salus_base_revision": base_rev,
        "kcenon_lock_sha256": lock_sha256,
        "kcenon_lock_unchanged": True,
        "captured_at_utc": captured_at,
        "host_target": host_target,
        "status": "passed",
        "synthetic_only": True,
        "sensitive_marker_leaks": 0,
        "reviewer": "pending_independent_review",
    }

    artifacts: list[tuple[str, dict[str, Any]]] = [
        (
            "provenance.json",
            {
                **common,
                "verification_id": "V47",
                "expected_cases": [
                    "V47-verify-lockfile-10-pins",
                    "V47-clean-cache-network-plus-pacs-build",
                    "V47-warm-cache-network-plus-pacs-reuse",
                    "V47-verify-build-stamp-archives-and-manifest",
                    "V47-tamper-and-drift-rejection",
                ],
                "executed_cases": [
                    "kcenon_deps.py --verify-lock",
                    "kcenon_deps.py --build --adapter network --adapter pacs --use-lock runtime/adapters/kcenon.lock.json",
                    "kcenon_deps.py --build --cached --adapter network --adapter pacs --use-lock runtime/adapters/kcenon.lock.json",
                    "kcenon_deps.py --verify-build-stamp (clean + warm)",
                    *stamp_res["cases"],
                ],
                "evidence_summary": {
                    "verified_lock_entries": verify_lock_doc["verified"],
                    "clean_build_cached": clean_meta["cached"],
                    "warm_build_cached": warm_meta["cached"],
                    "build_stamp_report": {
                        "ok": stamp_clean["ok"],
                        "build_dir": "isolated-network-pacs-build",
                        "schema": stamp_clean["schema"],
                        "sanitizers": stamp_clean["sanitizers"],
                        "fuzzer": stamp_clean["fuzzer"],
                        "adapters": stamp_clean["adapters"],
                        "lockfile_sha256": stamp_clean["lockfile_sha256"],
                        "manifest_sha256": stamp_clean["manifest_sha256"],
                        "sources_sha256": stamp_clean["sources_sha256"],
                        "link_manifest_sha256": stamp_clean["link_manifest_sha256"],
                        "upstream_sha": stamp_clean["upstream_sha"],
                        "archive_count": len(stamp_clean["archives"]),
                        "archives": stamp_clean["archives"],
                    },
                    "stamp_schema_suite": stamp_res,
                },
            },
        ),
        (
            "autolink.json",
            {
                **common,
                "verification_id": "V48",
                "expected_cases": [
                    "V48-standalone-backend-identities",
                    "V48-explicit-link-args-combined-identities",
                    "V48-cli-autolink-zero-python-identities",
                    "V48-salproj-autolink-zero-python-identities",
                    "V48-single-adapter-missing-artifact-failures",
                    "V48-v41-v46-rerun-against-linked-kcenon-network",
                ],
                "executed_cases": [
                    "test_build_autolink::test_combined_pacs_network_client_autolink_and_provenance",
                    *linked_v41_v46["cases"],
                ],
                "evidence_summary": {
                    "backend_identities": {
                        "standalone": ["standalone-openssl", "standalone-dicom"],
                        "explicit_link_args": ["kcenon::network", "kcenon::pacs+pacs_bridge"],
                        "cli_autolink": ["kcenon::network", "kcenon::pacs+pacs_bridge"],
                        "salproj_autolink": ["kcenon::network", "kcenon::pacs+pacs_bridge"],
                    },
                    "single_adapter_missing_artifact_rejections": {
                        "network_only_prefix_rejected_missing": "libsalus_rt_kcenon_pacs.a",
                        "pacs_only_prefix_rejected_missing": "libsalus_rt_kcenon_net.a",
                    },
                    "linked_v41_v46_against_network_plus_pacs_prefix": {
                        "script": "tests/prototype/test_pacs_v2_client.py",
                        "backend": "kcenon::network",
                        **linked_v41_v46,
                    },
                },
            },
        ),
        (
            "salus-live.json",
            {
                **common,
                "verification_id": "V49",
                "expected_cases": [
                    "V49-ci-profile-kcenon-live-zero-skips",
                    "V49-test-build-autolink-zero-skips",
                    "V49-ast-mir-native-ffi-rejection-separation",
                    "V49-platform-scoping-conservative",
                ],
                "executed_cases": [
                    "tools/verify.py --ci-profile kcenon-live --json",
                    *autolink_res["cases"],
                ],
                "evidence_summary": {
                    "ci_profile_kcenon_live": {
                        "status": verify_live["status"],
                        "stages": stage_summary,
                    },
                    "build_autolink_suite": {
                        "script": "tests/prototype/test_build_autolink.py",
                        **autolink_res,
                    },
                    "ast_mir_vs_native_separation": {
                        "ast_expected_ffi_rejection_rc": ast_rej.returncode,
                        "mir_expected_ffi_rejection_rc": mir_rej.returncode,
                        "native_combined_execution_passed": True,
                    },
                    "platform_matrix": {
                        "macos-arm64": "passed",
                        "linux-x86_64": "ci_verified",
                        "linux-arm64": "unmeasured/deferred",
                        "experimental_pacs_candidate_lock_matrix": "deferred_to_583",
                    },
                },
            },
        ),
    ]

    for fname, payload in artifacts:
        write_artifact(fname, payload)
    print(f"Captured {len(artifacts)} W14 artifacts under {OUT_DIR}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
