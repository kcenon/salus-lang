#!/usr/bin/env python3
"""End-to-end defect/CVD drill (#72, #485): intake -> real SBOM impact diff -> rebuild/provenance diff -> audit."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import net_audit_policy  # noqa: E402


def _resolve_salus_binary(salus_path: Path | None = None) -> Path:
    if salus_path is not None:
        return Path(salus_path).resolve()
    env_bin = os.environ.get("SALUS_BIN")
    if env_bin:
        return Path(env_bin).resolve()
    return (ROOT / "compiler" / "prototype" / "build" / "salus").resolve()


def _run_salus_sbom(
    source_path: Path, *, kcenon_lock: Path | None = None, salus_path: Path
) -> dict:
    cmd = [str(salus_path), "sbom", "--json", "--format", "cyclonedx"]
    if kcenon_lock is not None:
        cmd.extend(["--kcenon-lock", str(kcenon_lock)])
    cmd.append(str(source_path))
    res = subprocess.run(cmd, text=True, capture_output=True, timeout=60, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"salus sbom failed: {res.stderr.strip() or res.stdout.strip()}")
    return json.loads(res.stdout)


def _run_salus_provenance(
    binary_path: Path, source_path: Path, *, kcenon_lock: Path | None = None, salus_path: Path
) -> dict:
    cmd = [str(salus_path), "provenance", "-b", str(binary_path), "--json"]
    if kcenon_lock is not None:
        cmd.extend(["--kcenon-lock", str(kcenon_lock)])
    cmd.append(str(source_path))
    res = subprocess.run(cmd, text=True, capture_output=True, timeout=90, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"salus provenance failed: {res.stderr.strip() or res.stdout.strip()}")
    return json.loads(res.stdout)


def _check_deployment_integrity(binary_path: Path, prov: dict, *, salus_path: Path) -> str:
    with tempfile.NamedTemporaryFile("w", suffix=".prov.json", delete=False, encoding="utf-8") as tf:
        json.dump(prov, tf)
        prov_path = Path(tf.name)
    try:
        res = subprocess.run(
            [str(salus_path), "verify-binary", "--provenance", str(prov_path), str(binary_path)],
            text=True, capture_output=True, timeout=30, check=False,
        )
        return "OK" if res.returncode == 0 else "HALT_AND_QUARANTINE"
    finally:
        prov_path.unlink(missing_ok=True)

MAX_ACK_HOURS = 48.0
MAX_SOUP_TRIAGE_HOURS = 72.0
SOUP_REVIEW_CADENCE_DAYS = 90
SOUP_INVENTORY_PATH = ROOT / "spec" / "soup-inventory.md"
KCENON_LOCK_PATH = ROOT / "runtime" / "adapters" / "kcenon.lock.json"
MONOCYPHER_DIR = ROOT / "compiler" / "prototype" / "third_party" / "monocypher"
MONOCYPHER_BASELINE_VERSION = "4.0.3"
TARGET_SOUP_COMPONENT = "kcenon/network_system"

GATEWAY_SOURCE_TEMPLATE = """#![safety_class(B)]
module cvd_gateway;

import salus.tls;
import salus.db;
import salus.audit;
import salus.crypto;

#[req("REQ-CVD-01")]
export fn runtime_fingerprint() -> str {{
    let net_be = tls::backend_name();
    let db_be = db::backend_name();
    let obs_be = audit::backend_name();
    let tag = f"cvd-patch={patch_tag}|net={{net_be}}|db={{db_be}}|obs={{obs_be}}";
    let b2 = crypto::blake2b_hex(tag);
    let s2 = crypto::sha256_hex(tag);
    f"{{tag}}|b2={{b2}}|s2={{s2}}"
}}

fn main() -> i32 {{
    io::println(runtime_fingerprint());
    0
}}
"""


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


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")


def validate_intake_sla(report: DefectReport) -> float:
    t_rep = datetime.fromisoformat(report.reported_utc.replace("Z", "+00:00"))
    t_ack = datetime.fromisoformat(report.acknowledged_utc.replace("Z", "+00:00"))
    hours = (t_ack - t_rep).total_seconds() / 3600.0
    if hours < 0 or hours > MAX_ACK_HOURS:
        raise ValueError(f"E_CVD_SLA: acknowledgement latency {hours:.2f}h outside 0..{MAX_ACK_HOURS}h")
    return round(hours, 4)


def validate_soup_triage_sla(reported_utc: str, triaged_utc: str) -> float:
    t_rep = datetime.fromisoformat(reported_utc.replace("Z", "+00:00"))
    t_tri = datetime.fromisoformat(triaged_utc.replace("Z", "+00:00"))
    hours = (t_tri - t_rep).total_seconds() / 3600.0
    if hours < 0 or hours > MAX_SOUP_TRIAGE_HOURS:
        raise ValueError(f"E_SOUP_TRIAGE_SLA: triage latency {hours:.2f}h outside 0..{MAX_SOUP_TRIAGE_HOURS}h")
    return round(hours, 4)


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


def _components_by_name(sbom: dict) -> dict[str, dict]:
    out: dict[str, dict] = {}
    for comp in sbom.get("components", []):
        name = comp.get("name")
        if name:
            out[name] = comp
    return out


def diff_sbom_components(before: dict, after: dict) -> dict:
    before_map = _components_by_name(before)
    after_map = _components_by_name(after)
    before_names = set(before_map)
    after_names = set(after_map)

    changed: dict[str, dict] = {}
    for name in sorted(before_names & after_names):
        b_ver = before_map[name].get("version")
        a_ver = after_map[name].get("version")
        b_hashes = before_map[name].get("hashes", [])
        a_hashes = after_map[name].get("hashes", [])
        if b_ver != a_ver or b_hashes != a_hashes:
            changed[name] = {
                "before_version": b_ver,
                "after_version": a_ver,
                "hashes_changed": b_hashes != a_hashes,
            }
    return {
        "changed": changed,
        "added": sorted(after_names - before_names),
        "removed": sorted(before_names - after_names),
    }


def diff_provenance(before: dict, after: dict, *, kcenon_before: dict | None = None, kcenon_after: dict | None = None) -> dict:
    result = {
        "source_digest_changed": before.get("source_digest") != after.get("source_digest"),
        "mir_digest_changed": before.get("mir_digest") != after.get("mir_digest"),
        "binary_digest_changed": before.get("binary_digest") != after.get("binary_digest"),
        "before_binary_digest": before.get("binary_digest"),
        "after_binary_digest": after.get("binary_digest"),
    }
    if kcenon_before is not None and kcenon_after is not None:
        result["kcenon_lock_digest_changed"] = (
            kcenon_before.get("kcenon_lock_digest") != kcenon_after.get("kcenon_lock_digest")
        )
        result["before_kcenon_lock_digest"] = kcenon_before.get("kcenon_lock_digest")
        result["after_kcenon_lock_digest"] = kcenon_after.get("kcenon_lock_digest")
    return result


def _expected_monocypher_concat_sha256() -> str:
    acc = bytearray()
    for fname in ("monocypher.c", "monocypher.h"):
        path = MONOCYPHER_DIR / fname
        if not path.is_file():
            raise FileNotFoundError(f"E_SOUP_VENDOR: missing {path}")
        acc.extend(fname.encode("utf-8"))
        acc.append(0)
        acc.extend(path.read_bytes())
        acc.append(0)
    return hashlib.sha256(bytes(acc)).hexdigest()


def _verify_real_soup_inventory_and_sbom(sbom_patched: dict, sbom_standalone: dict, fixed_commit: str) -> dict:
    inv_text = SOUP_INVENTORY_PATH.read_text(encoding="utf-8")
    for required in ("Monocypher", MONOCYPHER_BASELINE_VERSION, "OpenSSL", "SQLite", "kcenon"):
        if required not in inv_text:
            raise ValueError(f"E_SOUP_INVENTORY: {required!r} missing from spec/soup-inventory.md")

    patched_comps = _components_by_name(sbom_patched)
    standalone_comps = _components_by_name(sbom_standalone)

    if "rustls" in patched_comps or "rustls" in standalone_comps:
        raise ValueError("E_CVD_DRILL: dummy rustls component unexpectedly present in CycloneDX SBOM")

    for req_comp in ("monocypher", "openssl", "sqlite3", "libsalus_rt", TARGET_SOUP_COMPONENT):
        if req_comp not in patched_comps:
            raise ValueError(f"E_CVD_SBOM: missing real SOUP component {req_comp!r} in patched SBOM")
    for req_comp in ("monocypher", "openssl", "sqlite3", "libsalus_rt"):
        if req_comp not in standalone_comps:
            raise ValueError(f"E_CVD_SBOM: missing real SOUP component {req_comp!r} in standalone SBOM")

    mono_comp = patched_comps["monocypher"]
    if mono_comp.get("version") != MONOCYPHER_BASELINE_VERSION:
        raise ValueError(f"E_CVD_SBOM: unexpected monocypher version {mono_comp.get('version')!r}")
    mono_hashes = [h.get("content") for h in mono_comp.get("hashes", []) if h.get("alg") == "SHA-256"]
    expected_mono_sha = _expected_monocypher_concat_sha256()
    if mono_hashes != [expected_mono_sha]:
        raise ValueError("E_CVD_SBOM: monocypher SHA-256 digest mismatch against in-tree C sources")

    net_comp = patched_comps[TARGET_SOUP_COMPONENT]
    if net_comp.get("version") != fixed_commit:
        raise ValueError(f"E_CVD_SBOM: {TARGET_SOUP_COMPONENT} version {net_comp.get('version')!r} != {fixed_commit!r}")

    kcenon_repos = sorted(name for name in patched_comps if name.startswith("kcenon/"))
    if len(kcenon_repos) != 9:
        raise ValueError(f"E_CVD_SBOM: expected 9 kcenon repositories in SBOM, got {len(kcenon_repos)}")

    return {
        "monocypher_sha256": expected_mono_sha,
        "kcenon_repo_count": len(kcenon_repos),
        "verified_components": ["monocypher", "openssl", "sqlite3", "kcenon"],
    }


def _release_build(binary: Path, src: Path, out_bin: Path, cache_dir: Path) -> None:
    env = {**os.environ, "SALUS_CACHE_DIR": str(cache_dir)}
    res = subprocess.run(
        [str(binary), "build", "--release", "-o", str(out_bin), str(src)],
        env=env,
        text=True,
        capture_output=True,
        timeout=90,
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"salus build --release failed: {res.stderr.strip() or res.stdout.strip()}")


def run_simulated_drill(salus_path: Path | None = None) -> dict:
    started_mono = time.monotonic()
    reported_utc = _utc_now()
    binary = _resolve_salus_binary(salus_path)

    if not KCENON_LOCK_PATH.is_file():
        raise FileNotFoundError(f"E_KCENON_LOCK: missing {KCENON_LOCK_PATH}")
    lock_data = json.loads(KCENON_LOCK_PATH.read_text(encoding="utf-8"))
    net_lock = lock_data["repositories"]["network_system"]
    fixed_commit = str(net_lock["commit_sha"])
    vuln_commit = ("0" * 39 + "1") if fixed_commit != ("0" * 39 + "1") else ("f" * 39 + "0")

    acknowledged_utc = _utc_now()
    report = DefectReport(
        defect_id="CVD-DRILL-2026-001",
        component=TARGET_SOUP_COMPONENT,
        vulnerable_versions=(vuln_commit,),
        fixed_version=fixed_commit,
        severity="high",
        reported_utc=reported_utc,
        acknowledged_utc=acknowledged_utc,
        summary=(
            "Controlled SOUP remediation drill over in-tree Monocypher 4.0.3, host OpenSSL/SQLite, "
            "and kcenon/network_system lock bump + release binary rebuild"
        ),
    )
    ack_hours = validate_intake_sla(report)

    with tempfile.TemporaryDirectory(prefix="salus-cvd-drill-") as tmp:
        tmp_dir = Path(tmp)
        src_prepatch = tmp_dir / "gateway_prepatch.sal"
        src_patched = tmp_dir / "gateway_patched.sal"
        src_prepatch.write_text(GATEWAY_SOURCE_TEMPLATE.format(patch_tag="1.0.1-prepatch"), encoding="utf-8")
        src_patched.write_text(GATEWAY_SOURCE_TEMPLATE.format(patch_tag="1.0.2-patched"), encoding="utf-8")

        vuln_lock_data = json.loads(json.dumps(lock_data))
        vuln_lock_data["repositories"]["network_system"]["commit_sha"] = vuln_commit
        vuln_lock_data["repositories"]["network_system"]["tree_sha"] = "1" * 40
        vuln_lock_data["repositories"]["network_system"]["tree_sha256"] = hashlib.sha256(b"1" * 40).hexdigest()
        vuln_lock_path = tmp_dir / "kcenon.vuln.lock.json"
        vuln_lock_path.write_text(json.dumps(vuln_lock_data, indent=2), encoding="utf-8")

        build_prepatch = tmp_dir / "salus-gateway-1.0.1-prepatch"
        build_a = tmp_dir / "salus-gateway-1.0.2-a"
        build_b = tmp_dir / "salus-gateway-1.0.2-b"
        tampered = tmp_dir / "salus-gateway-1.0.2-tampered"

        _release_build(binary, src_prepatch, build_prepatch, tmp_dir / "cache-pre")
        _release_build(binary, src_patched, build_a, tmp_dir / "cache-a")
        _release_build(binary, src_patched, build_b, tmp_dir / "cache-b")

        run_patched = subprocess.run([str(build_a)], text=True, capture_output=True, timeout=30, check=False)
        if run_patched.returncode != 0:
            raise RuntimeError(f"patched gateway binary exited {run_patched.returncode}: {run_patched.stderr.strip()}")
        runtime_out = run_patched.stdout.strip()
        for needle in ("cvd-patch=1.0.2-patched", "net=", "db=", "obs=", "b2=", "s2="):
            if needle not in runtime_out:
                raise RuntimeError(f"E_CVD_RUNTIME: missing {needle!r} in patched runtime output: {runtime_out!r}")

        bin_bytes = build_b.read_bytes()
        if not bin_bytes:
            raise RuntimeError("E_CVD_BUILD: empty patched binary")
        tampered.write_bytes(bin_bytes[:-1] + bytes([bin_bytes[-1] ^ 0xFF]))

        sbom_prepatch = _run_salus_sbom(src_prepatch, kcenon_lock=vuln_lock_path, salus_path=binary)
        sbom_patched = _run_salus_sbom(src_patched, kcenon_lock=KCENON_LOCK_PATH, salus_path=binary)
        sbom_standalone = _run_salus_sbom(src_patched, salus_path=binary)

        soup_info = _verify_real_soup_inventory_and_sbom(sbom_patched, sbom_standalone, fixed_commit)
        sboms = {"1.0.1": sbom_prepatch, "1.0.2": sbom_patched}
        affected, unaffected = identify_affected_releases(sboms, report)
        sbom_diff = diff_sbom_components(sbom_prepatch, sbom_patched)

        triaged_utc = _utc_now()
        soup_triage_hours = validate_soup_triage_sla(reported_utc, triaged_utc)

        reproducible = build_a.read_bytes() == build_b.read_bytes()
        if not reproducible:
            raise RuntimeError("E_CVD_REPRO: patched --release builds were not bit-identical")

        prov_prepatch = _run_salus_provenance(build_prepatch, src_prepatch, salus_path=binary)
        prov_patched = _run_salus_provenance(build_a, src_patched, salus_path=binary)
        if prov_patched.get("host_release_comparison") != "match" or prov_patched.get("reproducible") is not True:
            raise RuntimeError(f"E_CVD_PROVENANCE: unexpected patched provenance {prov_patched}")

        prov_kcenon_pre = _run_salus_provenance(
            build_prepatch, src_prepatch, kcenon_lock=vuln_lock_path, salus_path=binary
        )
        prov_kcenon_patched = _run_salus_provenance(
            build_a, src_patched, kcenon_lock=KCENON_LOCK_PATH, salus_path=binary
        )
        provenance_diff = diff_provenance(
            prov_prepatch,
            prov_patched,
            kcenon_before=prov_kcenon_pre,
            kcenon_after=prov_kcenon_patched,
        )
        if not provenance_diff["binary_digest_changed"] or not provenance_diff.get("kcenon_lock_digest_changed"):
            raise RuntimeError(f"E_CVD_DIFF: expected provenance & lockfile digests to change: {provenance_diff}")

        integrity_ok = _check_deployment_integrity(build_b, prov_patched, salus_path=binary)
        integrity_prepatch = _check_deployment_integrity(build_prepatch, prov_patched, salus_path=binary)
        integrity_tampered = _check_deployment_integrity(tampered, prov_patched, salus_path=binary)

    bus = net_audit_policy.SeparatedTelemetryBus()
    bus.security.append("kcenon", "CVD_INTAKE_ACK", report.defect_id)
    bus.security.append("kcenon", "CVD_SBOM_IMPACT_IDENTIFIED", ",".join(affected))
    bus.security.append("kcenon", "CVD_SOUP_ADVISORY_TRIAGED", f"{TARGET_SOUP_COMPONENT}@{fixed_commit[:12]}")
    bus.security.append("kcenon", "CVD_PATCH_VERIFIED", prov_patched["binary_digest"])

    elapsed_seconds = round(time.monotonic() - started_mono, 3)
    return {
        "status": "pass",
        "defect_id": report.defect_id,
        "component": report.component,
        "vulnerable_version": vuln_commit,
        "fixed_version": fixed_commit,
        "severity": report.severity,
        "reported_utc": reported_utc,
        "acknowledged_utc": acknowledged_utc,
        "triaged_utc": triaged_utc,
        "ack_hours": ack_hours,
        "elapsed_seconds": elapsed_seconds,
        "affected_releases": affected,
        "unaffected_releases": unaffected,
        "fixed_release": "1.0.2",
        "reproducible": reproducible,
        "patched_sha256": prov_patched["binary_digest"],
        "integrity_ok": integrity_ok,
        "integrity_prepatch": integrity_prepatch,
        "integrity_tampered": integrity_tampered,
        "sbom_components": sorted(_components_by_name(sbom_patched)),
        "sbom_diff": sbom_diff,
        "provenance_diff": provenance_diff,
        "runtime_output": runtime_out,
        "audit_chain_valid": bus.security.verify_integrity(),
        "audit_events": len(bus.security.records),
        "runtime_soup_drill": {
            "defect_id": report.defect_id,
            "linked_component": "monocypher",
            "baseline_version": MONOCYPHER_BASELINE_VERSION,
            "monocypher_sha256": soup_info["monocypher_sha256"],
            "kcenon_repo_count": soup_info["kcenon_repo_count"],
            "verified_components": soup_info["verified_components"],
            "ack_hours": ack_hours,
            "soup_triage_hours": soup_triage_hours,
            "review_cadence_days": SOUP_REVIEW_CADENCE_DAYS,
            "affected_releases": affected,
            "unaffected_releases": unaffected,
        },
        "public_policy": "SECURITY.md",
        "internal_record": "docs/prereg/g4-decision-package.md",
        "completed_utc": _utc_now(),
    }


def main() -> int:
    result = run_simulated_drill()
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
