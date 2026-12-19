#!/usr/bin/env python3
"""Stage 7-B: #66 (reproducible build provenance), #67 (CycloneDX SBOM + SOUP support/EOL),
#69 (sealed diagnostics consent/encryption/retention), #70 (runtime integrity self-check)."""

from dataclasses import dataclass
import hashlib
import hmac
import json
import os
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


def _cyclonedx_license_entry(license_str: str) -> dict:
    """Return CycloneDX 1.5 license entry using 'expression' for compound SPDX strings."""
    if any(op in license_str for op in (" WITH ", " OR ", " AND ")):
        return {"expression": license_str}
    return {"license": {"id": license_str}}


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
                "licenses": [_cyclonedx_license_entry(c.license)],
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

def _derive_sealed_subkeys(key: bytes) -> tuple[bytes, bytes]:
    enc_key = hmac.new(key, b"salus-sealed-v2:enc", hashlib.sha256).digest()
    mac_key = hmac.new(key, b"salus-sealed-v2:mac", hashlib.sha256).digest()
    return enc_key, mac_key


def _ctr_xor_keystream(enc_key: bytes, nonce: bytes, data: bytes) -> bytes:
    out = bytearray(len(data))
    off = 0
    counter = 0
    while off < len(data):
        block = hmac.new(enc_key, nonce + counter.to_bytes(4, "big"), hashlib.sha256).digest()
        take = min(len(block), len(data) - off)
        for i in range(take):
            out[off + i] = data[off + i] ^ block[i]
        off += take
        counter += 1
    return bytes(out)


def _canonical_sealed_aad(retention_days: int, created_day: int, expires_day: int, nonce_hex: str) -> bytes:
    obj = {
        "schema": "salus-sealed-diag-v2",
        "retention_days": retention_days,
        "created_day": created_day,
        "expires_day": expires_day,
        "nonce_hex": nonce_hex,
    }
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode("utf-8")


def create_sealed_diagnostic(
    payload: bytes,
    user_consent: bool,
    key: bytes,
    retention_days: int,
    created_day: int,
) -> dict:
    if not user_consent:
        raise PermissionError("E_SEALED_CONSENT: explicit operator consent is required for sealed diagnostic capture")
    if isinstance(retention_days, bool) or not isinstance(retention_days, int) or retention_days <= 0 or retention_days > 90:
        raise ValueError("E_SEALED_TTL: retention_days must be within 1..=90")
    if isinstance(created_day, bool) or not isinstance(created_day, int) or created_day < 0:
        raise ValueError("E_SEALED_TTL: created_day must be a non-negative integer")
    nonce = os.urandom(16)
    nonce_hex = nonce.hex()
    expires_day = created_day + retention_days
    enc_key, mac_key = _derive_sealed_subkeys(key)
    ciphertext = _ctr_xor_keystream(enc_key, nonce, payload)
    aad = _canonical_sealed_aad(retention_days, created_day, expires_day, nonce_hex)
    tag = hmac.new(mac_key, aad + b"\x00" + ciphertext, hashlib.sha256).hexdigest()
    return {
        "schema": "salus-sealed-diag-v2",
        "nonce_hex": nonce_hex,
        "ciphertext_hex": ciphertext.hex(),
        "mac_sha256": tag,
        "retention_days": retention_days,
        "created_day": created_day,
        "expires_day": expires_day,
    }


def open_sealed_diagnostic(envelope: dict, key: bytes, current_day: int) -> bytes:
    if envelope.get("schema") != "salus-sealed-diag-v2":
        raise ValueError("E_SEALED_TAMPER: unsupported or missing sealed diagnostic schema")
    try:
        nonce_hex = envelope["nonce_hex"]
        nonce = bytes.fromhex(nonce_hex)
        ciphertext = bytes.fromhex(envelope["ciphertext_hex"])
        retention_days = envelope["retention_days"]
        created_day = envelope["created_day"]
        expires_day = envelope["expires_day"]
        provided_mac = envelope["mac_sha256"]
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError("E_SEALED_TAMPER: malformed sealed diagnostic envelope") from exc
    if (
        len(nonce) != 16
        or any(isinstance(v, bool) or not isinstance(v, int) for v in (retention_days, created_day, expires_day, current_day))
        or retention_days <= 0
        or retention_days > 90
        or expires_day != created_day + retention_days
    ):
        raise ValueError("E_SEALED_TAMPER: invalid authenticated retention metadata")
    enc_key, mac_key = _derive_sealed_subkeys(key)
    aad = _canonical_sealed_aad(retention_days, created_day, expires_day, nonce_hex)
    expected_mac = hmac.new(mac_key, aad + b"\x00" + ciphertext, hashlib.sha256).hexdigest()
    if not isinstance(provided_mac, str) or not hmac.compare_digest(expected_mac, provided_mac):
        raise ValueError("E_SEALED_TAMPER: sealed diagnostic authentication tag mismatch")
    if current_day > expires_day:
        raise PermissionError("E_SEALED_EXPIRED: sealed diagnostic retention window expired; must be purged")
    return _ctr_xor_keystream(enc_key, nonce, ciphertext)


# --- #70: Deployment integrity self-check (fail-closed halt/quarantine on mismatch) ---

def check_deployment_integrity(binary_path: Path, expected_sha256: str) -> str:
    actual = sha256_bytes(binary_path.read_bytes())
    if actual != expected_sha256:
        return "HALT_AND_QUARANTINE"
    return "OK"
