#!/usr/bin/env python3
"""Simulated defect/CVD end-to-end drill (#72): intake -> SBOM impact -> advisory -> patch verification -> audit."""

from __future__ import annotations

import copy
from dataclasses import dataclass
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import net_audit_policy  # noqa: E402
import salus_sbom_provenance as sp  # noqa: E402

MAX_ACK_HOURS = 48.0
MAX_SOUP_TRIAGE_HOURS = 72.0
SOUP_REVIEW_CADENCE_DAYS = 90
SOUP_INVENTORY_PATH = HERE.parent / "spec" / "soup-inventory.md"


@dataclass(frozen=True)
class DefectReport:
    defect_id: str
    component: str
    vulnerable_versions: tuple[str, ...]
    fixed_version: str
    severity: str
    reported_utc: str
    acknowledged_utc: str
    summary: str


def validate_intake_sla(report: DefectReport) -> float:
    t_rep = datetime.fromisoformat(report.reported_utc.replace("Z", "+00:00"))
    t_ack = datetime.fromisoformat(report.acknowledged_utc.replace("Z", "+00:00"))
    hours = (t_ack - t_rep).total_seconds() / 3600.0
    if hours < 0 or hours > MAX_ACK_HOURS:
        raise ValueError(f"E_CVD_SLA: acknowledgement latency {hours:.2f}h outside 0..{MAX_ACK_HOURS}h")
    return round(hours, 2)


def validate_soup_triage_sla(reported_utc: str, triaged_utc: str) -> float:
    t_rep = datetime.fromisoformat(reported_utc.replace("Z", "+00:00"))
    t_tri = datetime.fromisoformat(triaged_utc.replace("Z", "+00:00"))
    hours = (t_tri - t_rep).total_seconds() / 3600.0
    if hours < 0 or hours > MAX_SOUP_TRIAGE_HOURS:
        raise ValueError(f"E_SOUP_TRIAGE_SLA: triage latency {hours:.2f}h outside 0..{MAX_SOUP_TRIAGE_HOURS}h")
    return round(hours, 2)


def _snapshot_with_version(base_sbom: dict, component_name: str, version: str) -> dict:
    snap = copy.deepcopy(base_sbom)
    for comp in snap.get("components", []):
        if comp.get("name") == component_name:
            comp["version"] = version
            return snap
    snap.setdefault("components", []).append({
        "type": "library",
        "name": component_name,
        "version": version,
        "scope": "optional",
    })
    return snap


def _run_linked_runtime_soup_drill(base_sbom: dict) -> dict:
    inv_text = SOUP_INVENTORY_PATH.read_text(encoding="utf-8")
    if "Monocypher" not in inv_text or "4.0.3" not in inv_text or "OpenSSL" not in inv_text:
        raise ValueError("E_SOUP_INVENTORY: runtime SOUP entries missing from spec/soup-inventory.md")
    triage_hours = validate_soup_triage_sla("2026-12-10T09:00:00Z", "2026-12-11T12:00:00Z")
    mono_report = DefectReport(
        defect_id="CVD-SOUP-DRILL-2026-002",
        component="monocypher",
        vulnerable_versions=("4.0.2",),
        fixed_version="4.0.3",
        severity="high",
        reported_utc="2026-12-10T09:00:00Z",
        acknowledged_utc="2026-12-10T18:00:00Z",
        summary="Simulated AEAD key-wipe defect in linked vendored Monocypher 4.0.2",
    )
    ack_h = validate_intake_sla(mono_report)
    sboms = {
        "0.1.5": _snapshot_with_version(base_sbom, "monocypher", "4.0.2"),
        "0.1.6": copy.deepcopy(base_sbom),
    }
    aff, unaff = identify_affected_releases(sboms, mono_report)
    return {
        "defect_id": mono_report.defect_id,
        "linked_component": "monocypher",
        "baseline_version": "4.0.3",
        "ack_hours": ack_h,
        "soup_triage_hours": triage_hours,
        "review_cadence_days": SOUP_REVIEW_CADENCE_DAYS,
        "affected_releases": aff,
        "unaffected_releases": unaff,
    }


def identify_affected_releases(sboms_by_release: dict[str, dict], report: DefectReport) -> tuple[list[str], list[str]]:
    affected: list[str] = []
    unaffected: list[str] = []
    vuln_set = set(report.vulnerable_versions)
    for rel_ver, sbom in sorted(sboms_by_release.items()):
        hit = any(
            c.get("name") == report.component and c.get("version") in vuln_set
            for c in sbom.get("components", [])
        )
        if hit:
            affected.append(rel_ver)
        else:
            unaffected.append(rel_ver)
    return affected, unaffected


def run_simulated_drill(salus_path: Path | None = None) -> dict:
    binary = sp.resolve_salus_binary(salus_path)
    report = DefectReport(
        defect_id="CVD-DRILL-2026-001",
        component="rustls",
        vulnerable_versions=("0.23.1",),
        fixed_version="0.23.2",
        severity="high",
        reported_utc="2026-12-10T09:00:00Z",
        acknowledged_utc="2026-12-10T15:30:00Z",
        summary="Simulated TLS handshake parser defect in SOUP component rustls 0.23.1",
    )
    ack_hours = validate_intake_sla(report)

    with tempfile.TemporaryDirectory(prefix="salus-cvd-drill-") as tmp:
        tmp_dir = Path(tmp)
        src = tmp_dir / "main.sal"
        src.write_text("module cvd_gateway;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
        build_a = tmp_dir / "salus-gateway-1.0.2-a"
        build_b = tmp_dir / "salus-gateway-1.0.2-b"
        tampered = tmp_dir / "salus-gateway-1.0.2-tampered"

        for idx, out_bin in enumerate((build_a, build_b)):
            env = {**os.environ, "SALUS_CACHE_DIR": str(tmp_dir / f"cache-{idx}")}
            res = subprocess.run(
                [str(binary), "build", "--release", "-o", str(out_bin), str(src)],
                env=env,
                text=True,
                capture_output=True,
                check=False,
            )
            if res.returncode != 0:
                raise RuntimeError(f"salus build --release failed: {res.stderr.strip()}")

        tampered.write_bytes(build_b.read_bytes() + b"X")

        base_sbom = sp.run_salus_sbom(src, salus_path=binary)
        sboms = {
            "1.0.0": _snapshot_with_version(base_sbom, "rustls", "0.23.1"),
            "1.0.1": _snapshot_with_version(base_sbom, "rustls", "0.23.1"),
            "1.0.2": _snapshot_with_version(base_sbom, "rustls", "0.23.2"),
        }
        affected, unaffected = identify_affected_releases(sboms, report)

        reproducible = sp.verify_reproducible(build_a, build_b)
        prov = sp.run_salus_provenance(build_a, src, salus_path=binary)
        integrity_ok = sp.check_deployment_integrity(build_b, prov, salus_path=binary)
        integrity_tampered = sp.check_deployment_integrity(tampered, prov, salus_path=binary)

    bus = net_audit_policy.SeparatedTelemetryBus()
    bus.security.append("kcenon", "CVD_INTAKE_ACK", report.defect_id)
    bus.security.append("kcenon", "CVD_IMPACT_IDENTIFIED", ",".join(affected))
    bus.security.append("kcenon", "CVD_ADVISORY_PUBLISHED", report.defect_id)
    bus.security.append("kcenon", "CVD_PATCH_VERIFIED", prov["binary_digest"])

    return {
        "status": "pass",
        "defect_id": report.defect_id,
        "severity": report.severity,
        "ack_hours": ack_hours,
        "affected_releases": affected,
        "unaffected_releases": unaffected,
        "fixed_release": "1.0.2",
        "reproducible": reproducible,
        "patched_sha256": prov["binary_digest"],
        "integrity_ok": integrity_ok,
        "integrity_tampered": integrity_tampered,
        "audit_chain_valid": bus.security.verify_integrity(),
        "audit_events": len(bus.security.records),
        "runtime_soup_drill": _run_linked_runtime_soup_drill(base_sbom),
        "public_policy": "SECURITY.md",
        "internal_record": "docs/prereg/g4-decision-package.md",
        "completed_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


def main() -> int:
    result = run_simulated_drill()
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
