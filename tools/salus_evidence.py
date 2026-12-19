#!/usr/bin/env python3
"""#27: Release evidence package generator (salus evidence).

Strictly refuses non-release profiles (G4 ⑥) and bundles traceability, SBOM,
provenance, unsafe audit, and usability transfer metadata into an evidence directory.
"""

import hashlib
import json
from pathlib import Path


def _is_hex64(value: object) -> bool:
    if not isinstance(value, str) or len(value) != 64:
        return False
    return all(ch in "0123456789abcdef" for ch in value)


def build_evidence_package(
    out_dir: Path,
    product_name: str,
    safety_class: str,
    profile: str,
    provenance: dict,
    sbom: dict,
    traceability_matrix: list[dict],
    unsafe_inventory: list[dict],
    usability_notes: dict,
) -> Path:
    if profile != "release":
        raise ValueError(
            f"E_EVIDENCE_PROFILE: salus evidence refuses non-release profile '{profile}' (G4 criterion 6)"
        )
    if not isinstance(provenance, dict) or provenance.get("profile") != "release":
        raise ValueError("E_EVIDENCE_PROFILE: missing or conflicting release profile in provenance")
    if provenance.get("schema") != "salus.provenance.v1":
        raise ValueError("E_EVIDENCE_PROFILE: missing or unsupported provenance schema (requires salus.provenance.v1)")
    if provenance.get("reproducible") is not True or provenance.get("host_release_comparison") != "match":
        raise ValueError("E_EVIDENCE_PROFILE: provenance does not confirm a release rebuild")
    if not _is_hex64(provenance.get("binary_digest")):
        raise ValueError("E_EVIDENCE_PROFILE: provenance missing valid 64-hex binary_digest")
    if safety_class not in ("A", "B"):
        raise ValueError(f"E_EVIDENCE_CLASS: v1 evidence supports Class A/B only, got '{safety_class}'")
    if not isinstance(usability_notes, dict):
        raise ValueError("E_EVIDENCE_USABILITY: usability_notes must be a dictionary")
    formative = usability_notes.get("formative_usability")
    participants = usability_notes.get("representative_user_participants")
    residual_risks = usability_notes.get("residual_use_risks")
    duties = usability_notes.get("manufacturer_duties")
    if not isinstance(formative, str) or not formative.strip():
        raise ValueError("E_EVIDENCE_USABILITY: usability_notes requires non-empty formative_usability")
    if not isinstance(participants, int) or isinstance(participants, bool) or participants < 0:
        raise ValueError("E_EVIDENCE_USABILITY: usability_notes requires non-negative integer representative_user_participants")
    if not isinstance(residual_risks, list) or len(residual_risks) == 0:
        raise ValueError("E_EVIDENCE_USABILITY: usability_notes requires non-empty residual_use_risks")
    if not isinstance(duties, list) or len(duties) == 0:
        raise ValueError("E_EVIDENCE_USABILITY: usability_notes requires non-empty manufacturer_duties")

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "usability").mkdir(exist_ok=True)

    written_files = {
        "provenance.json": json.dumps(provenance, indent=2, sort_keys=True),
        "sbom.cdx.json": json.dumps(sbom, indent=2, sort_keys=True),
        "traceability.json": json.dumps(traceability_matrix, indent=2, sort_keys=True),
        "unsafe-audit.json": json.dumps(unsafe_inventory, indent=2, sort_keys=True),
        "usability/handoff.json": json.dumps(usability_notes, indent=2, sort_keys=True),
    }
    file_sha256: dict[str, str] = {}
    for rel, content in written_files.items():
        target = out_dir / rel
        target.write_text(content, encoding="utf-8")
        file_sha256[rel] = hashlib.sha256(target.read_bytes()).hexdigest()

    manifest = {
        "schema": "salus-evidence-package-v1",
        "product": product_name,
        "safety_class": safety_class,
        "profile": profile,
        "files": list(written_files.keys()),
        "file_sha256": file_sha256,
    }
    manifest_path = out_dir / "evidence-manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
    return manifest_path
