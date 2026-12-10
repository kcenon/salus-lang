#!/usr/bin/env python3
"""Contract checks for Linux x86-64 G2 equivalence (#19) and ANO-004 sanitized native (#13) evidence."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PLAN_PATH = ROOT / "review" / "g2-coverage" / "plan.json"
EVIDENCE_DIR = ROOT / "review" / "g2-coverage" / "evidence" / "e6a359b-linux-x86-64"


def _sha256_file(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _resolve_file(directory: pathlib.Path, *candidates: str) -> pathlib.Path:
    for name in candidates:
        candidate = directory / name
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"none of {candidates} found in {directory}")


def validate_g2_evidence_dir(directory: pathlib.Path, *, require_plan_match: bool = True) -> dict:
    env_path = _resolve_file(directory, "env.txt")
    normal_path = _resolve_file(directory, "normal.json", "measure-normal.txt")
    sanitized_path = _resolve_file(directory, "sanitized.json", "measure-sanitized.txt")
    oracle_path = _resolve_file(directory, "unit-oracle-398.json", "unit-oracle-398.txt")

    env_map: dict[str, str] = {}
    for line in env_path.read_text(encoding="utf-8").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            env_map[key.strip()] = value.strip()

    for required_key in ("commit", "arch", "kernel", "mem_kb", "clang", "python"):
        if not env_map.get(required_key):
            raise AssertionError(f"missing {required_key} in {env_path}")
    if env_map["arch"] != "x86_64":
        raise AssertionError(f"expected x86_64 host, got {env_map['arch']!r}")

    plan_sha = _sha256_file(PLAN_PATH)

    normal = json.loads(normal_path.read_text(encoding="utf-8"))
    sanitized = json.loads(sanitized_path.read_text(encoding="utf-8"))
    oracle = json.loads(oracle_path.read_text(encoding="utf-8"))

    for label, payload, expect_sanitized in (
        ("normal", normal, False),
        ("sanitized", sanitized, True),
    ):
        if payload.get("status") != "scalar-match":
            raise AssertionError(f"{label}: expected status='scalar-match', got {payload.get('status')!r}")
        if payload.get("host") != "Linux-x86_64":
            raise AssertionError(f"{label}: expected host='Linux-x86_64', got {payload.get('host')!r}")
        if payload.get("planned") != 16 or payload.get("measured") != 16 or payload.get("matched") != 16:
            raise AssertionError(
                f"{label}: expected 16/16/16 cases, got "
                f"{payload.get('planned')}/{payload.get('measured')}/{payload.get('matched')}"
            )
        if payload.get("unmeasured"):
            raise AssertionError(f"{label}: unmeasured cases present: {payload.get('unmeasured')}")
        if payload.get("floor_failures"):
            raise AssertionError(f"{label}: floor failures present: {payload.get('floor_failures')}")
        points = payload.get("points") or {}
        if len(points) < 24:
            raise AssertionError(f"{label}: expected >= 24 observation points, got {len(points)}")
        for point_id, counts in points.items():
            if counts.get("matched", 0) < counts.get("minimum", 1):
                raise AssertionError(f"{label}: point {point_id} below minimum: {counts}")
        if require_plan_match and payload.get("plan_sha256") != plan_sha:
            raise AssertionError(
                f"{label}: plan_sha256 mismatch: {payload.get('plan_sha256')} != {plan_sha}"
            )
        sanitizers = payload.get("native_sanitizers") or {}
        if expect_sanitized:
            if "address" not in (sanitizers.get("llvm") or []):
                raise AssertionError(f"{label}: expected llvm address sanitizer, got {sanitizers}")
            rt = sanitizers.get("runtime") or []
            if "address" not in rt or "undefined" not in rt:
                raise AssertionError(f"{label}: expected runtime ASan+UBSan, got {sanitizers}")
            if not payload.get("native_runtime_sha256"):
                raise AssertionError(f"{label}: missing native_runtime_sha256")
        else:
            if sanitizers.get("llvm") or sanitizers.get("runtime"):
                raise AssertionError(f"{label}: expected unsanitized build, got {sanitizers}")

    if oracle.get("status") != "pass":
        raise AssertionError(f"oracle: expected status='pass', got {oracle.get('status')!r}")
    total = oracle.get("total", 0)
    if total < 398 or oracle.get("passed") != total:
        raise AssertionError(f"oracle: expected >=398 and all passing, got {oracle.get('passed')}/{total}")
    if oracle.get("failures"):
        raise AssertionError(f"oracle: unexpected failures: {oracle.get('failures')}")
    engine_passed = oracle.get("engine_passed") or {}
    if engine_passed.get("mir") != total or engine_passed.get("native") != total:
        raise AssertionError(f"oracle: expected mir & native == {total}, got {engine_passed}")

    return {
        "commit": env_map["commit"],
        "arch": env_map["arch"],
        "normal_cases": normal["matched"],
        "sanitized_cases": sanitized["matched"],
        "observation_points": len(sanitized["points"]),
        "unit_oracle_passed": oracle["passed"],
    }


class G2LinuxEvidenceContractTests(unittest.TestCase):
    def test_recorded_linux_x86_64_evidence_satisfies_issue_13_and_19(self) -> None:
        summary = validate_g2_evidence_dir(EVIDENCE_DIR, require_plan_match=True)
        self.assertEqual(summary["arch"], "x86_64")
        self.assertEqual(summary["normal_cases"], 16)
        self.assertEqual(summary["sanitized_cases"], 16)
        self.assertGreaterEqual(summary["observation_points"], 24)
        self.assertGreaterEqual(summary["unit_oracle_passed"], 398)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check-dir", type=pathlib.Path, help="Validate a CI evidence directory and exit.")
    args, remaining = parser.parse_known_args(argv)
    if args.check_dir is not None:
        summary = validate_g2_evidence_dir(args.check_dir, require_plan_match=True)
        print(json.dumps(summary, sort_keys=True))
        return 0
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(G2LinuxEvidenceContractTests)
    result = unittest.TextTestRunner(verbosity=2 if "-v" in remaining else 1).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
