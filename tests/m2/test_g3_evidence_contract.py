#!/usr/bin/env python3
"""Contract checks for Linux x86-64 G3 A01 equivalence (#21) and ANO-003 250 ms ACK evidence (#12)."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review" / "m2-equivalence"))
import measure_ack  # noqa: E402

EVIDENCE_DIR = ROOT / "review" / "m2-equivalence" / "evidence" / "4b3ec05-linux-x86-64"
EXPECTED_COMMIT = None
WORKERS = ("rust-a01", "native-a01")
BINARIES = (*WORKERS, "salus", "libsalus_rt.a")
RECORDS = ("build.txt", "a01-retry-and-rejection.json", "a01-training-admission.json",
           "m2-suite.txt", "g3-defensive-fuzz.json")


def check_build_records(directory: pathlib.Path, env: dict[str, str]) -> None:
    """Cross-check the retained records. The workflow checks the binaries on the runner."""
    manifest = (directory / "build.sha256").read_bytes()
    if hashlib.sha256(manifest).hexdigest() != env.get("build_manifest_sha256"):
        raise ValueError("build manifest digest mismatch")
    entries = {}
    for line in manifest.decode("ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([\w.-]+)", line)
        if not match or match[2] in entries:
            raise ValueError("invalid or duplicate manifest entry")
        entries[match[2]] = match[1]
    if set(entries) != set(BINARIES + RECORDS):
        raise ValueError("unexpected build manifest contents")
    workers = "".join(f"{entries[name]}  {name}\n" for name in WORKERS)
    if (directory / "workers.sha256").read_bytes() != workers.encode("ascii"):
        raise ValueError("worker digests do not match the manifest")
    for name in RECORDS:
        if hashlib.sha256((directory / name).read_bytes()).hexdigest() != entries[name]:
            raise ValueError(f"{name} digest mismatch")
    metadata = "".join(f"{key}={env[key]}\n" for key in ("commit", "clang", "rustc"))
    if (directory / "build.txt").read_bytes() != metadata.encode("utf-8"):
        raise ValueError("recorded build does not match measurement environment")


class G3LinuxEvidenceContractTests(unittest.TestCase):
    def test_env_records_linux_x86_64_and_rust_toolchain(self) -> None:
        env_map: dict[str, str] = {}
        for line in (EVIDENCE_DIR / "env.txt").read_text(encoding="utf-8").splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                self.assertNotIn(k.strip(), env_map, "duplicate environment field")
                env_map[k.strip()] = v.strip()
        for key in ("commit", "arch", "kernel", "mem_kb", "clang", "rustc", "python"):
            self.assertTrue(env_map.get(key), f"missing {key} in env.txt")
        self.assertEqual(env_map["arch"], "x86_64")
        self.assertRegex(env_map["commit"], r"^[0-9a-f]{40}$")
        if EXPECTED_COMMIT is not None:
            self.assertEqual(env_map["commit"], EXPECTED_COMMIT)
        # Pre-split archives have no build manifest. Always require one for the live CI check.
        if EXPECTED_COMMIT or "build_manifest_sha256" in env_map or (EVIDENCE_DIR / "build.sha256").exists():
            check_build_records(EVIDENCE_DIR, env_map)

    def test_both_a01_cases_equivalent_against_expected_and_rust(self) -> None:
        for fname in ("a01-training-admission.json", "a01-retry-and-rejection.json"):
            data = json.loads((EVIDENCE_DIR / fname).read_text(encoding="utf-8"))
            self.assertEqual(data["status"], "equivalent", fname)
            for eng in ("rust", "ast", "mir", "native"):
                self.assertEqual(data["expected"][eng]["status"], "equivalent", f"{fname}:{eng}")
                self.assertEqual(data["expected"][eng]["differences"], [], f"{fname}:{eng}")
            for eng in ("ast", "mir", "native"):
                self.assertEqual(data["against_rust"][eng]["status"], "equivalent", f"{fname}:vs-rust:{eng}")
                self.assertEqual(data["against_rust"][eng]["differences"], [], f"{fname}:vs-rust:{eng}")

    def test_ano_003_250ms_ack_summary_and_raw_jsonl(self) -> None:
        summary = json.loads((EVIDENCE_DIR / "ack-summary.json").read_text(encoding="utf-8"))
        self.assertEqual(summary["host"], "Linux-x86_64")
        self.assertEqual(summary["deadline_ms"], 250)
        self.assertEqual(summary["engines"], ["rust", "ast", "mir", "native"])
        totals = summary["totals"]
        self.assertEqual(totals["attempts"], 80)
        self.assertEqual(totals["completed"], 80)
        self.assertEqual(totals["ack_timeouts"], 0)
        self.assertEqual(totals["build_failures"], 0)
        self.assertEqual(totals["aborted"], 0)
        self.assertEqual(totals["total_acks"], 360)
        for case_name, expected_acks in (("training-admission", 10), ("retry-and-rejection", 80)):
            for eng in ("rust", "ast", "mir", "native"):
                bucket = summary["cases"][case_name][eng]
                self.assertEqual(bucket["attempts"], 10)
                self.assertEqual(bucket["completed"], 10)
                self.assertEqual(bucket["ack_timeouts"], 0)
                self.assertEqual(bucket["total_acks"], expected_acks)
                self.assertLessEqual(bucket["max_ack_ms"], 250.0)
        rows = [json.loads(line) for line in
                (EVIDENCE_DIR / "ack-measure.jsonl").read_text(encoding="utf-8").splitlines() if line.strip()]
        self.assertCountEqual([(row["case"], row["repeat"]) for row in rows],
                              [(case, repeat) for case in measure_ack.CASES for repeat in range(1, 11)])
        for row in rows:
            self.assertIs(type(row["repeat"]), int)
            self.assertIs(type(row["exit_code"]), int)
            self.assertEqual(row["exit_code"], 0)
            self.assertEqual(row["engines"], summary["engines"])
        rebuilt = measure_ack.summarize_rows(rows)
        # Archived Linux evidence is also checked from other hosts.
        rebuilt["host"] = "Linux-x86_64"
        self.assertEqual(json.dumps(summary, sort_keys=True), json.dumps(rebuilt, sort_keys=True))


class BuildRecordTests(unittest.TestCase):
    def test_recorded_deadline_miss_stays_incomparable(self) -> None:
        directory = ROOT / "review/m2-equivalence/evidence/37a3415-linux-x86-64"
        rows = [json.loads(line) for line in (directory / "ack-measure.jsonl").read_text().splitlines()]
        failed, = (r for r in rows if r["exit_code"])
        self.assertEqual((failed["case"], failed["repeat"], failed["exit_code"]), ("retry-and-rejection", 9, 2))
        self.assertEqual(failed["report"]["expected"]["rust"],
                         {"status": "incomparable", "reason": "ack_timeout",
                          "ack_timeout": {"request_ordinal": 4, "phase": "frame_wait",
                                          "elapsed_ns": 250441492, "deadline_ms": 250}})
        rebuilt = measure_ack.summarize_rows(rows)
        rebuilt["host"] = "Linux-x86_64"
        self.assertEqual(rebuilt, json.loads((directory / "ack-summary.json").read_text()))
        self.assertEqual(rebuilt["totals"], {"attempts": 80, "completed": 79, "ack_timeouts": 1,
                                             "build_failures": 0, "aborted": 0, "total_acks": 328})

    def test_manifest_binds_worker_list_build_identity_and_retained_files(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            directory = pathlib.Path(tmp)
            env = {"commit": "a" * 40, "clang": "test compiler", "rustc": "test rustc"}
            for name in RECORDS:
                (directory / name).write_bytes(name.encode("ascii"))
            (directory / "build.txt").write_text("".join(f"{k}={v}\n" for k, v in env.items()), encoding="utf-8")
            lines = [f"{'f' * 64}  {name}\n" for name in BINARIES]
            lines.extend(f"{hashlib.sha256((directory / name).read_bytes()).hexdigest()}  {name}\n"
                         for name in RECORDS)
            raw = "".join(lines).encode("ascii")
            (directory / "build.sha256").write_bytes(raw)
            env["build_manifest_sha256"] = hashlib.sha256(raw).hexdigest()
            (directory / "workers.sha256").write_bytes("".join(lines[:2]).encode("ascii"))
            check_build_records(directory, env)
            for name in ("build.sha256", "workers.sha256", *RECORDS):
                with self.subTest(changed=name):
                    path = directory / name
                    original = path.read_bytes()
                    path.write_bytes(original + b"x")
                    with self.assertRaises(ValueError):
                        check_build_records(directory, env)
                    path.write_bytes(original)
            with self.assertRaises(ValueError):
                check_build_records(directory, {**env, "commit": "b" * 40})
            for invalid in (lines[:-1], lines + [lines[0]], [lines[0].replace("rust-a01", "other"), *lines[1:]]):
                raw = "".join(invalid).encode("ascii")
                (directory / "build.sha256").write_bytes(raw)
                with self.assertRaises(ValueError):
                    check_build_records(directory, {**env, "build_manifest_sha256": hashlib.sha256(raw).hexdigest()})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--check-dir", type=pathlib.Path)
    args, remaining = parser.parse_known_args()
    if args.check_dir is not None:
        EVIDENCE_DIR = args.check_dir
        EXPECTED_COMMIT = os.environ.get("GITHUB_SHA")
    unittest.main(argv=[sys.argv[0], *remaining])
