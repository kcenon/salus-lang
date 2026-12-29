#!/usr/bin/env python3
"""Contract checks for Issue #89 additional native target approval evidence (macOS arm64)."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import runpy
from unittest.mock import patch
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PLAN_PATH = ROOT / "review" / "g2-coverage" / "plan.json"
VERSION_PATH = ROOT / "VERSION"
MACOS_ARM64_DIR = ROOT / "review" / "target-approval" / "macos-arm64"
LINUX_ARM64_DIR = ROOT / "review" / "target-approval" / "linux-arm64"
LINUX_WORKFLOW_PATH = ROOT / ".github" / "workflows" / "linux-arm64-target-approval.yml"
MACOS_WORKFLOW_PATH = ROOT / ".github" / "workflows" / "macos-arm64-target-approval.yml"
MACOS_STEPS = ROOT / "scripts" / "ci" / "macos-arm64.yml"
MACOS_CHECK = ROOT / "scripts" / "ci" / "check_macos_pr.py"
APPROVAL_DOC_PATH = ROOT / "docs" / "prereg" / "v1.1-native-target-approval.md"
ADR_013_DOC_PATH = ROOT / "docs" / "adr" / "adr-013-posix-v1-platform-policy.md"


def _sha256_file(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_target_approval_dir(
    directory: pathlib.Path,
    *,
    expected_arch: str,
    expected_host: str,
    expected_version: str | None = None,
) -> dict:
    env_path = directory / "env.txt"
    normal_path = directory / "normal.json"
    sanitized_path = directory / "sanitized.json"
    oracle_path = directory / "unit-oracle-398.json"
    hu_path = directory / "hu-two-paths-42.json"

    for required in (env_path, normal_path, sanitized_path, oracle_path, hu_path):
        if not required.is_file():
            raise FileNotFoundError(f"missing required approval artifact: {required}")

    env_map: dict[str, str] = {}
    for line in env_path.read_text(encoding="utf-8").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            env_map[key.strip()] = value.strip()

    for key in ("commit", "arch", "os", "kernel", "clang", "python"):
        if not env_map.get(key):
            raise AssertionError(f"missing {key} in {env_path}")
    if env_map["arch"] != expected_arch:
        raise AssertionError(f"expected arch={expected_arch!r}, got {env_map['arch']!r}")
    if expected_version is not None and env_map.get("version") != expected_version:
        raise AssertionError(
            f"expected version={expected_version!r}, got {env_map.get('version')!r} in {env_path}"
        )

    plan_sha = _sha256_file(PLAN_PATH)
    normal = json.loads(normal_path.read_text(encoding="utf-8"))
    sanitized = json.loads(sanitized_path.read_text(encoding="utf-8"))
    oracle = json.loads(oracle_path.read_text(encoding="utf-8"))
    hu = json.loads(hu_path.read_text(encoding="utf-8"))

    for label, payload, expect_san in (("normal", normal, False), ("sanitized", sanitized, True)):
        if payload.get("status") != "scalar-match":
            raise AssertionError(f"{label}: expected status='scalar-match', got {payload.get('status')!r}")
        if payload.get("host") != expected_host:
            raise AssertionError(f"{label}: expected host={expected_host!r}, got {payload.get('host')!r}")
        if (payload.get("planned"), payload.get("measured"), payload.get("matched")) != (16, 16, 16):
            raise AssertionError(f"{label}: expected 16/16/16 cases")
        if payload.get("unmeasured") or payload.get("floor_failures"):
            raise AssertionError(f"{label}: unmeasured or floor failures present")
        if len(payload.get("points") or {}) < 24:
            raise AssertionError(f"{label}: expected >= 24 observation points")
        if payload.get("plan_sha256") != plan_sha:
            raise AssertionError(f"{label}: plan_sha256 mismatch")
        san = payload.get("native_sanitizers") or {}
        if expect_san:
            if "address" not in (san.get("llvm") or []):
                raise AssertionError(f"{label}: missing llvm address sanitizer")
            rt = san.get("runtime") or []
            if "address" not in rt or "undefined" not in rt:
                raise AssertionError(f"{label}: missing runtime ASan+UBSan")
        else:
            if san.get("llvm") or san.get("runtime"):
                raise AssertionError(f"{label}: expected unsanitized native build")

    if oracle.get("status") != "pass":
        raise AssertionError(f"unit oracle failed: {oracle.get('status')!r}")
    total_units = oracle.get("total", 0)
    if total_units < 398 or oracle.get("passed") != total_units or oracle.get("failures"):
        raise AssertionError(f"unit oracle incomplete: {oracle.get('passed')}/{total_units}")
    eng = oracle.get("engine_passed") or {}
    if eng.get("mir") != total_units or eng.get("native") != total_units:
        raise AssertionError(f"unit oracle engine mismatch: {eng}")

    if hu.get("status") != "pass" or hu.get("host") != expected_host or hu.get("total") != 42:
        raise AssertionError(f"CT HU oracle unexpected header: {hu}")
    paths = hu.get("paths") or {}
    for engine in ("mir", "native"):
        entry = paths.get(engine) or {}
        if entry.get("matched") != 42 or entry.get("mismatches"):
            raise AssertionError(f"CT HU {engine} mismatch: {entry}")

    return {
        "commit": env_map["commit"],
        "version": env_map.get("version", ""),
        "arch": env_map["arch"],
        "host": expected_host,
        "normal_cases": normal["matched"],
        "sanitized_cases": sanitized["matched"],
        "observation_points": len(sanitized["points"]),
        "unit_oracle_passed": oracle["passed"],
        "ct_hu_matched": paths["native"]["matched"],
    }


class TargetApprovalContractTests(unittest.TestCase):
    def test_macos_arm64_approval_evidence_satisfies_issue_89(self) -> None:
        expected_version = VERSION_PATH.read_text(encoding="utf-8").strip()
        summary = validate_target_approval_dir(
            MACOS_ARM64_DIR,
            expected_arch="arm64",
            expected_host="Darwin-arm64",
            expected_version=expected_version,
        )
        self.assertEqual(summary["version"], expected_version)
        self.assertEqual(summary["normal_cases"], 16)
        self.assertEqual(summary["sanitized_cases"], 16)
        self.assertGreaterEqual(summary["observation_points"], 24)
        self.assertEqual(summary["unit_oracle_passed"], 398)
        self.assertEqual(summary["ct_hu_matched"], 42)

    def test_linux_arm64_approval_evidence_satisfies_issue_89(self) -> None:
        expected_version = VERSION_PATH.read_text(encoding="utf-8").strip()
        summary = validate_target_approval_dir(
            LINUX_ARM64_DIR,
            expected_arch="aarch64",
            expected_host="Linux-aarch64",
            expected_version=expected_version,
        )
        self.assertEqual(summary["version"], expected_version)
        self.assertEqual(summary["normal_cases"], 16)
        self.assertEqual(summary["sanitized_cases"], 16)
        self.assertGreaterEqual(summary["observation_points"], 24)
        self.assertEqual(summary["unit_oracle_passed"], 398)
        self.assertEqual(summary["ct_hu_matched"], 42)

    def test_arm64_target_approval_workflows_and_adr013_alignment(self) -> None:
        expected_version = VERSION_PATH.read_text(encoding="utf-8").strip()
        linux_wf = LINUX_WORKFLOW_PATH.read_text(encoding="utf-8")
        for token in (
            "ubuntu-24.04-arm",
            "measure.py",
            "--sanitize-native",
            "rehearse.py",
            "compare_engines.py",
            "--check-dir",
            "--arch aarch64",
            "--host Linux-aarch64",
        ):
            self.assertIn(token, linux_wf)

        macos_wf = MACOS_STEPS.read_text(encoding="utf-8")
        for token in (
            "regression:",
            "measure.py",
            "--sanitize-native",
            "rehearse.py",
            "compare_engines.py",
            "--check-dir",
            "--arch arm64",
            "--host Darwin-arm64",
            "detect_leaks=0",
        ):
            self.assertIn(token, macos_wf)

        approval_doc = APPROVAL_DOC_PATH.read_text(encoding="utf-8")
        for token in (
            "ADR-013",
            "macos-arm64-target-approval.yml",
            "linux-arm64-target-approval.yml",
            "Fail-Closed",
            expected_version,
        ):
            self.assertIn(token, approval_doc)
        self.assertNotIn("Build/smoke only", approval_doc)

        self.assertTrue(ADR_013_DOC_PATH.is_file())
        self.assertIn("#89", ADR_013_DOC_PATH.read_text(encoding="utf-8"))

    def test_macos_pr_uses_local_suites_and_keeps_tag_builds(self) -> None:
        workflows = MACOS_WORKFLOW_PATH.parent
        gate = MACOS_WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("pull_request:\n    branches: [develop, main]", gate)
        self.assertIn("statuses: read", gate)
        self.assertIn("runs-on: ubuntu-24.04", gate)
        self.assertIn("scripts/ci/check_macos_pr.py", gate)
        self.assertNotIn(": write", gate)
        self.assertTrue((ROOT / "examples/logic.sal").is_file())
        recipes = MACOS_STEPS.read_text(encoding="utf-8")
        regression, live = recipes.split("\n  live:\n")
        self.assertEqual(regression.count("      - name:"), 14)
        self.assertEqual(live.count("      - name:"), 6)
        for check in ("examples/logic.sal", "--ci-profile safety-pr", "shim_sanitizer_harness.c",
                      "test_cli_lang_core.py", "SALUS_TEST_NATIVE_REPL_SANITIZE"):
            self.assertIn(check, regression)
        for check in ('KCENON_USE_LOCK: "true"', "--ci-profile kcenon-live", "SALUS_TEST_SANITIZERS"):
            self.assertIn(check, live)
        for path in ("ci-matrix.yml", "prototype-regression.yml", "prototype-units.yml",
                     "kcenon-live-link.yml", MACOS_WORKFLOW_PATH.name):
            workflow = (workflows / path).read_text(encoding="utf-8")
            self.assertNotIn("macos-latest", workflow)
            self.assertNotIn("self-hosted", workflow)
        release = (workflows / "release-multiplatform.yml").read_text(encoding="utf-8")
        regular, tag = release.split("\n  build-darwin-release:\n")
        self.assertIn('  push:\n    tags: ["v*"]', regular)
        self.assertIn("  pull_request:\n    branches: [main]", regular)
        self.assertNotIn("runner: macos-", regular)
        self.assertIn("steps: &archive-steps", regular)
        self.assertIn("if: github.event_name == 'push' && startsWith(github.ref, 'refs/tags/v')", tag)
        self.assertIn("runner: macos-latest", tag)
        self.assertIn("steps: *archive-steps", tag)
        self.assertIn("needs: [build-native-archive, build-darwin-release]", tag)

    def test_macos_gate_requires_the_latest_owner_receipt_for_this_merge(self) -> None:
        gate = runpy.run_path(str(MACOS_CHECK))
        merge = "3" * 40
        status = dict(context="salus/macos-isolated", creator={"id": 42}, state="success",
                      description=f"PR #77 merge {merge} - 3 suites passed and 3 VM/runner removals verified")
        result = gate["result"]
        self.assertEqual(result([status], 42, 77, merge), "success")
        self.assertEqual(result([], 42, 77, merge), "missing")
        self.assertEqual(result([status], 42, 77, merge[:12] + "4" * 28), "missing")
        self.assertEqual(result([status], 42, 78, merge), "missing")
        self.assertEqual(result([dict(status, state="pending"), status], 42, 77, merge), "pending")
        for change in ({"creator": {"id": 17}}, {"state": "error"}, {"state": "failure"},
                       {"description": f"PR #77 merge {merge} - suites only"}):
            with self.subTest(change=change), self.assertRaises(SystemExit):
                result([dict(status, **change), status], 42, 77, merge)

    def test_macos_gate_rechecks_live_pr_and_times_out_without_proof(self) -> None:
        verify = runpy.run_path(str(MACOS_CHECK))["verify"]
        merge = "3" * 40
        repo = dict(id=9, owner={"id": 42})
        pr = dict(base=dict(ref="main", sha="1"*40), head=dict(ref="develop", sha="2"*40, repo=repo),
                  state="open", merged=False, draft=False, merge_commit_sha=merge)
        event = dict(number=77, repository=repo, pull_request=pr)
        status = dict(context="salus/macos-isolated", creator={"id": 42}, state="success",
                      description=f"PR #77 merge {merge} - 3 suites passed and 3 VM/runner removals verified")
        with patch.dict(verify.__globals__, api=lambda path: [status] if path.startswith("commits/") else pr):
            verify(event, merge)
            with self.assertRaises(SystemExit):
                verify(dict(event, pull_request=dict(pr, head=dict(pr["head"], repo={"id": 8}))), merge)
            with self.assertRaises(SystemExit):
                verify(dict(event, pull_request=dict(pr, base=dict(ref="main", sha="9"*40))), merge)
        for rows, limit in (([], 600), ([dict(status, state="pending")], 9000)):
            with patch.dict(verify.__globals__, api=lambda _: rows), patch("time.monotonic", side_effect=[0, limit]):
                with self.assertRaises(SystemExit):
                    verify(event, merge)


def _main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check-dir", type=pathlib.Path, default=None, help="Validate a generated target-approval directory")
    parser.add_argument("--arch", default="aarch64", help="Expected arch in env.txt when --check-dir is used")
    parser.add_argument("--host", default="Linux-aarch64", help="Expected host string when --check-dir is used")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose unittest output")
    args = parser.parse_args(argv)
    if args.check_dir is not None:
        summary = validate_target_approval_dir(
            args.check_dir, expected_arch=args.arch, expected_host=args.host,
        )
        print(json.dumps(summary, indent=2, sort_keys=True))
        return 0
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(TargetApprovalContractTests)
    result = unittest.TextTestRunner(verbosity=2 if args.verbose else 1).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(_main())
