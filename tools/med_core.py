#!/usr/bin/env python3
"""Stage 5-D reference modules for med.units (#30), med.phi (#46), med.coding (#47),
med.alert (#49), med.ops (#52), and patient matching config workflow (#53)."""

from dataclasses import dataclass, field
from decimal import Decimal
import hashlib
import hmac
import json
import re
import secrets
import time
from typing import Any, Optional

# --- #30: med.units clinical input/display policy (HZ-P0-14, CL-23) ---

FORBIDDEN_UNITS = {"cc", "U", "IU", "u", "iu", "QD", "QOD"}
FORBIDDEN_UNITS_LOWER = {u.lower() for u in FORBIDDEN_UNITS}
UNIT_INPUT_RE = re.compile(r"^\s*([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*([A-Za-z0-9/\[\]%._()-]+)?\s*$")


def _validate_unit_tokens(unit: str) -> None:
    if not isinstance(unit, str) or not unit.strip():
        raise ValueError("E_UNIT_MISSING: unit is mandatory")
    for raw_tok in re.split(r"[/\*.\s()]+", unit.strip()):
        if not raw_tok:
            continue
        tok = re.sub(r"\d+$", "", raw_tok).lower()
        if raw_tok.lower() in FORBIDDEN_UNITS_LOWER or tok in FORBIDDEN_UNITS_LOWER:
            raise ValueError(f"E_UNIT_FORBIDDEN: ISMP forbidden abbreviation '{unit}'")


def parse_clinical_quantity(raw: str) -> tuple[Decimal, str]:
    if not isinstance(raw, str):
        raise ValueError("E_UNIT_INPUT: clinical quantity must be a string")
    m = UNIT_INPUT_RE.match(raw)
    if not m:
        raise ValueError(f"E_UNIT_INPUT: malformed clinical quantity '{raw}'")
    num_s, unit = m.group(1), m.group(2)
    if not unit:
        raise ValueError(f"E_UNIT_MISSING: unit is mandatory for clinical input '{raw}' (CL-23)")
    _validate_unit_tokens(unit)
    if num_s.startswith(".") or num_s.startswith("+.") or num_s.startswith("-."):
        raise ValueError(f"E_UNIT_LEADING_ZERO: missing leading zero before decimal point in '{raw}' (CL-23)")
    if num_s.startswith("-"):
        raise ValueError(f"E_UNIT_NEGATIVE: negative clinical quantity is forbidden in '{raw}'")
    unsigned = num_s.lstrip("+-")
    if "." in unsigned:
        int_part, frac_part = unsigned.split(".", 1)
        if len(int_part) > 1 and int_part.startswith("0"):
            raise ValueError(f"E_UNIT_LEADING_ZERO: extraneous leading zero in '{raw}'")
        if frac_part.endswith("0"):
            raise ValueError(f"E_UNIT_TRAILING_ZERO: trailing zero after decimal point in '{raw}' (CL-23)")
    else:
        if len(unsigned) > 1 and unsigned.startswith("0"):
            raise ValueError(f"E_UNIT_LEADING_ZERO: extraneous leading zero in '{raw}'")
    val = Decimal(num_s)
    if not val.is_finite():
        raise ValueError(f"E_UNIT_NONFINITE: non-finite clinical quantity '{raw}'")
    if val < 0:
        raise ValueError(f"E_UNIT_NEGATIVE: negative clinical quantity is forbidden in '{raw}'")
    return val, unit


def format_clinical_quantity(value: Decimal, unit: str) -> str:
    if not isinstance(value, Decimal) or not value.is_finite():
        raise ValueError(f"E_UNIT_NONFINITE: cannot format non-finite value '{value}'")
    if value < 0:
        raise ValueError(f"E_UNIT_NEGATIVE: cannot format negative clinical quantity '{value}'")
    _validate_unit_tokens(unit)
    norm = format(value.normalize(), "f")
    if "." in norm:
        norm = norm.rstrip("0").rstrip(".")
    return f"{norm} {unit}"


# --- #46: med.phi Phi<T> propagation and audited reveal (CL-04, CL-10) ---

class Phi:
    def __init__(self, value: str) -> None:
        self._value = value
        self._hmac_key = secrets.token_bytes(32)
        self._internal_audit: list[dict] = []
        self._last_hash = "0" * 64
        self._expected_seq = 0

    def __str__(self) -> str:
        raise PermissionError("E_PHI: implicit string conversion of Phi<T> is forbidden (CL-04)")

    def __repr__(self) -> str:
        return "Phi(<redacted>)"

    def audit_records(self) -> tuple[dict, ...]:
        return tuple(dict(rec) for rec in self._internal_audit)

    def verify_audit_integrity(self) -> bool:
        if len(self._internal_audit) != self._expected_seq:
            return False
        prev = "0" * 64
        for idx, rec in enumerate(self._internal_audit, start=1):
            if rec.get("seq") != idx or rec.get("prev_hash") != prev:
                return False
            check = {k: v for k, v in rec.items() if k not in ("hash", "mac")}
            canonical = json.dumps(check, sort_keys=True, separators=(",", ":")).encode("utf-8")
            expected_hash = hashlib.sha256(canonical).hexdigest()
            if rec.get("hash") != expected_hash:
                return False
            expected_mac = hmac.new(self._hmac_key, canonical, hashlib.sha256).hexdigest()
            if not hmac.compare_digest(str(rec.get("mac", "")), expected_mac):
                return False
            prev = expected_hash
        return prev == self._last_hash

    def reveal(self, actor: str, reason: str, audit_log: Optional[list[dict]] = None) -> str:
        if not isinstance(actor, str) or not isinstance(reason, str):
            raise ValueError("E_PHI_REVEAL: actor and clinical reason must be strings")
        actor_clean = actor.strip()
        reason_clean = reason.strip()
        if not actor_clean or not reason_clean:
            raise ValueError("E_PHI_REVEAL: actor and clinical reason are required to reveal Phi<T>")
        self._expected_seq += 1
        base = {
            "seq": self._expected_seq,
            "event": "PHI_REVEAL",
            "actor": actor_clean,
            "reason": reason_clean,
            "monotonic_ns": time.monotonic_ns(),
            "prev_hash": self._last_hash,
        }
        canonical = json.dumps(base, sort_keys=True, separators=(",", ":")).encode("utf-8")
        digest = hashlib.sha256(canonical).hexdigest()
        mac = hmac.new(self._hmac_key, canonical, hashlib.sha256).hexdigest()
        rec = {**base, "hash": digest, "mac": mac}
        self._last_hash = digest
        self._internal_audit.append(rec)
        if audit_log is not None:
            audit_log.append(
                {
                    "event": "PHI_REVEAL",
                    "actor": actor_clean,
                    "reason": reason_clean,
                    "seq": rec["seq"],
                    "hash": digest,
                    "mac": mac,
                }
            )
        return self._value


# --- #47: med.coding LOINC / SNOMED CT / KCD versioned compatibility ---

@dataclass(frozen=True)
class MedicalCode:
    system: str
    version: str
    code: str

    def __post_init__(self) -> None:
        if self.system == "LOINC":
            parts = self.code.split("-")
            if len(parts) != 2 or not parts[0].isdigit() or len(parts[1]) != 1 or not parts[1].isdigit():
                raise ValueError(f"E_CODE_LOINC: invalid LOINC code '{self.code}'")
            # Mod-10 check digit validation
            rem = int(parts[1])
            dbl = True
            for ch in reversed(parts[0]):
                d = int(ch)
                if dbl:
                    d *= 2
                    if d > 9:
                        d -= 9
                rem += d
                dbl = not dbl
            if rem % 10 != 0:
                raise ValueError(f"E_CODE_LOINC_CHECK: invalid LOINC check digit in '{self.code}'")

    def equals_strict(self, other: "MedicalCode") -> bool:
        if self.system != other.system or self.version != other.version:
            raise TypeError(
                f"E_CODE_SYSTEM_MISMATCH: cannot compare {self.system}@{self.version} with {other.system}@{other.version}"
            )
        return self.code == other.code


# --- #49: med.alert grouping, acknowledgement, escalation, path heartbeat ---

@dataclass
class Alert:
    key: str
    severity: str
    opened_tick: int
    acknowledged: bool = False
    escalated: bool = False
    count: int = 1


class AlertManager:
    def __init__(self, escalate_after_ticks: int = 10) -> None:
        self.escalate_after = escalate_after_ticks
        self.active: dict[str, Alert] = {}
        self.last_heartbeat_tick: int = 0
        self.fallback_queue: list[str] = []

    def raise_alert(self, key: str, severity: str, tick: int) -> Alert:
        existing = self.active.get(key)
        if existing and not existing.acknowledged:
            existing.count += 1
            return existing
        alert = Alert(key=key, severity=severity, opened_tick=tick)
        self.active[key] = alert
        if not self.delivery_path_healthy(tick):
            self.fallback_queue.append(key)
        return alert

    def flush_fallback(self, now_tick: int) -> list[str]:
        if not self.delivery_path_healthy(now_tick):
            return []
        flushed = list(self.fallback_queue)
        self.fallback_queue.clear()
        return flushed

    def acknowledge(self, key: str) -> None:
        if key in self.active:
            self.active[key].acknowledged = True

    def check_escalations(self, now_tick: int) -> list[str]:
        escalated = []
        for k, a in self.active.items():
            if not a.acknowledged and not a.escalated and (now_tick - a.opened_tick) >= self.escalate_after:
                a.escalated = True
                escalated.append(k)
        return escalated

    def delivery_path_healthy(self, now_tick: int, max_gap: int = 5) -> bool:
        return (now_tick - self.last_heartbeat_tick) <= max_gap


# --- #52: med.ops operator API auth, RBAC, session expiry, audit boundary ---

@dataclass(frozen=True)
class OpsSession:
    operator_id: str
    role: str
    expires_tick: int
    expires_monotonic: float = 0.0
    token: str = ""


class OpsBoundary:
    ALLOWED_ROLES = {"quarantine.release": {"admin", "radiology_ops"}, "config.approve": {"admin"}}

    def __init__(self) -> None:
        self.audit: list[dict] = []
        self._secret = secrets.token_bytes(32)

    def _sign_session(self, operator_id: str, role: str, expires_tick: int, expires_monotonic: float) -> str:
        payload = f"{operator_id}|{role}|{expires_tick}|{expires_monotonic:.6f}".encode("utf-8")
        return hmac.new(self._secret, payload, hashlib.sha256).hexdigest()

    def issue_session(
        self,
        operator_id: str,
        role: str,
        *,
        expires_tick: int,
        ttl_seconds: float = 3600.0,
    ) -> OpsSession:
        if not isinstance(operator_id, str) or not operator_id.strip():
            raise PermissionError("E_OPS_AUTH: non-empty operator_id is required")
        if not isinstance(role, str) or not role.strip():
            raise PermissionError("E_OPS_AUTH: non-empty role is required")
        if ttl_seconds <= 0:
            raise ValueError("E_OPS_TTL: ttl_seconds must be positive")
        op = operator_id.strip()
        role_s = role.strip()
        exp_mono = time.monotonic() + ttl_seconds
        token = self._sign_session(op, role_s, expires_tick, exp_mono)
        return OpsSession(
            operator_id=op,
            role=role_s,
            expires_tick=expires_tick,
            expires_monotonic=exp_mono,
            token=token,
        )

    def _record_decision(
        self,
        *,
        outcome: str,
        operator: str,
        role: str,
        action: str,
        target: str,
        tick: int,
        code: str,
    ) -> dict:
        entry = {
            "outcome": outcome,
            "operator": operator,
            "role": role,
            "action": action,
            "target": target,
            "tick": tick,
            "monotonic_ns": time.monotonic_ns(),
            "code": code,
        }
        self.audit.append(entry)
        return entry

    def authorize_and_execute(self, session: Optional[OpsSession], action: str, target: str, now_tick: int) -> dict:
        if session is None:
            self._record_decision(outcome="DENY", operator="", role="", action=action, target=target, tick=now_tick, code="E_OPS_AUTH")
            raise PermissionError("E_OPS_AUTH: missing operator session")
        op = session.operator_id.strip() if isinstance(session.operator_id, str) else ""
        if not op or session.operator_id != op or not session.token:
            self._record_decision(outcome="DENY", operator=op, role=getattr(session, "role", ""), action=action, target=target, tick=now_tick, code="E_OPS_AUTH")
            raise PermissionError("E_OPS_AUTH: missing or unsigned operator session")
        expected = self._sign_session(op, session.role, session.expires_tick, session.expires_monotonic)
        if not hmac.compare_digest(session.token, expected):
            self._record_decision(outcome="DENY", operator=op, role=session.role, action=action, target=target, tick=now_tick, code="E_OPS_AUTH")
            raise PermissionError("E_OPS_AUTH: invalid or forged operator session token")
        if now_tick > session.expires_tick or time.monotonic() > session.expires_monotonic:
            self._record_decision(outcome="DENY", operator=op, role=session.role, action=action, target=target, tick=now_tick, code="E_OPS_EXPIRED")
            raise PermissionError("E_OPS_EXPIRED: operator session expired")
        if session.role not in self.ALLOWED_ROLES.get(action, set()):
            self._record_decision(outcome="DENY", operator=op, role=session.role, action=action, target=target, tick=now_tick, code="E_OPS_RBAC")
            raise PermissionError(f"E_OPS_RBAC: role '{session.role}' not permitted for '{action}'")
        return self._record_decision(outcome="ALLOW", operator=op, role=session.role, action=action, target=target, tick=now_tick, code="OK")


# --- #53: Patient matching config validation, approval, and rollback ---

@dataclass(frozen=True)
class MatchingConfig:
    version: int
    allowed_issuers: tuple[str, ...]
    require_exact_mrn: bool = True
    approved_by: Optional[str] = None


def _validate_matching_config(cfg: MatchingConfig, *, require_approval: bool) -> None:
    if not isinstance(cfg.version, int) or cfg.version < 1:
        raise ValueError("E_MATCH_VERSION: version must be >= 1")
    if not cfg.allowed_issuers or any(not isinstance(i, str) or not i.strip() for i in cfg.allowed_issuers):
        raise ValueError("E_MATCH_CFG: allowed_issuers cannot be empty")
    if not cfg.require_exact_mrn:
        raise ValueError("E_MATCH_CFG: disabling exact MRN match is forbidden")
    if require_approval and (not isinstance(cfg.approved_by, str) or not cfg.approved_by.strip()):
        raise PermissionError("E_MATCH_UNAPPROVED: configuration requires explicit approval")


class MatchingConfigStore:
    def __init__(self, initial: MatchingConfig, *, ops: Optional[OpsBoundary] = None) -> None:
        _validate_matching_config(initial, require_approval=False)
        self.ops = ops if ops is not None else OpsBoundary()
        self.audit: list[dict] = []
        self.history: list[MatchingConfig] = [initial]

    @property
    def active(self) -> MatchingConfig:
        return self.history[-1]

    def apply(
        self,
        candidate: MatchingConfig,
        *,
        session: Optional[OpsSession] = None,
        now_tick: int = 0,
    ) -> None:
        _validate_matching_config(candidate, require_approval=True)
        auth = self.ops.authorize_and_execute(session, "config.approve", f"match-v{candidate.version}", now_tick)
        if candidate.approved_by.strip() != auth["operator"]:
            raise PermissionError("E_MATCH_UNAPPROVED: approved_by must match authenticated admin operator")
        if candidate.version <= self.active.version:
            raise ValueError("E_MATCH_VERSION: version must strictly increase")
        self.history.append(candidate)
        self.audit.append(
            {
                "event": "CONFIG_APPLY",
                "version": candidate.version,
                "operator": auth["operator"],
                "tick": now_tick,
            }
        )

    def rollback(
        self,
        *,
        session: Optional[OpsSession] = None,
        now_tick: int = 0,
    ) -> MatchingConfig:
        auth = self.ops.authorize_and_execute(session, "config.approve", f"rollback-from-v{self.active.version}", now_tick)
        if len(self.history) < 2:
            raise ValueError("E_MATCH_ROLLBACK: no previous configuration to roll back to")
        removed = self.history.pop()
        self.audit.append(
            {
                "event": "CONFIG_ROLLBACK",
                "from_version": removed.version,
                "to_version": self.active.version,
                "operator": auth["operator"],
                "tick": now_tick,
            }
        )
        return self.active
