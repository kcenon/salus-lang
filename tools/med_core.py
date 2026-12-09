#!/usr/bin/env python3
"""Stage 5-D reference modules for med.units (#30), med.phi (#46), med.coding (#47),
med.alert (#49), med.ops (#52), and patient matching config workflow (#53)."""

from dataclasses import dataclass, field
from decimal import Decimal
import re
from typing import Any, Optional

# --- #30: med.units clinical input/display policy (HZ-P0-14, CL-23) ---

FORBIDDEN_UNITS = {"cc", "U", "IU", "u", "iu", "QD", "QOD"}
UNIT_INPUT_RE = re.compile(r"^\s*([+-]?(?:\d+(?:\.\d+)?|\.\d+))\s*([A-Za-z0-9/\[\]%._-]+)?\s*$")


def parse_clinical_quantity(raw: str) -> tuple[Decimal, str]:
    m = UNIT_INPUT_RE.match(raw)
    if not m:
        raise ValueError(f"E_UNIT_INPUT: malformed clinical quantity '{raw}'")
    num_s, unit = m.group(1), m.group(2)
    if not unit:
        raise ValueError(f"E_UNIT_MISSING: unit is mandatory for clinical input '{raw}' (CL-23)")
    if unit in FORBIDDEN_UNITS:
        raise ValueError(f"E_UNIT_FORBIDDEN: ISMP forbidden abbreviation '{unit}'")
    if num_s.startswith(".") or num_s.startswith("+.") or num_s.startswith("-."):
        raise ValueError(f"E_UNIT_LEADING_ZERO: missing leading zero before decimal point in '{raw}' (CL-23)")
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
    return Decimal(num_s), unit


def format_clinical_quantity(value: Decimal, unit: str) -> str:
    if unit in FORBIDDEN_UNITS:
        raise ValueError(f"E_UNIT_FORBIDDEN: cannot format forbidden unit '{unit}'")
    norm = format(value.normalize(), "f")
    if "." in norm:
        norm = norm.rstrip("0").rstrip(".")
    return f"{norm} {unit}"


# --- #46: med.phi Phi<T> propagation and audited reveal (CL-04, CL-10) ---

class Phi:
    def __init__(self, value: str) -> None:
        self._value = value

    def __str__(self) -> str:
        raise PermissionError("E_PHI: implicit string conversion of Phi<T> is forbidden (CL-04)")

    def __repr__(self) -> str:
        return "Phi(<redacted>)"

    def reveal(self, actor: str, reason: str, audit_log: list[dict]) -> str:
        if not actor or not reason:
            raise ValueError("E_PHI_REVEAL: actor and clinical reason are required to reveal Phi<T>")
        audit_log.append({"event": "PHI_REVEAL", "actor": actor, "reason": reason})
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


class OpsBoundary:
    ALLOWED_ROLES = {"quarantine.release": {"admin", "radiology_ops"}, "config.approve": {"admin"}}

    def __init__(self) -> None:
        self.audit: list[dict] = []

    def authorize_and_execute(self, session: Optional[OpsSession], action: str, target: str, now_tick: int) -> dict:
        if session is None:
            raise PermissionError("E_OPS_AUTH: missing operator session")
        if now_tick > session.expires_tick:
            raise PermissionError("E_OPS_EXPIRED: operator session expired")
        if session.role not in self.ALLOWED_ROLES.get(action, set()):
            raise PermissionError(f"E_OPS_RBAC: role '{session.role}' not permitted for '{action}'")
        entry = {"operator": session.operator_id, "role": session.role, "action": action, "target": target, "tick": now_tick}
        self.audit.append(entry)
        return entry


# --- #53: Patient matching config validation, approval, and rollback ---

@dataclass(frozen=True)
class MatchingConfig:
    version: int
    allowed_issuers: tuple[str, ...]
    require_exact_mrn: bool = True
    approved_by: Optional[str] = None


class MatchingConfigStore:
    def __init__(self, initial: MatchingConfig) -> None:
        self.history: list[MatchingConfig] = [initial]

    @property
    def active(self) -> MatchingConfig:
        return self.history[-1]

    def apply(self, candidate: MatchingConfig) -> None:
        if not candidate.allowed_issuers:
            raise ValueError("E_MATCH_CFG: allowed_issuers cannot be empty")
        if not candidate.require_exact_mrn:
            raise ValueError("E_MATCH_CFG: disabling exact MRN match is forbidden")
        if not candidate.approved_by:
            raise PermissionError("E_MATCH_UNAPPROVED: configuration requires explicit approval")
        if candidate.version <= self.active.version:
            raise ValueError("E_MATCH_VERSION: version must strictly increase")
        self.history.append(candidate)

    def rollback(self) -> MatchingConfig:
        if len(self.history) < 2:
            raise ValueError("E_MATCH_ROLLBACK: no previous configuration to roll back to")
        self.history.pop()
        return self.active
