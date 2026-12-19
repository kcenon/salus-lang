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
    "usability/reconciliation-cli-handoff.json",
    "review/g4-llm-proxy/ra-review-71.json",
    "review/g4-llm-proxy/pentest-73.json",
    "review/g4-llm-proxy/medical-domain-73.json",
)

LLM_PROXY_REVIEW_PATHS = {
    "ra_review_71": "review/g4-llm-proxy/ra-review-71.json",
    "pentest_73": "review/g4-llm-proxy/pentest-73.json",
    "medical_domain_73": "review/g4-llm-proxy/medical-domain-73.json",
}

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

    transitive = data.get("transitive_soup")
    if not isinstance(transitive, dict) or not isinstance(transitive.get("simdutf"), dict):
        issues.append("missing transitive_soup.simdutf entry")
        simdutf_entry: dict[str, Any] = {}
    else:
        simdutf_entry = transitive["simdutf"]
        for field in ("version", "ref", "repo", "license"):
            if not str(simdutf_entry.get(field, "")).strip():
                issues.append(f"simdutf: missing {field}")
        if not _HEX40_RE.match(str(simdutf_entry.get("commit_sha", ""))):
            issues.append("simdutf: invalid commit_sha")
        if not _HEX40_RE.match(str(simdutf_entry.get("tree_sha", ""))):
            issues.append("simdutf: invalid tree_sha")
        if not _HEX64_RE.match(str(simdutf_entry.get("tree_sha256", ""))):
            issues.append("simdutf: invalid tree_sha256")

    return {
        "path": "runtime/adapters/kcenon.lock.json",
        "schema": data.get("schema"),
        "default_ref": data.get("default_ref"),
        "release_ref": data.get("release_ref"),
        "repository_count": len(repos),
        "repositories": sorted(repos.keys()),
        "transitive_soup": sorted(transitive.keys()) if isinstance(transitive, dict) else [],
        "verified": len(issues) == 0,
        "issues": issues,
    }


def _is_exact_int(value: Any, target: int) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value == target


def load_llm_proxy_reviews() -> dict[str, dict[str, Any]]:
    """Load and validate Decision #23 LLM-proxy audit artifacts."""
    summaries: dict[str, dict[str, Any]] = {}
    for key, rel in LLM_PROXY_REVIEW_PATHS.items():
        path = ROOT / rel
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("schema") != "salus-g4-llm-proxy-review-v1":
            raise ValueError(f"E_LLM_PROXY_SCHEMA: unexpected schema in {rel}")
        if data.get("decision_ref") != "Decision #23":
            raise ValueError(f"E_LLM_PROXY_DECISION: unexpected decision_ref in {rel}")
        if not _is_exact_int(data.get("independent_human_reviewers"), 0):
            raise ValueError(f"E_LLM_PROXY_HUMAN: independent_human_reviewers must be 0 in {rel}")
        if data.get("clinical_clearance") is not False:
            raise ValueError(f"E_LLM_PROXY_CLEARANCE: clinical_clearance must be false in {rel}")
        status = data.get("status")
        pmr = data.get("personal_milestone_ready")
        if not isinstance(pmr, bool):
            raise ValueError(f"E_LLM_PROXY_STATUS: personal_milestone_ready must be bool in {rel}")
        if status == "verified":
            if pmr is not True:
                raise ValueError(f"E_LLM_PROXY_STATUS: verified {rel} must set personal_milestone_ready=true")
        elif status == "remediation_required":
            if pmr is not False:
                raise ValueError(f"E_LLM_PROXY_STATUS: remediation_required {rel} must set personal_milestone_ready=false")
        else:
            raise ValueError(f"E_LLM_PROXY_STATUS: unexpected status {status!r} in {rel}")

        findings = data.get("findings")
        if not isinstance(findings, list) or not findings:
            raise ValueError(f"E_LLM_PROXY_FINDINGS: missing findings list in {rel}")

        summary: dict[str, Any] = {
            "path": rel,
            "sha256": _sha256_file(path),
            "schema": data["schema"],
            "decision_ref": data["decision_ref"],
            "issue": data.get("issue"),
            "review_type": data.get("review_type"),
            "status": status,
            "independent_human_reviewers": data["independent_human_reviewers"],
            "clinical_clearance": data["clinical_clearance"],
            "personal_milestone_ready": pmr,
            "finding_count": len(findings),
        }
        if key == "ra_review_71":
            expected_ids = {f"RA-F{i:02d}" for i in range(1, 13)}
            if {f.get("id") for f in findings} != expected_ids:
                raise ValueError("E_LLM_PROXY_RA: missing RA-F01..RA-F12 entries")
            if any(f.get("disposition") != "remediated" for f in findings):
                raise ValueError("E_LLM_PROXY_RA: un-remediated RA finding")
            if status != "verified" or not _is_exact_int(data.get("blocking_findings"), 0) or data.get("issue") != "#71":
                raise ValueError("E_LLM_PROXY_RA: invalid RA gate counters")
            summary["blocking_findings"] = data["blocking_findings"]
        elif key == "pentest_73":
            expected_ids = {f"PT-F{i:02d}" for i in range(1, 23)}
            if {f.get("id") for f in findings} != expected_ids:
                raise ValueError("E_LLM_PROXY_PT: missing PT-F01..PT-F22 entries")
            dispositions = {f.get("disposition") for f in findings}
            if not dispositions <= {"remediated", "reopened"}:
                raise ValueError(f"E_LLM_PROXY_PT: unexpected PT dispositions {sorted(dispositions)}")
            reopened_ch = sum(
                1
                for f in findings
                if f.get("disposition") == "reopened" and f.get("severity") in {"Critical", "High"}
            )
            reopened_any = sum(1 for f in findings if f.get("disposition") == "reopened")
            uch = data.get("unresolved_critical_high")
            if (
                data.get("issue") != "#73"
                or data.get("attack_surfaces") != list(PENTEST_SURFACES)
                or not isinstance(uch, int)
                or isinstance(uch, bool)
                or uch != reopened_ch
            ):
                raise ValueError("E_LLM_PROXY_PT: invalid pentest counters")
            if (reopened_ch > 0 or reopened_any > 0) and (status != "remediation_required" or pmr is not False):
                raise ValueError("E_LLM_PROXY_PT: reopened PT finding requires remediation_required & personal_milestone_ready=false")
            summary["attack_surfaces"] = list(data["attack_surfaces"])
            summary["unresolved_critical_high"] = uch
            summary["reopened_findings"] = [f["id"] for f in findings if f.get("disposition") == "reopened"]
        elif key == "medical_domain_73":
            expected_ids = {f"MED-F{i:02d}" for i in range(1, 18)}
            if {f.get("id") for f in findings} != expected_ids:
                raise ValueError("E_LLM_PROXY_MED: missing MED-F01..MED-F17 entries")
            deferrals = data.get("prototype_boundary_deferrals")
            if not isinstance(deferrals, list) or len(deferrals) < 3:
                raise ValueError("E_LLM_PROXY_MED: missing prototype_boundary_deferrals")
            total = len(CLINICAL_FEATURE_DOMAINS)
            if (
                data.get("issue") != "#73"
                or data.get("feature_ids") != list(CLINICAL_FEATURE_DOMAINS)
                or not _is_exact_int(data.get("unresolved_critical_high"), 0)
                or not _is_exact_int(data.get("verified_features"), total)
                or not _is_exact_int(data.get("total_features"), total)
            ):
                raise ValueError("E_LLM_PROXY_MED: invalid medical domain counters")
            summary["feature_ids"] = list(data["feature_ids"])
            summary["unresolved_critical_high"] = data["unresolved_critical_high"]
            summary["verified_features"] = data["verified_features"]
            summary["total_features"] = data["total_features"]
            summary["deferred_prototype_boundaries"] = [d.get("finding_id") for d in deferrals]
        summaries[key] = summary
    return summaries


def evaluate_personal_milestone_readiness(dossier: dict[str, Any]) -> bool:
    """Fail-closed Decision #23 Tier-1 gate: automated prereqs + verified LLM-proxy records."""
    if dossier.get("technical_prerequisites_status") != "pass":
        return False

    llm_proxy = dossier.get("llm_proxy_review")
    if not isinstance(llm_proxy, dict):
        return False

    for key in ("ra_review_71", "pentest_73", "medical_domain_73"):
        rec = llm_proxy.get(key)
        if not isinstance(rec, dict):
            return False
        if rec.get("decision_ref") != "Decision #23":
            return False
        if rec.get("status") != "verified":
            return False
        if rec.get("personal_milestone_ready") is not True:
            return False
        if rec.get("clinical_clearance") is not False:
            return False
        if not _is_exact_int(rec.get("independent_human_reviewers"), 0):
            return False
        count = rec.get("finding_count")
        if not isinstance(count, int) or isinstance(count, bool) or count <= 0:
            return False

    ra = llm_proxy["ra_review_71"]
    if ra.get("issue") != "#71" or not _is_exact_int(ra.get("blocking_findings"), 0):
        return False

    pt = llm_proxy["pentest_73"]
    if (
        pt.get("issue") != "#73"
        or pt.get("attack_surfaces") != list(PENTEST_SURFACES)
        or not _is_exact_int(pt.get("unresolved_critical_high"), 0)
    ):
        return False

    med = llm_proxy["medical_domain_73"]
    total = len(CLINICAL_FEATURE_DOMAINS)
    if (
        med.get("issue") != "#73"
        or med.get("feature_ids") != list(CLINICAL_FEATURE_DOMAINS)
        or not _is_exact_int(med.get("unresolved_critical_high"), 0)
        or not _is_exact_int(med.get("verified_features"), total)
        or not _is_exact_int(med.get("total_features"), total)
    ):
        return False

    return True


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
    cvd_report = cvd_drill.run_simulated_drill(salus_path=resolved_compiler)
    sealed_report = sealed_diag_drill.run_field_failure_drill(salus_path=resolved_compiler)
    walkthrough_report = g3b_reconcile_walkthrough.run_walkthrough()
    lock_check = verify_kcenon_lock_offline()
    llm_proxy_review = load_llm_proxy_reviews()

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
        "llm_proxy_review": llm_proxy_review,
    }
    dossier["personal_milestone_ready"] = evaluate_personal_milestone_readiness(dossier)
    dossier["clinical_regulatory_ready"] = evaluate_v1_readiness(dossier)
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
