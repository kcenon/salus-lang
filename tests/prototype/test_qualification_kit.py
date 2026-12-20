#!/usr/bin/env python3
"""Tests for Safety Manual and executable Tool Qualification Kit (#71, #27, #485)."""

from __future__ import annotations

import hashlib
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import qualification_kit  # noqa: E402


class QualificationKitTests(unittest.TestCase):
    def test_safety_manual_covers_class_ab_scope_tcb_and_limitations(self) -> None:
        manual = ROOT / "docs" / "safety-manual.md"
        self.assertTrue(manual.is_file())
        text = manual.read_text(encoding="utf-8")
        for needle in (
            "IEC 62304 Class A and Class B",
            "pre-qualification prototype toolchain",
            "no claim of regulatory compliance",
            "Trusted Computing Base",
            "not measured",
            "tools/qualification_kit.py",
            "SECURITY.md",
            "External RA Review Submission",
            "#71",
            "#27",
            "Pending External RA Review",
        ):
            self.assertIn(needle, text)
        self.assertRegex(text, r"Out of Scope[^\n]*IEC 62304 Class C[^\n]*hard real-time")
        self.assertNotIn("[x] Pass", text)

    def test_qualification_kit_executes_on_sample_class_b_product(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            output = pathlib.Path(tmp) / "output"
            report = qualification_kit.run_qualification_kit(output_dir=output)
            self.assertEqual(report["status"], "pass", report)
            self.assertEqual(json.loads((output / "report.json").read_bytes()), report)
            artifact = output / "sample_infusion_guard.bin"
            digest = hashlib.sha256(artifact.read_bytes()).hexdigest()
            self.assertEqual(report["binary_sha256"], digest)
            cli_manifest = json.loads((output / "evidence/manifest.json").read_bytes())
            self.assertEqual(cli_manifest["binary_digest"], digest)
            self.assertEqual(cli_manifest["usability_handoff"], "usability/handoff.json")
            self.assertEqual(cli_manifest["usability_handoff_sha256"], report["usability_handoff_sha256"])
            provenance = json.loads((output / "evidence/provenance.json").read_bytes())
            self.assertEqual(provenance["binary_digest"], digest)
            self.assertEqual(provenance["kit_repository_head"], report["kit_repository_head"])
            self.assertEqual(provenance["tool_version"], qualification_kit.TOOL_VERSION)
            self.assertEqual(provenance["linked_issues"], ["#27", "#71"])
            for rel_path, key in (
                ("docs/safety-manual.md", "safety_manual_sha256"),
                ("spec/soup-inventory.md", "soup_inventory_sha256"),
                ("runtime/adapters/kcenon.lock.json", "kcenon_lock_sha256"),
            ):
                expected_doc_hash = hashlib.sha256((ROOT / rel_path).read_bytes()).hexdigest()
                self.assertEqual(report[key], expected_doc_hash)
                self.assertEqual(provenance[key], expected_doc_hash)
            compiler = qualification_kit.DEFAULT_COMPILER.resolve()
            verified = subprocess.run([str(compiler), "verify-binary", "--provenance",
                                       str(output / "evidence/provenance.json"), str(artifact)],
                                      capture_output=True, text=True, timeout=15)
            self.assertEqual(verified.returncode, 0, verified.stderr)
            self.assertEqual(json.loads(verified.stdout)["binary_digest"], digest)
            self.assertEqual(provenance["compiler_sha256"], hashlib.sha256(compiler.read_bytes()).hexdigest())
            self.assertEqual(provenance["runtime_sha256"],
                             hashlib.sha256((compiler.parent / "libsalus_rt.a").read_bytes()).hexdigest())
            rows = json.loads((output / "evidence/traceability.json").read_bytes())
            self.assertEqual(
                {r["id"] for r in rows},
                {"REQ-INF-01", "RC-DOSE-LIMIT", "REQ-INF-02", "RC-PHI-ISOLATION"},
            )
            for row in rows:
                self.assertTrue(row["complete"])
                self.assertEqual((row["mir_decision_covered"], row["mir_decision_total"]), (3, 3))
            handoff_written = json.loads((output / "evidence/usability/handoff.json").read_bytes())
            self.assertEqual(handoff_written["formative_usability"], "not measured")
            self.assertGreaterEqual(len(handoff_written["residual_use_risks"]), 1)
            self.assertGreaterEqual(len(handoff_written["manufacturer_duties"]), 1)
            self.assertFalse((output / "rejected").exists())
            self.assertEqual(qualification_kit.run_qualification_kit(output_dir=output)["status"], "fail")
            self.assertEqual(json.loads((output / "report.json").read_bytes()), report)
        self.assertEqual(report["scope"], "synthetic sample")
        self.assertEqual(report["tool_version"], qualification_kit.TOOL_VERSION)
        self.assertTrue(report["host_platform"])
        self.assertEqual(report["linked_issues"], ["#27", "#71"])
        self.assertEqual(
            report["external_ra_review"],
            {
                "issue": "#71",
                "linked_evidence_issue": "#27",
                "status": "pending",
                "external_reviewers": 0,
                "blocking_findings": [],
            },
        )
        self.assertEqual(report["profile_errors"], [])
        self.assertEqual(report["unsafe_violations"], [])
        self.assertEqual(
            report["stdlib_imports_verified"],
            [
                "stdlib/salus/math.sal",
                "stdlib/salus/hl7.sal",
                "stdlib/salus/audit.sal",
                "stdlib/salus/crypto.sal",
                "stdlib/salus/env.sal",
            ],
        )
        self.assertEqual(
            set(report["features_verified"]),
            {
                "class_b_stdlib_imports",
                "ucum_physical_units",
                "phi_generic_reveal",
                "audited_unsafe_boundary",
                "native_runtime_linkage",
                "reproducible_release_provenance",
            },
        )
        self.assertGreaterEqual(report["native_boundary_check"]["audited_unsafe_blocks"], 1)
        self.assertGreaterEqual(report["native_boundary_check"]["extern_functions"], 2)
        self.assertEqual(len(report["native_boundary_check"]["binary_sha256"]), 64)
        self.assertEqual(len(report["kit_sha256"]), 64)
        self.assertEqual(len(report["evidence_manifest_sha256"]), 64)
        self.assertEqual(report["usability_handoff"], "usability/reconciliation-cli-handoff.json")
        self.assertEqual(len(report["usability_handoff_sha256"]), 64)
        self.assertEqual(len(report["mir_digest"]), 64)
        self.assertEqual(
            set(report["negative_controls_verified"]),
            {
                "missing_req",
                "class_b_import_a",
                "plaintext_no_reason",
                "unmarked_unsafe",
                "ucum_unit_mismatch",
                "phi_raw_channel",
                "native_evidence_debug_profile",
                "native_evidence_invalid_usability",
                "verify_binary_tampered",
            },
        )
        self.assertEqual(report["traceability_rows"], 4)
        self.assertTrue(report["non_release_refused"])
        self.assertIn("manifest.json", report["evidence_files"])
        self.assertIn("provenance.json", report["evidence_files"])
        self.assertIn("sbom.cdx.json", report["evidence_files"])
        self.assertIn("traceability.json", report["evidence_files"])
        self.assertIn("unsafe-audit.json", report["evidence_files"])
        self.assertIn("usability/handoff.json", report["evidence_files"])

    def test_missing_compiler_returns_failure_without_package(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            command = [sys.executable, "-IB", str(ROOT / "tools/qualification_kit.py"),
                       "--compiler", str(root / "absent"), "--output", str(root / "out")]
            result = subprocess.run(command, capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertEqual(json.loads(result.stdout)["status"], "fail")
            self.assertFalse((root / "out").exists())

    def test_malformed_sample_or_unobserved_branch_cannot_pass(self) -> None:
        sample = qualification_kit.SAMPLE_CLASS_B_SOURCE
        for changed, reason in (
            (sample.replace(', hazard = "H-SAMPLE-01"', ''), "E_SYNTAX"),
            (sample.replace("assert(!check_rate(100.0[mL], 0.0[h]));", ""), "missing MIR branch outcome"),
            (sample.replace("assert(check_rate(500.0[mL], 1.0[h]));", "assert(!check_rate(500.0[mL], 1.0[h]));"), "test"),
        ):
            with self.subTest(reason=reason), mock.patch.object(qualification_kit, "SAMPLE_CLASS_B_SOURCE", changed):
                report = qualification_kit.run_qualification_kit()
                self.assertEqual(report["status"], "fail", report)
                self.assertIn(reason, report["error"])


if __name__ == "__main__":
    unittest.main()
