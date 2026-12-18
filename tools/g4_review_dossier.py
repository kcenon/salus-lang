#!/usr/bin/env python3
"""Pre-submission G4 regulatory, security, and medical domain dossier builder (#71, #73).

Aggregates automated G4 prerequisite checks (qualification kit, CVD drill,
sealed diagnostics drill, G3b reconciliation walkthrough, and offline
kcenon.lock.json verification) alongside SHA-256 bindings of governance documents.
Fail-closed readiness evaluation keeps `v1_release_ready` False until independent
external RA (#71), penetration test, and 7-domain clinical reviews (#73) pass.
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from typing import Any

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import cvd_drill  # noqa: E402
import g3b_reconcile_walkthrough  # noqa: E402
import qualification_kit  # noqa: E402
import sealed_diag_drill  # noqa: E402

DEFAULT_COMPILER = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus"))
KCENON_LOCK_PATH = ROOT / "runtime/adapters/kcenon.lock.json"

GOVERNANCE_DOCS = (
    "docs/safety-manual.md",
    "spec/soup-inventory.md",
    "runtime/adapters/kcenon.lock.json",
    "docs/prereg/g4-decision-package.md",
    "docs/prereg/g4-security-medical-review.md",
)

PENTEST_SURFACES = ["PT-01", "PT-02", "PT-03", "PT-04", "PT-05"]
CLINICAL_FEATURE_DOMAINS = [
    "MED-01",
    "MED-02",
    "MED-03",
    "MED-04",
    "MED-05",
    "MED-06",
    "MED-07",
]

_HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def _sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _git_head() -> str:
    try:
        return subprocess.check_output(
            ["git", "rev-parse", "HEAD"],
            cwd=ROOT,
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=10,
        ).strip()
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def verify_kcenon_lock_offline(lock_path: Path = KCENON_LOCK_PATH) -> dict[str, Any]:
    """Validate kcenon.lock.json schema, main-ref pinning, and SHA formats offline."""
    data = json.loads(lock_path.read_text(encoding="utf-8"))
    repos = data.get("repositories")
    issues: list[str] = []

    if data.get("schema") != "salus.kcenon.lock.v1":
        issues.append(f"unexpected schema: {data.get('schema')!r}")
    if data.get("default_ref") != "main" or data.get("release_ref") != "main":
        issues.append("default_ref and release_ref must both be 'main'")
    if not isinstance(repos, dict) or len(repos) != 9:
        issues.append(f"expected 9 locked repositories, found {len(repos) if isinstance(repos, dict) else 'invalid'}")
        repos = {}

    for name, entry in sorted(repos.items()):
        if not isinstance(entry, dict):
            issues.append(f"{name}: invalid entry")
            continue
        if entry.get("ref") != "main":
            issues.append(f"{name}: ref={entry.get('ref')!r} != 'main'")
        if not _HEX40_RE.match(str(entry.get("commit_sha", ""))):
            issues.append(f"{name}: invalid commit_sha")
        if not _HEX40_RE.match(str(entry.get("tree_sha", ""))):
            issues.append(f"{name}: invalid tree_sha")
        if not _HEX64_RE.match(str(entry.get("tree_sha256", ""))):
            issues.append(f"{name}: invalid tree_sha256")

    return {
        "path": "runtime/adapters/kcenon.lock.json",
        "schema": data.get("schema"),
        "default_ref": data.get("default_ref"),
        "release_ref": data.get("release_ref"),
        "repository_count": len(repos),
        "repositories": sorted(repos.keys()),
        "verified": len(issues) == 0,
        "issues": issues,
    }


def _is_exact_int(value: Any, target: int) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value == target


def evaluate_v1_readiness(dossier: dict[str, Any]) -> bool:
    """Fail-closed v1 readiness gate across automated prerequisites and all 3 external reviews."""
    if dossier.get("technical_prerequisites_status") != "pass":
        return False

    ext_ra = dossier.get("external_ra_review")
    ext_pt = dossier.get("external_pentest")
    ext_med = dossier.get("medical_domain_review")
    if not (isinstance(ext_ra, dict) and isinstance(ext_pt, dict) and isinstance(ext_med, dict)):
        return False

    if ext_ra.get("status") != "passed" or not _is_exact_int(ext_ra.get("blocking_findings"), 0):
        return False
    if ext_pt.get("status") != "passed" or not _is_exact_int(ext_pt.get("unresolved_critical_high"), 0):
        return False
    total = len(CLINICAL_FEATURE_DOMAINS)
    if (
        ext_med.get("status") != "approved"
        or not _is_exact_int(ext_med.get("total_features"), total)
        or not _is_exact_int(ext_med.get("approved_features"), total)
    ):
        return False
    return True


def build_dossier(compiler: Path = DEFAULT_COMPILER) -> dict[str, Any]:
    """Run all automated G4 prerequisite checks and assemble the external review dossier."""
    resolved_compiler = Path(compiler).resolve()
    tqk_report = qualification_kit.run_qualification_kit(compiler=resolved_compiler)
    cvd_report = cvd_drill.run_simulated_drill()
    sealed_report = sealed_diag_drill.run_field_failure_drill(salus_path=resolved_compiler)
    walkthrough_report = g3b_reconcile_walkthrough.run_walkthrough()
    lock_check = verify_kcenon_lock_offline()

    document_sha256 = {rel: _sha256_file(ROOT / rel) for rel in GOVERNANCE_DOCS}

    prereq_ok = (
        tqk_report.get("status") == "pass"
        and cvd_report.get("status") == "pass"
        and sealed_report.get("status") == "pass"
        and walkthrough_report.get("status") == "pass"
        and lock_check.get("verified") is True
    )

    dossier: dict[str, Any] = {
        "schema": "salus-g4-review-dossier-v1",
        "generated_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "repository_head": _git_head(),
        "linked_issues": ["#27", "#32", "#71", "#73"],
        "technical_prerequisites_status": "pass" if prereq_ok else "fail",
        "document_sha256": document_sha256,
        "kcenon_lock": lock_check,
        "prerequisites": {
            "qualification_kit": {
                "status": tqk_report.get("status"),
                "tool_version": tqk_report.get("tool_version"),
                "compiler_sha256": tqk_report.get("compiler_sha256"),
                "runtime_sha256": tqk_report.get("runtime_sha256"),
                "binary_sha256": tqk_report.get("binary_sha256"),
                "non_release_refused": tqk_report.get("non_release_refused"),
            },
            "cvd_drill": {
                "status": cvd_report.get("status"),
                "defect_id": cvd_report.get("defect_id"),
                "audit_chain_valid": cvd_report.get("audit_chain_valid"),
            },
            "sealed_diagnostics_drill": {
                "status": sealed_report.get("status"),
                "drill_id": sealed_report.get("drill_id"),
                "audit_chain_valid": sealed_report.get("audit_chain_valid"),
            },
            "g3b_reconcile_walkthrough": {
                "status": walkthrough_report.get("status"),
                "walkthrough_id": walkthrough_report.get("walkthrough_id"),
                "formative_evaluation": walkthrough_report.get("formative_evaluation"),
                "handoff_verified": walkthrough_report.get("handoff_verified"),
            },
        },
        "external_ra_review": {
            "issue": "#71",
            "linked_evidence_issue": "#27",
            "status": "pending",
            "external_reviewers": 0,
            "blocking_findings": None,
        },
        "external_pentest": {
            "issue": "#73",
            "criterion": "G4-3",
            "attack_surfaces": list(PENTEST_SURFACES),
            "status": "pending",
            "assessor": None,
            "unresolved_critical_high": None,
        },
        "medical_domain_review": {
            "issue": "#73",
            "criterion": "G4-4",
            "feature_ids": list(CLINICAL_FEATURE_DOMAINS),
            "status": "pending",
            "approved_features": 0,
            "total_features": len(CLINICAL_FEATURE_DOMAINS),
        },
    }
    dossier["v1_release_ready"] = evaluate_v1_readiness(dossier)
    return dossier


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=DEFAULT_COMPILER, help="Path to salus binary")
    parser.add_argument("--output", type=Path, default=None, help="Optional JSON output file path")
    args = parser.parse_args(argv)

    dossier = build_dossier(compiler=args.compiler)
    rendered = json.dumps(dossier, indent=2, sort_keys=True) + "\n"
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(rendered, encoding="utf-8")
    print(rendered, end="")
    return 0 if dossier["technical_prerequisites_status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
