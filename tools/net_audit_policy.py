#!/usr/bin/env python3
"""Stage 5-C reference verification modules for #44 (TLS/mTLS/timeout), #48 (audit channels), #104 (plaintext/PHI)."""

from dataclasses import dataclass, field
import hashlib
import hmac
import json
import re
import secrets
import ssl
from typing import Optional

# --- #44: std.net TLS 1.3 (1.2 allowed) / mTLS / mandatory timeout (CL-09) ---

ALLOWED_TLS_VERSIONS = {"TLSv1.3", "TLSv1.2"}
FORBIDDEN_TLS_VERSIONS = {"SSLv3", "TLSv1.0", "TLSv1.1"}
RC_TOKEN_RE = re.compile(r"^RC-[A-Z0-9-]+\Z")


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
    allow_no_mtls_rc: Optional[str] = None


def validate_net_config(cfg: TlsConfig) -> list[str]:
    errs: list[str] = []
    if cfg.connect_timeout_ms <= 0 or cfg.read_timeout_ms <= 0:
        errs.append("E_NET_TIMEOUT: network connections must set positive connect/read timeouts (CL-09)")
    if cfg.allow_plaintext_rc is not None:
        if not RC_TOKEN_RE.match(cfg.allow_plaintext_rc):
            errs.append("E_PLAINTEXT_RC: plaintext exception requires valid risk control ID `RC-...` (CL-49)")
        if cfg.carries_phi and (not isinstance(cfg.phi_plaintext_policy, str) or not cfg.phi_plaintext_policy.strip()):
            errs.append("E_PHI_PLAINTEXT: PHI over plaintext requires explicit phi_plaintext_policy declaration")
        return errs
    if cfg.min_version in FORBIDDEN_TLS_VERSIONS or cfg.min_version not in ALLOWED_TLS_VERSIONS:
        errs.append(f"E_TLS_VERSION: unsupported or insecure TLS version '{cfg.min_version}' (only TLSv1.3 / TLSv1.2)")
    if not cfg.require_mtls and not (isinstance(cfg.allow_no_mtls_rc, str) and RC_TOKEN_RE.match(cfg.allow_no_mtls_rc)):
        errs.append("E_TLS_MTLS: mutual TLS (require_mtls=True) is mandatory unless waived by valid RC-... token")
    if not cfg.soup_library or not cfg.soup_library.strip():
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

_PHI_OR_SECRET_RE = re.compile(
    r"(PHI:|RRN:|PID-5\||PatientName=|\b\d{6}-[1-4]\d{6}\b|-----BEGIN |Bearer )",
    re.IGNORECASE,
)


@dataclass
class HashChainedChannel:
    name: str
    records: list[dict] = field(default_factory=list)
    last_hash: str = "0" * 64
    _hmac_key: bytes = field(default_factory=lambda: secrets.token_bytes(32), repr=False)
    _expected_seq: int = field(default=0, repr=False)
    _head_hash: str = field(default="0" * 64, repr=False)

    def append(self, actor: str, action: str, target_id: str, raw_phi: Optional[str] = None) -> dict:
        if raw_phi is not None:
            raise ValueError(f"E_PHI_CHANNEL: channel '{self.name}' refuses raw PHI payloads")
        for label, val in (("actor", actor), ("action", action), ("target_id", target_id)):
            if not isinstance(val, str) or not val.strip():
                raise ValueError(f"E_AUDIT_FIELD: empty {label} rejected on channel '{self.name}'")
            if "\r" in val or "\n" in val or "\x00" in val:
                raise ValueError(f"E_AUDIT_INJECT: control character in {label} rejected on channel '{self.name}'")
            if _PHI_OR_SECRET_RE.search(val):
                raise ValueError(f"E_PHI_CHANNEL: channel '{self.name}' refuses PHI/secret pattern in {label}")
        self._expected_seq += 1
        entry = {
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
            prev = rec["hash"]
        return prev == self._head_hash


class SeparatedTelemetryBus:
    def __init__(self) -> None:
        self.audit = HashChainedChannel("audit")
        self.security = HashChainedChannel("security")
        self.diag: list[dict] = []
        self.ops_log: list[str] = []


# --- #104: Static checker for plaintext network exceptions and PHI-over-plaintext ---

PLAIN_CALL_RE = re.compile(r"\b(?:net\s*::\s*)?connect_plaintext\s*\(")
ALLOW_PLAIN_ATTR_RE = re.compile(r'^\s*#\[\s*allow_plaintext\s*\(\s*rc\s*=\s*"(RC-[A-Z0-9-]+)"\s*\)\s*\]\s*$')
PHI_POLICY_ATTR_RE = re.compile(r'^\s*#\[\s*phi_plaintext_policy\s*\(\s*"([^"\s][^"]*)"\s*\)\s*\]\s*$')
PHI_ARG_RE = re.compile(r"\bPhi\s*<|\bPhi\s*::|\bphi_[A-Za-z0-9_]*")


def _strip_comments_preserve_lines(source: str) -> str:
    out: list[str] = []
    i = 0
    n = len(source)
    in_str = False
    escape = False
    in_line_comment = False
    block_depth = 0
    while i < n:
        ch = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
                out.append("\n")
            i += 1
            continue
        if block_depth > 0:
            if ch == "/" and nxt == "*":
                block_depth += 1
                i += 2
                continue
            if ch == "*" and nxt == "/":
                block_depth -= 1
                i += 2
                continue
            if ch == "\n":
                out.append("\n")
            i += 1
            continue
        if in_str:
            out.append(ch)
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            block_depth = 1
            i += 2
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _extract_call_args_window(lines: list[str], start_idx: int) -> str:
    depth = 0
    seen_open = False
    chunks: list[str] = []
    for j in range(start_idx, len(lines)):
        line = lines[j]
        chunks.append(line)
        for ch in line:
            if ch == "(":
                depth += 1
                seen_open = True
            elif ch == ")":
                depth -= 1
                if seen_open and depth <= 0:
                    return "\n".join(chunks)
    return "\n".join(chunks)


def _find_preceding_attrs(lines: list[str], call_idx: int) -> tuple[bool, bool]:
    has_allow = False
    has_policy = False
    fn_idx = call_idx
    for k in range(call_idx - 1, -1, -1):
        stripped = lines[k].strip()
        if not stripped:
            continue
        if stripped.startswith("#["):
            if ALLOW_PLAIN_ATTR_RE.match(lines[k]):
                has_allow = True
            if PHI_POLICY_ATTR_RE.match(lines[k]):
                has_policy = True
            continue
        if re.match(r"^(?:pub\s+)?fn\b", stripped):
            fn_idx = k
            break
        break
    if fn_idx < call_idx:
        for k in range(fn_idx - 1, -1, -1):
            stripped = lines[k].strip()
            if not stripped:
                continue
            if stripped.startswith("#["):
                if ALLOW_PLAIN_ATTR_RE.match(lines[k]):
                    has_allow = True
                if PHI_POLICY_ATTR_RE.match(lines[k]):
                    has_policy = True
                continue
            break
    return has_allow, has_policy


def check_plaintext_source(source: str) -> list[str]:
    errs: list[str] = []
    clean = _strip_comments_preserve_lines(source)
    lines = clean.splitlines()
    for idx, line in enumerate(lines, start=1):
        if PLAIN_CALL_RE.search(line):
            has_allow, has_policy = _find_preceding_attrs(lines, idx - 1)
            if not has_allow:
                errs.append(f"line {idx}: [E_PROFILE] plaintext network call missing #[allow_plaintext(rc = \"RC-...\")]")
            call_text = _extract_call_args_window(lines, idx - 1)
            if PHI_ARG_RE.search(call_text) and not has_policy:
                errs.append(f"line {idx}: [E_PHI] PHI transmitted over plaintext without #[phi_plaintext_policy(\"...\")]")
    return errs
