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
sys.path.insert(0, str(ROOT / "tools"))
import measure_ack  # noqa: E402
import product_fuzz_evidence  # noqa: E402

EVIDENCE_DIR = ROOT / "review" / "m2-equivalence" / "evidence" / "4b3ec05-linux-x86-64"
EXPECTED_COMMIT = None
LINUX_HOST = "Linux-x86_64"
WORKERS = ("rust-a01", "native-a01")
BINARIES = (*WORKERS, "salus", "libsalus_rt.a")
RECORDS = ("build.txt", "a01-retry-and-rejection.json", "a01-training-admission.json",
           "m2-suite.txt", "g3-defensive-fuzz.json")


def check_build_records(directory: pathlib.Path, env: dict[str, str]) -> dict[str, str]:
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
    return entries


def check_receiver_trace(row: dict) -> None:
    """Check successful CI traces against the fixed cases, independently of ACK timing."""
    traces = row["report"].get("receiver_phases_ns")
    if not isinstance(traces, dict) or set(traces) != set(measure_ack.ALL_ENGINES):
        raise ValueError("missing receiver traces")
    case = row["case"]
    for frames in traces.values():
        if not isinstance(frames, list) or len(frames) != measure_ack.ACKS_PER_CASE[case]:
            raise ValueError("missing receiver frame")
        last = 0
        for ordinal, frame in enumerate(frames, 1):
            names = ["ordinal", "ordinal_locked", "ordinal_commit", "dispatch"]
            if ordinal in (1, 3, 4):  # New admissions. Replays and rejections only persist the ordinal.
                names += ["stage", "stage_locked", "stage_commit", "fhir_check",
                          "mark_attempt", "mark_attempt_locked", "mark_attempt_commit", "fhir_put",
                          "finish", "finish_locked", "finish_commit"]
            names += ["send", "sent"]
            if not isinstance(frame, dict) or set(frame) != set(names):
                raise ValueError("unexpected receiver phases")
            for name in names:
                value = frame[name]
                if type(value) is not int or value < last:
                    raise ValueError("invalid receiver phase timestamp")
                last = value
            if frame["sent"] <= frame["ordinal"]:
                raise ValueError("missing receiver frame duration")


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
            self.assertIn(env_map["journal_mount"].split()[-1], ("ext4", "xfs"))
            for key in ("scratch_device", "build_device", "journal_device", "compiler_bytes"):
                self.assertGreater(int(env_map[key]), 0)
        # Pre-split archives have no build manifest. Always require one for the live CI check.
        if EXPECTED_COMMIT or "build_manifest_sha256" in env_map or (EVIDENCE_DIR / "build.sha256").exists():
            entries = check_build_records(EVIDENCE_DIR, env_map)
            if EXPECTED_COMMIT is not None:
                fuzz_data = json.loads((EVIDENCE_DIR / "g3-defensive-fuzz.json").read_text(encoding="utf-8"))
                product_fuzz_evidence.validate_product_fuzz_evidence(
                    fuzz_data, suite="g3", expected_salus_sha256=entries["salus"]
                )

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
        self.assertEqual(summary["host"], LINUX_HOST)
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
            if EXPECTED_COMMIT:
                check_receiver_trace(row)
                self.assertNotIn("validated_ack_ns", row["report"])
        rebuilt = measure_ack.summarize_rows(rows)
        # Archived Linux evidence is also checked from other hosts.
        rebuilt["host"] = LINUX_HOST
        self.assertEqual(json.dumps(summary, sort_keys=True), json.dumps(rebuilt, sort_keys=True))


class BuildRecordTests(unittest.TestCase):
    def test_receiver_trace_requires_all_four_transactions_and_ordered_timestamps(self) -> None:
        names = ("ordinal ordinal_locked ordinal_commit dispatch stage stage_locked stage_commit fhir_check "
                 "mark_attempt mark_attempt_locked mark_attempt_commit fhir_put finish finish_locked finish_commit "
                 "send sent").split()
        frame = dict(zip(names, range(1, len(names) + 1)))
        traces = {engine: [frame] for engine in measure_ack.ALL_ENGINES}
        row = {"case": "training-admission", "report": {"receiver_phases_ns": traces}}
        check_receiver_trace(row)
        for broken in ([], [frame, frame], [dict.fromkeys(frame, 0)], [{**frame, "stage_locked": False}],
                       [{**frame, "finish_commit": 1}], [{k: t for k, t in frame.items() if k != "mark_attempt_commit"}]):
            with self.subTest(broken=broken), self.assertRaises(ValueError):
                traces["rust"] = broken
                check_receiver_trace(row)

    def test_first_admission_timeout_on_a_separate_runner_stays_incomparable(self) -> None:
        directory = ROOT / "review/m2-equivalence/evidence/d41e7d1-linux-x86-64"
        env = dict(line.split("=", 1) for line in (directory / "env.txt").read_text().splitlines())
        check_build_records(directory, env)
        rows = [json.loads(line) for line in (directory / "ack-measure.jsonl").read_text().splitlines()]
        failed, = (r for r in rows if r["exit_code"])
        self.assertEqual((failed["case"], failed["repeat"], failed["exit_code"]), ("training-admission", 1, 2))
        self.assertEqual(failed["report"]["expected"]["ast"]["ack_timeout"],
                         {"request_ordinal": 1, "phase": "frame_wait", "elapsed_ns": 250426532, "deadline_ms": 250})
        self.assertNotIn("ack_timing", failed["report"])
        rebuilt = measure_ack.summarize_rows(rows)
        rebuilt["host"] = LINUX_HOST
        self.assertEqual(rebuilt, json.loads((directory / "ack-summary.json").read_text()))
        self.assertEqual(rebuilt["totals"], {"attempts": 80, "completed": 79, "ack_timeouts": 1,
                                             "build_failures": 0, "aborted": 0, "total_acks": 356})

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
        rebuilt["host"] = LINUX_HOST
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

    def test_g3_product_fuzz_evidence_contract_accepts_valid_and_rejects_legacy_or_corrupt(self) -> None:
        salus_sha = "1" * 64
        valid = {
            "schema": product_fuzz_evidence.SCHEMA_VERSION,
            "suite": "g3",
            "fuzz_engine": "libfuzzer",
            "seed": 20261210,
            "runs_per_target": 300,
            "product_binary": {"path": "compiler/prototype/build/salus", "sha256": salus_sha},
            "elapsed_ms": 100.0,
            "targets_run": len(product_fuzz_evidence.SUITE_TARGETS["g3"]),
            "failures": 0,
            "errors": 0,
            "targets": [
                {
                    "name": spec.name,
                    "kind": spec.kind,
                    "source": spec.source,
                    "source_sha256": "a" * 64,
                    "corpus_dir": spec.corpus_dir,
                    "corpus_files": 6,
                    "runs": 300,
                    "exit_code": 0,
                    "crashes": 0,
                    "elapsed_ms": 10.0,
                    "sanitizers": "libfuzzer",
                }
                for spec in product_fuzz_evidence.SUITE_TARGETS["g3"]
            ],
        }
        product_fuzz_evidence.validate_product_fuzz_evidence(valid, suite="g3", expected_salus_sha256=salus_sha)

        # Legacy Python-model schema or wrong salus binary digest or missing target must fail closed.
        legacy = {
            "seed": 20261210,
            "fuzz_iterations_per_parser": 300,
            "tests_run": 5,
            "failures": 0,
            "errors": 0,
            "tls_soup": {"declared_soup": "rustls-0.23"},
        }
        with self.assertRaises(ValueError):
            product_fuzz_evidence.validate_product_fuzz_evidence(legacy, suite="g3")

        with self.assertRaises(ValueError):
            product_fuzz_evidence.validate_product_fuzz_evidence(valid, suite="g3", expected_salus_sha256="2" * 64)

        missing_hl7 = dict(valid, targets=[t for t in valid["targets"] if t["name"] != "sal_hl7"])
        missing_hl7["targets_run"] = len(missing_hl7["targets"])
        with self.assertRaises(ValueError):
            product_fuzz_evidence.validate_product_fuzz_evidence(missing_hl7, suite="g3")

        crashed = json.loads(json.dumps(valid))
        crashed["targets"][0]["crashes"] = 1
        with self.assertRaises(ValueError):
            product_fuzz_evidence.validate_product_fuzz_evidence(crashed, suite="g3")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--check-dir", type=pathlib.Path)
    args, remaining = parser.parse_known_args()
    if args.check_dir is not None:
        EVIDENCE_DIR = args.check_dir
        EXPECTED_COMMIT = os.environ.get("GITHUB_SHA")
    unittest.main(argv=[sys.argv[0], *remaining])
