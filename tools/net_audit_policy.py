#!/usr/bin/env python3
"""Stage 5-C reference verification modules for #44 (TLS/mTLS/timeout), #48 (audit channels), #104 (plaintext/PHI)."""

from dataclasses import dataclass, field
import hashlib
import json
import re
import ssl
from typing import Optional

# --- #44: std.net TLS 1.3 (1.2 allowed) / mTLS / mandatory timeout (CL-09) ---

ALLOWED_TLS_VERSIONS = {"TLSv1.3", "TLSv1.2"}
FORBIDDEN_TLS_VERSIONS = {"SSLv3", "TLSv1.0", "TLSv1.1"}


@dataclass(frozen=True)
class TlsConfig:
    min_version: str = "TLSv1.3"
    require_mtls: bool = True
    connect_timeout_ms: int = 5000
    read_timeout_ms: int = 10000
    soup_library: str = "rustls-0.23"
    allow_plaintext_rc: Optional[str] = None
    carries_phi: bool = False
    phi_plaintext_policy: Optional[str] = None


def validate_net_config(cfg: TlsConfig) -> list[str]:
    errs: list[str] = []
    if cfg.connect_timeout_ms <= 0 or cfg.read_timeout_ms <= 0:
        errs.append("E_NET_TIMEOUT: network connections must set positive connect/read timeouts (CL-09)")
    if cfg.allow_plaintext_rc is not None:
        if not re.match(r"^RC-[A-Z0-9-]+$", cfg.allow_plaintext_rc):
            errs.append("E_PLAINTEXT_RC: plaintext exception requires valid risk control ID `RC-...` (CL-49)")
        if cfg.carries_phi and not cfg.phi_plaintext_policy:
            errs.append("E_PHI_PLAINTEXT: PHI over plaintext requires explicit phi_plaintext_policy declaration")
        return errs
    if cfg.min_version in FORBIDDEN_TLS_VERSIONS or cfg.min_version not in ALLOWED_TLS_VERSIONS:
        errs.append(f"E_TLS_VERSION: unsupported or insecure TLS version '{cfg.min_version}' (only TLSv1.3 / TLSv1.2)")
    if not cfg.soup_library:
        errs.append("E_TLS_SOUP: external TLS library identifier must be declared for SOUP tracking")
    return errs


def tls_soup_inventory(cfg: TlsConfig) -> dict:
    """Return external TLS library version and update-review metadata for #44 SOUP tracking."""
    return {
        "declared_soup": cfg.soup_library,
        "host_ssl_version": ssl.OPENSSL_VERSION,
        "min_tls_version": cfg.min_version,
        "require_mtls": cfg.require_mtls,
        "review_cadence_days": 90,
        "security_advisory_sla_hours": 72,
    }


def verify_tls_handshake_policy(
    cert_valid: bool,
    handshake_ms: int,
    cfg: TlsConfig,
) -> tuple[str, str]:
    """Distinguish valid TLS connection, certificate auth failure, and timeout (#44)."""
    errs = validate_net_config(cfg)
    if errs:
        return "config_error", errs[0]
    if handshake_ms > cfg.connect_timeout_ms:
        return "timeout", f"E_NET_TIMEOUT: TLS handshake exceeded {cfg.connect_timeout_ms} ms"
    if not cert_valid:
        return "auth_failed", "E_TLS_CERT: peer certificate verification failed"
    return "connected", "ok"


# --- #48: Separated Audit, Security, Diagnostic, and Operational Log Channels ---

@dataclass
class HashChainedChannel:
    name: str
    records: list[dict] = field(default_factory=list)
    last_hash: str = "0" * 64

    def append(self, actor: str, action: str, target_id: str, raw_phi: Optional[str] = None) -> dict:
        if raw_phi is not None:
            raise ValueError(f"E_PHI_CHANNEL: channel '{self.name}' refuses raw PHI payloads")
        entry = {
            "seq": len(self.records) + 1,
            "channel": self.name,
            "actor": actor,
            "action": action,
            "target_id": target_id,
            "prev_hash": self.last_hash,
        }
        canonical = json.dumps(entry, sort_keys=True, separators=(",", ":")).encode("utf-8")
        digest = hashlib.sha256(canonical).hexdigest()
        entry["hash"] = digest
        self.last_hash = digest
        self.records.append(entry)
        return entry

    def verify_integrity(self) -> bool:
        prev = "0" * 64
        for idx, rec in enumerate(self.records, start=1):
            if rec["seq"] != idx or rec["prev_hash"] != prev:
                return False
            check = {k: v for k, v in rec.items() if k != "hash"}
            canonical = json.dumps(check, sort_keys=True, separators=(",", ":")).encode("utf-8")
            if hashlib.sha256(canonical).hexdigest() != rec["hash"]:
                return False
            prev = rec["hash"]
        return True


class SeparatedTelemetryBus:
    def __init__(self) -> None:
        self.audit = HashChainedChannel("audit")
        self.security = HashChainedChannel("security")
        self.diag: list[dict] = []
        self.ops_log: list[str] = []


# --- #104: Static checker for plaintext network exceptions and PHI-over-plaintext ---

PLAIN_CALL_RE = re.compile(r"\bnet::connect_plaintext\s*\(")
ALLOW_PLAIN_ATTR_RE = re.compile(r'#\[allow_plaintext\(rc\s*=\s*"(RC-[A-Z0-9-]+)"\)\]')
PHI_POLICY_ATTR_RE = re.compile(r'#\[phi_plaintext_policy\("([^"]+)"\)\]')
PHI_ARG_RE = re.compile(r"\bPhi<|\bphi_")


def check_plaintext_source(source: str) -> list[str]:
    errs: list[str] = []
    lines = source.splitlines()
    for idx, line in enumerate(lines, start=1):
        if PLAIN_CALL_RE.search(line):
            window = "\n".join(lines[max(0, idx - 5):idx])
            if not ALLOW_PLAIN_ATTR_RE.search(window):
                errs.append(f"line {idx}: [E_PROFILE] plaintext network call missing #[allow_plaintext(rc = \"RC-...\")]")
            if PHI_ARG_RE.search(line) and not PHI_POLICY_ATTR_RE.search(window):
                errs.append(f"line {idx}: [E_PHI] PHI transmitted over plaintext without #[phi_plaintext_policy(\"...\")]")
    return errs
