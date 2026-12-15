#!/usr/bin/env python3
"""#27: Release evidence package generator (salus evidence).

Strictly refuses non-release profiles (G4 ⑥) and bundles traceability, SBOM,
provenance, unsafe audit, and usability transfer metadata into an evidence directory.
"""

import json
from pathlib import Path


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
    if provenance.get("profile") != profile:
        raise ValueError("E_EVIDENCE_PROFILE: missing or conflicting release profile in provenance")
    # The earlier salus-provenance-v1 format has no rebuild result.
    needs_rebuild = "reproducible" in provenance or provenance.get("schema") == "salus.provenance.v1"
    if needs_rebuild and provenance.get("reproducible") is not True:
        raise ValueError("E_EVIDENCE_PROFILE: provenance does not confirm a release rebuild")
    if safety_class not in ("A", "B"):
        raise ValueError(f"E_EVIDENCE_CLASS: v1 evidence supports Class A/B only, got '{safety_class}'")

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "usability").mkdir(exist_ok=True)

    (out_dir / "provenance.json").write_text(json.dumps(provenance, indent=2, sort_keys=True), encoding="utf-8")
    (out_dir / "sbom.cdx.json").write_text(json.dumps(sbom, indent=2, sort_keys=True), encoding="utf-8")
    (out_dir / "traceability.json").write_text(json.dumps(traceability_matrix, indent=2, sort_keys=True), encoding="utf-8")
    (out_dir / "unsafe-audit.json").write_text(json.dumps(unsafe_inventory, indent=2, sort_keys=True), encoding="utf-8")
    (out_dir / "usability" / "handoff.json").write_text(json.dumps(usability_notes, indent=2, sort_keys=True), encoding="utf-8")

    manifest = {
        "schema": "salus-evidence-package-v1",
        "product": product_name,
        "safety_class": safety_class,
        "profile": profile,
        "files": [
            "provenance.json",
            "sbom.cdx.json",
            "traceability.json",
            "unsafe-audit.json",
            "usability/handoff.json",
        ],
    }
    manifest_path = out_dir / "evidence-manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2, sort_keys=True), encoding="utf-8")
    return manifest_path
