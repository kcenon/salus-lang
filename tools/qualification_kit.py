#!/usr/bin/env python3
"""Executable Tool Qualification Kit runner on a sample Class B medical product (#71, #27)."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import salus_evidence  # noqa: E402
import salus_regulatory  # noqa: E402
import salus_sbom_provenance as sp  # noqa: E402

SAMPLE_CLASS_B_SOURCE = """#![safety_class(B)]
module sample_infusion_guard;

#[req("REQ-INF-01")]
#[risk_control("RC-DOSE-LIMIT")]
fn check_rate(rate_ml_h: i32) -> bool {
    return rate_ml_h > 0 && rate_ml_h <= 500;
}

#[verifies("REQ-INF-01", "RC-DOSE-LIMIT")]
fn test_check_rate() -> bool {
    return check_rate(125) && !check_rate(1000);
}
"""


def _git_head() -> str:
    try:
        out = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
        return out
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def _compiler_sha256() -> str:
    salus_bin = ROOT / "compiler" / "prototype" / "build" / "salus"
    if salus_bin.is_file():
        return hashlib.sha256(salus_bin.read_bytes()).hexdigest()
    return "unbuilt"


def run_qualification_kit() -> dict:
    with tempfile.TemporaryDirectory(prefix="salus-qual-kit-") as tmp:
        tmp_dir = Path(tmp)
        src_path = tmp_dir / "sample_infusion_guard.sal"
        src_path.write_text(SAMPLE_CLASS_B_SOURCE, encoding="utf-8")

        profile_errors = salus_regulatory.check_safety_profiles([src_path])
        unsafe_inv, unsafe_violations = salus_regulatory.audit_unsafe_inventory([src_path])
        mir_hits = {
            "check_rate": {"branches_total": 2, "branches_covered": 2},
            "test_check_rate": {"branches_total": 1, "branches_covered": 1},
        }
        trace_matrix = salus_regulatory.build_coverage_traceability_matrix([src_path], mir_hits)

        artifact = tmp_dir / "sample_infusion_guard.bin"
        artifact.write_bytes(b"SALUS_CLASS_B_SAMPLE_RELEASE_BINARY")
        commit = _git_head()
        prov = sp.generate_provenance(artifact, commit, "salus-v1-qual", 1796860800, profile="release")
        sbom = sp.generate_sbom(
            "sample-infusion-guard",
            "1.0.0",
            [
                sp.SoupComponent("rustls", "0.23.2", "Apache-2.0", "supported", "2029-12-31", "a" * 64),
                sp.SoupComponent("monocypher", "4.0.2", "BSD-2-Clause", "supported", "2029-12-31", "b" * 64),
            ],
        )

        # Verify non-release profile is strictly refused (G4 criterion 6)
        non_release_refused = False
        try:
            salus_evidence.build_evidence_package(
                tmp_dir / "bad-evidence",
                "sample-infusion-guard",
                "B",
                "debug",
                prov,
                sbom,
                trace_matrix,
                unsafe_inv,
                {"formative_usability": "not measured"},
            )
        except ValueError as exc:
            non_release_refused = "E_EVIDENCE_PROFILE" in str(exc)

        manifest_path = salus_evidence.build_evidence_package(
            tmp_dir / "evidence",
            "sample-infusion-guard",
            "B",
            "release",
            prov,
            sbom,
            trace_matrix,
            unsafe_inv,
            {"formative_usability": "not measured", "safety_manual": "docs/safety-manual.md"},
        )
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

    passed = (
        not profile_errors
        and not unsafe_violations
        and len(trace_matrix) == 2
        and non_release_refused
        and manifest["profile"] == "release"
        and manifest["safety_class"] == "B"
    )
    return {
        "status": "pass" if passed else "fail",
        "source_commit": commit,
        "compiler_sha256": _compiler_sha256(),
        "safety_manual": "docs/safety-manual.md",
        "profile_errors": profile_errors,
        "unsafe_violations": unsafe_violations,
        "traceability_rows": len(trace_matrix),
        "non_release_refused": non_release_refused,
        "evidence_files": manifest["files"],
    }


def main() -> int:
    report = run_qualification_kit()
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
