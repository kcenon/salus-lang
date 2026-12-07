#!/usr/bin/env python3
"""Stage 7-B: #66 (reproducible build provenance), #67 (CycloneDX SBOM + SOUP support/EOL),
#69 (sealed diagnostics consent/encryption/retention), #70 (runtime integrity self-check)."""

from dataclasses import dataclass
import hashlib
import hmac
import json
from pathlib import Path
from typing import Optional


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


# --- #66: Reproducible build provenance (SLSA-style normalized record) ---

def generate_provenance(
    artifact_path: Path,
    source_commit: str,
    toolchain: str,
    source_date_epoch: int,
    profile: str = "release",
) -> dict:
    digest = sha256_bytes(artifact_path.read_bytes())
    return {
        "schema": "salus-provenance-v1",
        "profile": profile,
        "artifact": artifact_path.name,
        "sha256": digest,
        "source_commit": source_commit,
        "toolchain": toolchain,
        "source_date_epoch": source_date_epoch,
    }


def verify_reproducible(build_a: Path, build_b: Path) -> bool:
    return sha256_bytes(build_a.read_bytes()) == sha256_bytes(build_b.read_bytes())


# --- #67: CycloneDX SBOM with FDA §524B SOUP support status & EOL date ---

@dataclass(frozen=True)
class SoupComponent:
    name: str
    version: str
    license: str
    support_status: str  # "supported" | "eol"
    eol_date: str        # ISO-8601 YYYY-MM-DD
    sha256: str


def generate_sbom(product_name: str, product_version: str, components: list[SoupComponent]) -> dict:
    for c in components:
        if not c.support_status or not c.eol_date:
            raise ValueError(f"E_SBOM_SOUP: component '{c.name}' missing support_status or eol_date")
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "metadata": {"component": {"name": product_name, "version": product_version}},
        "components": [
            {
                "name": c.name,
                "version": c.version,
                "licenses": [{"license": {"id": c.license}}],
                "hashes": [{"alg": "SHA-256", "content": c.sha256}],
                "properties": [
                    {"name": "salus:support_status", "value": c.support_status},
                    {"name": "salus:eol_date", "value": c.eol_date},
                ],
            }
            for c in components
        ],
    }


# --- #69: Sealed diagnostics & input capture (consent + authenticated sealing + retention TTL) ---

def create_sealed_diagnostic(
    payload: bytes,
    user_consent: bool,
    key: bytes,
    retention_days: int,
    created_day: int,
) -> dict:
    if not user_consent:
        raise PermissionError("E_SEALED_CONSENT: explicit operator consent is required for sealed diagnostic capture")
    if retention_days <= 0 or retention_days > 90:
        raise ValueError("E_SEALED_TTL: retention_days must be within 1..=90")
    tag = hmac.new(key, payload, hashlib.sha256).hexdigest()
    # Stream-mask payload with key-derived pad for sealed storage representation
    pad = hashlib.sha256(key + b"salus-sealed-v1").digest()
    sealed = bytes(b ^ pad[i % len(pad)] for i, b in enumerate(payload))
    return {
        "schema": "salus-sealed-diag-v1",
        "ciphertext_hex": sealed.hex(),
        "mac_sha256": tag,
        "expires_day": created_day + retention_days,
    }


def open_sealed_diagnostic(envelope: dict, key: bytes, current_day: int) -> bytes:
    if current_day > envelope["expires_day"]:
        raise PermissionError("E_SEALED_EXPIRED: sealed diagnostic retention window expired; must be purged")
    pad = hashlib.sha256(key + b"salus-sealed-v1").digest()
    raw = bytes.fromhex(envelope["ciphertext_hex"])
    plain = bytes(b ^ pad[i % len(pad)] for i, b in enumerate(raw))
    expected_mac = hmac.new(key, plain, hashlib.sha256).hexdigest()
    if not hmac.compare_digest(expected_mac, envelope["mac_sha256"]):
        raise ValueError("E_SEALED_TAMPER: sealed diagnostic authentication tag mismatch")
    return plain


# --- #70: Deployment integrity self-check (fail-closed halt/quarantine on mismatch) ---

def check_deployment_integrity(binary_path: Path, expected_sha256: str) -> str:
    actual = sha256_bytes(binary_path.read_bytes())
    if actual != expected_sha256:
        return "HALT_AND_QUARANTINE"
    return "OK"
