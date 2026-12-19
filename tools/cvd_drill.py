#!/usr/bin/env python3
"""Simulated defect/CVD end-to-end drill (#72): intake -> SBOM impact -> advisory -> patch verification -> audit."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timezone
import json
from pathlib import Path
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


def _run_linked_runtime_soup_drill() -> dict:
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
        "0.1.5": sp.generate_sbom(
            "salus-gateway",
            "0.1.5",
            [
                sp.SoupComponent("monocypher", "4.0.2", "BSD-2-Clause OR CC0-1.0", "supported", "2029-12-31", "c" * 64),
                sp.SoupComponent("openssl", "3.5.5", "Apache-2.0", "supported", "2030-04-08", "d" * 64),
            ],
        ),
        "0.1.6": sp.generate_sbom(
            "salus-gateway",
            "0.1.6",
            [
                sp.SoupComponent("monocypher", "4.0.3", "BSD-2-Clause OR CC0-1.0", "supported", "2029-12-31", "e" * 64),
                sp.SoupComponent("openssl", "3.5.5", "Apache-2.0", "supported", "2030-04-08", "d" * 64),
            ],
        ),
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


def run_simulated_drill() -> dict:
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

    sboms = {
        "1.0.0": sp.generate_sbom(
            "salus-gateway",
            "1.0.0",
            [sp.SoupComponent("rustls", "0.23.1", "Apache-2.0", "supported", "2029-12-31", "a" * 64)],
        ),
        "1.0.1": sp.generate_sbom(
            "salus-gateway",
            "1.0.1",
            [sp.SoupComponent("rustls", "0.23.1", "Apache-2.0", "supported", "2029-12-31", "a" * 64)],
        ),
        "1.0.2": sp.generate_sbom(
            "salus-gateway",
            "1.0.2",
            [sp.SoupComponent("rustls", "0.23.2", "Apache-2.0", "supported", "2029-12-31", "b" * 64)],
        ),
    }
    affected, unaffected = identify_affected_releases(sboms, report)

    with tempfile.TemporaryDirectory(prefix="salus-cvd-drill-") as tmp:
        tmp_dir = Path(tmp)
        build_a = tmp_dir / "salus-gateway-1.0.2-a"
        build_b = tmp_dir / "salus-gateway-1.0.2-b"
        tampered = tmp_dir / "salus-gateway-1.0.2-tampered"
        payload = b"SALUS_PATCHED_RELEASE_1.0.2_RUSTLS_0.23.2"
        build_a.write_bytes(payload)
        build_b.write_bytes(payload)
        tampered.write_bytes(payload + b"X")

        reproducible = sp.verify_reproducible(build_a, build_b)
        prov = sp.generate_provenance(build_a, "patched-commit-102", "clang-21.1.8", 1796860800, profile="release")
        integrity_ok = sp.check_deployment_integrity(build_b, prov["sha256"])
        integrity_tampered = sp.check_deployment_integrity(tampered, prov["sha256"])

    bus = net_audit_policy.SeparatedTelemetryBus()
    bus.security.append("kcenon", "CVD_INTAKE_ACK", report.defect_id)
    bus.security.append("kcenon", "CVD_IMPACT_IDENTIFIED", ",".join(affected))
    bus.security.append("kcenon", "CVD_ADVISORY_PUBLISHED", report.defect_id)
    bus.security.append("kcenon", "CVD_PATCH_VERIFIED", prov["sha256"])

    return {
        "status": "pass",
        "defect_id": report.defect_id,
        "severity": report.severity,
        "ack_hours": ack_hours,
        "affected_releases": affected,
        "unaffected_releases": unaffected,
        "fixed_release": "1.0.2",
        "reproducible": reproducible,
        "patched_sha256": prov["sha256"],
        "integrity_ok": integrity_ok,
        "integrity_tampered": integrity_tampered,
        "audit_chain_valid": bus.security.verify_integrity(),
        "audit_events": len(bus.security.records),
        "runtime_soup_drill": _run_linked_runtime_soup_drill(),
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
