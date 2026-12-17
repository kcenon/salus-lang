#!/usr/bin/env python3
"""Contract checks for Issue #89 additional native target approval evidence (macOS arm64)."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PLAN_PATH = ROOT / "review" / "g2-coverage" / "plan.json"
MACOS_ARM64_DIR = ROOT / "review" / "target-approval" / "macos-arm64"
LINUX_ARM64_DIR = ROOT / "review" / "target-approval" / "linux-arm64"


def _sha256_file(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_target_approval_dir(directory: pathlib.Path, *, expected_arch: str, expected_host: str) -> dict:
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
        summary = validate_target_approval_dir(
            MACOS_ARM64_DIR, expected_arch="arm64", expected_host="Darwin-arm64",
        )
        self.assertEqual(summary["normal_cases"], 16)
        self.assertEqual(summary["sanitized_cases"], 16)
        self.assertGreaterEqual(summary["observation_points"], 24)
        self.assertEqual(summary["unit_oracle_passed"], 398)
        self.assertEqual(summary["ct_hu_matched"], 42)

    def test_linux_arm64_approval_evidence_satisfies_issue_89(self) -> None:
        summary = validate_target_approval_dir(
            LINUX_ARM64_DIR, expected_arch="aarch64", expected_host="Linux-aarch64",
        )
        self.assertEqual(summary["normal_cases"], 16)
        self.assertEqual(summary["sanitized_cases"], 16)
        self.assertGreaterEqual(summary["observation_points"], 24)
        self.assertEqual(summary["unit_oracle_passed"], 398)
        self.assertEqual(summary["ct_hu_matched"], 42)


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
