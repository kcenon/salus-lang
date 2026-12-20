#!/usr/bin/env python3
"""Minimal stdlib-only tamper-evident audit chain for operational drill tools."""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import hmac
import json
import re
import secrets
from typing import Any

_PHI_OR_SECRET_RE = re.compile(
    r"(PHI:|RRN:|PID-5\||PatientName=|patient_name=|\b\d{6}-?[1-4]\d{6}\b|-----BEGIN |Bearer )",
    re.IGNORECASE,
)


@dataclass
class SecurityAuditChain:
    """Append-only SHA-256 + HMAC-SHA256 hash chain that refuses PHI/secrets and delimiters."""

    name: str = "security"
    records: list[dict[str, Any]] = field(default_factory=list)
    last_hash: str = "0" * 64
    _hmac_key: bytes = field(default_factory=lambda: secrets.token_bytes(32), repr=False)
    _expected_seq: int = field(default=0, repr=False)
    _head_hash: str = field(default="0" * 64, repr=False)

    def append(self, actor: str, action: str, target_id: str, raw_phi: str | None = None) -> dict[str, Any]:
        if raw_phi is not None:
            raise ValueError(f"E_PHI_CHANNEL: channel '{self.name}' refuses raw PHI payloads")
        for label, val in (("actor", actor), ("action", action), ("target_id", target_id)):
            if not isinstance(val, str) or not val.strip():
                raise ValueError(f"E_AUDIT_FIELD: empty {label} rejected on channel '{self.name}'")
            if "\r" in val or "\n" in val or "|" in val or "\x00" in val:
                raise ValueError(f"E_AUDIT_INJECT: control/delimiter char in {label} rejected on '{self.name}'")
            if _PHI_OR_SECRET_RE.search(val):
                raise ValueError(f"E_PHI_CHANNEL: channel '{self.name}' refuses PHI/secret pattern in {label}")
        self._expected_seq += 1
        entry: dict[str, Any] = {
            "seq": self._expected_seq,
            "channel": self.name,
            "actor": actor,
            "action": action,
            "target_id": target_id,
            "prev_hash": self.last_hash,
        }
        canonical = json.dumps(entry, sort_keys=True, separators=(",", ":")).encode("utf-8")
        digest = hashlib.sha256(canonical).hexdigest()
        mac = hmac.new(self._hmac_key, canonical, hashlib.sha256).hexdigest()
        entry["hash"] = digest
        entry["mac"] = mac
        self.last_hash = digest
        self._head_hash = digest
        self.records.append(entry)
        return entry

    def verify_integrity(self) -> bool:
        if len(self.records) != self._expected_seq:
            return False
        prev = "0" * 64
        for idx, rec in enumerate(self.records, start=1):
            if rec.get("seq") != idx or rec.get("prev_hash") != prev:
                return False
            check = {k: v for k, v in rec.items() if k not in ("hash", "mac")}
            canonical = json.dumps(check, sort_keys=True, separators=(",", ":")).encode("utf-8")
            expected_hash = hashlib.sha256(canonical).hexdigest()
            if expected_hash != rec.get("hash"):
                return False
            expected_mac = hmac.new(self._hmac_key, canonical, hashlib.sha256).hexdigest()
            if not hmac.compare_digest(str(rec.get("mac", "")), expected_mac):
                return False
            prev = str(rec["hash"])
        return prev == self._head_hash
