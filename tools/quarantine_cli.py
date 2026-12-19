#!/usr/bin/env python3
"""Stage 6-C: Quarantine reconciliation CLI (#26, #61), study auto-rematch (#62),
and audit-outage hold / forged-release defense (#63, #64)."""

from dataclasses import dataclass, field
import hashlib
import hmac
import math
import os
from pathlib import Path
import re
import secrets
import time
from typing import Optional

DICOM_UID_RE = re.compile(r"^(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*))*\Z")
WILDCARD_CHARS = set("*?[]{}%")


def _write_all_fd(fd: int, data: bytes) -> None:
    view = memoryview(data)
    written = 0
    while written < len(view):
        n = os.write(fd, view[written:])
        if n <= 0:
            raise OSError("short write while persisting review copy")
        written += n


def _validate_dicom_uid(study_uid: str) -> str:
    if not isinstance(study_uid, str) or not study_uid or len(study_uid) > 64 or not DICOM_UID_RE.match(study_uid):
        raise ValueError(f"E_DICOM_UID: invalid StudyInstanceUID '{study_uid}'")
    return study_uid


@dataclass(frozen=True)
class QuarantineSession:
    actor: str
    role: str
    expires_monotonic: float = 0.0
    token: str = ""


@dataclass
class QuarantinedStudy:
    study_uid: str
    mrn: str
    order_id: Optional[str] = None
    state: str = "QUARANTINED"  # QUARANTINED -> LINKED -> RELEASED
    decision_version: int = 1
    review_copies: list[Path] = field(default_factory=list)
    instance_uids: list[str] = field(default_factory=list)
    pacs_archived: bool = False
    pacs_content_digest: Optional[str] = None
    fhir_target_mrn: Optional[str] = None
    correction_task_open: bool = False
    outcome_status: str = "COMMITTED"
    handoff_records: list[dict] = field(default_factory=list)


class QuarantineController:
    ALLOWED_ROLES = {"radiology_ops", "admin"}
    INGEST_ROLES = {"ingest", "radiology_ops", "admin"}
    DEFAULT_MAX_BATCH_SIZE = 2
    HARD_MAX_BATCH_SIZE = 10

    def __init__(self, max_batch_size: int = DEFAULT_MAX_BATCH_SIZE) -> None:
        if not isinstance(max_batch_size, int) or max_batch_size < 1 or max_batch_size > self.HARD_MAX_BATCH_SIZE:
            raise ValueError(f"E_BATCH_CAP_INVALID: max_batch_size must be in [1, {self.HARD_MAX_BATCH_SIZE}]")
        self.max_batch_size = max_batch_size
        self.studies: dict[str, QuarantinedStudy] = {}
        self.orders: dict[str, str] = {}  # mrn -> order_id
        self.audit_log: list[dict] = []
        self.security_audit: list[dict] = []
        self.pending_audit_hold: list[dict] = []
        self.audit_outage: bool = False
        self._secret = secrets.token_bytes(32)

    def _sign_session(self, actor: str, role: str, expires_monotonic: float) -> str:
        msg = f"{actor}|{role}|{expires_monotonic:.6f}".encode("utf-8")
        return hmac.new(self._secret, msg, hashlib.sha256).hexdigest()

    def issue_session(self, actor: str, role: str, *, ttl_seconds: float = 3600.0) -> QuarantineSession:
        if not isinstance(actor, str) or not actor.strip():
            raise PermissionError("E_OPS_FORGED: actor must be a non-empty string")
        if not isinstance(role, str) or not role.strip():
            raise PermissionError("E_OPS_FORGED: role must be a non-empty string")
        if not isinstance(ttl_seconds, (int, float)) or not math.isfinite(ttl_seconds) or ttl_seconds <= 0:
            raise ValueError("E_OPS_TTL: ttl_seconds must be positive and finite")
        actor_s = actor.strip()
        role_s = role.strip()
        exp = time.monotonic() + float(ttl_seconds)
        tok = self._sign_session(actor_s, role_s, exp)
        return QuarantineSession(actor=actor_s, role=role_s, expires_monotonic=exp, token=tok)

    def _verify_session(self, session: Optional[QuarantineSession], allowed_roles: set[str], action: str) -> QuarantineSession:
        if session is None or not isinstance(session, QuarantineSession):
            self.security_audit.append({"outcome": "DENY", "action": action, "code": "E_OPS_FORGED", "actor": "", "role": ""})
            raise PermissionError(f"E_OPS_FORGED: missing authenticated session for '{action}'")
        actor_s = session.actor.strip() if isinstance(session.actor, str) else ""
        if not actor_s or actor_s != session.actor or not session.token:
            self.security_audit.append({"outcome": "DENY", "action": action, "code": "E_OPS_FORGED", "actor": actor_s, "role": session.role})
            raise PermissionError(f"E_OPS_FORGED: invalid or unsigned session for '{action}'")
        expected = self._sign_session(actor_s, session.role, session.expires_monotonic)
        if not hmac.compare_digest(session.token, expected):
            self.security_audit.append({"outcome": "DENY", "action": action, "code": "E_OPS_FORGED", "actor": actor_s, "role": session.role})
            raise PermissionError(f"E_OPS_FORGED: forged session token for '{action}'")
        if time.monotonic() > session.expires_monotonic:
            self.security_audit.append({"outcome": "DENY", "action": action, "code": "E_OPS_EXPIRED", "actor": actor_s, "role": session.role})
            raise PermissionError(f"E_OPS_EXPIRED: session expired for '{action}'")
        if session.role not in allowed_roles:
            self.security_audit.append({"outcome": "DENY", "action": action, "code": "E_OPS_FORGED", "actor": actor_s, "role": session.role})
            raise PermissionError(f"E_OPS_FORGED: role '{session.role}' cannot execute '{action}'")
        return session

    def _get_study_at_revision(self, study_uid: str, expected_version: int) -> QuarantinedStudy:
        if study_uid not in self.studies:
            raise KeyError(study_uid)
        st = self.studies[study_uid]
        if st.decision_version != expected_version:
            raise ValueError(
                f"E_STALE_REVISION: '{study_uid}' at decision_version {st.decision_version}, "
                f"expected {expected_version}"
            )
        return st

    def _require_audit_and_auth(self, session: QuarantineSession, action: str, study_uid: str) -> None:
        self._verify_session(session, self.ALLOWED_ROLES, action)
        if self.audit_outage:
            self.pending_audit_hold.append(
                {
                    "action": "ACTION_HELD_AUDIT_OUTAGE",
                    "attempted_action": action,
                    "actor": session.actor,
                    "role": session.role,
                    "study_uid": study_uid,
                    "committed": False,
                }
            )
            raise RuntimeError("E_AUDIT_OUTAGE: audit sink unavailable; external state change held (CL-28)")
        self.audit_log.append(
            {
                "actor": session.actor,
                "role": session.role,
                "action": action,
                "study_uid": study_uid,
                "committed": True,
            }
        )

    def recover_audit_hold(self) -> int:
        if self.audit_outage:
            return 0
        count = len(self.pending_audit_hold)
        for rec in self.pending_audit_hold:
            entry = dict(rec)
            entry["action"] = "ACTION_HELD_AUDIT_OUTAGE"
            entry["recovered"] = True
            entry["committed"] = False
            self.audit_log.append(entry)
        self.pending_audit_hold.clear()
        return count

    def quarantine(self, study_uid: str, mrn: str, *, session: QuarantineSession) -> QuarantinedStudy:
        self._verify_session(session, self.INGEST_ROLES, "QUARANTINE_INGEST")
        if not isinstance(study_uid, str) or not study_uid.strip() or any(ord(c) < 32 for c in study_uid):
            raise ValueError("E_INVALID_INPUT: invalid study_uid")
        if not isinstance(mrn, str) or not mrn.strip() or any(ord(c) < 32 for c in mrn):
            raise ValueError("E_INVALID_INPUT: invalid mrn")
        if study_uid in self.studies:
            raise ValueError(f"E_STUDY_EXISTS: study '{study_uid}' already exists in quarantine")
        st = QuarantinedStudy(study_uid=study_uid, mrn=mrn.strip())
        self.studies[study_uid] = st
        return st

    def _validate_release_preconditions(self, st: QuarantinedStudy) -> None:
        if st.state not in {"QUARANTINED", "LINKED"}:
            raise ValueError(f"E_INVALID_STATE: cannot release study in state '{st.state}'")
        if st.correction_task_open:
            raise ValueError("E_CORRECTION_OPEN: cannot release study with open correction task")
        if st.outcome_status != "COMMITTED":
            raise ValueError(f"E_UNCERTAIN_OUTCOME: cannot release study with outcome '{st.outcome_status}'")

    def release(
        self,
        study_uid: str,
        target_mrn: str,
        expected_version: int,
        session: QuarantineSession,
    ) -> QuarantinedStudy:
        self._verify_session(session, self.ALLOWED_ROLES, "QUARANTINE_RELEASE")
        if not isinstance(target_mrn, str) or not target_mrn.strip() or any(ord(c) < 32 for c in target_mrn):
            raise ValueError("E_INVALID_INPUT: invalid target_mrn")
        st = self._get_study_at_revision(study_uid, expected_version)
        self._validate_release_preconditions(st)
        self._require_audit_and_auth(session, "QUARANTINE_RELEASE", study_uid)
        st.mrn = target_mrn.strip()
        st.state = "RELEASED"
        st.decision_version += 1
        return st

    def export_for_review(self, study_uid: str, export_dir: Path, session: QuarantineSession) -> Path:
        self._verify_session(session, self.ALLOWED_ROLES, "REVIEW_EXPORT")
        _validate_dicom_uid(study_uid)
        if study_uid not in self.studies:
            raise KeyError(study_uid)
        export_dir.mkdir(parents=True, exist_ok=True)
        resolved_dir = export_dir.resolve()
        copy_path = (resolved_dir / f"review_{study_uid}.dcm").resolve()
        if copy_path.parent != resolved_dir:
            raise ValueError(f"E_PATH_CONTAINMENT: export path escapes '{resolved_dir}'")
        self._require_audit_and_auth(session, "REVIEW_EXPORT", study_uid)
        flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_NOFOLLOW", 0)
        fd = os.open(str(copy_path), flags, 0o600)
        try:
            os.chmod(copy_path, 0o600)
            _write_all_fd(fd, b"REDACTED_REVIEW_COPY")
            os.fsync(fd)
        finally:
            os.close(fd)
        self.studies[study_uid].review_copies.append(copy_path)
        return copy_path

    def wipe_review_copies(self, study_uid: str, session: QuarantineSession) -> int:
        self._verify_session(session, self.ALLOWED_ROLES, "REVIEW_WIPE")
        if study_uid not in self.studies:
            raise KeyError(study_uid)
        self._require_audit_and_auth(session, "REVIEW_WIPE", study_uid)
        st = self.studies[study_uid]
        removed = 0
        for p in list(st.review_copies):
            if p.exists():
                p.unlink()
                removed += 1
        st.review_copies.clear()
        return removed

    def auto_rematch_on_order_or_merge(self, old_mrn: str, survivor_mrn: str, order_id: str) -> list[str]:
        """#62: Study-level automatic re-matching on late order arrival or A40 merge."""
        if self.audit_outage:
            return []  # Hold during audit outage before any state mutation (CL-28)
        candidates = [
            (uid, st)
            for uid, st in self.studies.items()
            if st.state == "QUARANTINED" and st.mrn in (old_mrn, survivor_mrn)
        ]
        if len(candidates) > 1:
            self.audit_log.append(
                {
                    "actor": "system",
                    "action": "AUTO_REMATCH_AMBIGUOUS_HELD",
                    "study_uids": [uid for uid, _ in candidates],
                    "order_id": order_id,
                    "committed": False,
                }
            )
            return []
        self.orders[survivor_mrn] = order_id
        if not candidates:
            return []
        uid, st = candidates[0]
        st.mrn = survivor_mrn
        st.order_id = order_id
        st.state = "LINKED"
        st.decision_version += 1
        self.audit_log.append(
            {"actor": "system", "action": "AUTO_REMATCH", "study_uid": uid, "order_id": order_id, "committed": True}
        )
        return [uid]

    def assign(
        self,
        study_uid: str,
        target_mrn: str,
        order_id: str,
        expected_version: int,
        session: QuarantineSession,
    ) -> QuarantinedStudy:
        """Assign an order/patient to a quarantined study with optimistic revision check."""
        self._verify_session(session, self.ALLOWED_ROLES, "ORDER_ASSIGN")
        st = self._get_study_at_revision(study_uid, expected_version)
        self._require_audit_and_auth(session, "ORDER_ASSIGN", study_uid)
        st.mrn = target_mrn
        st.order_id = order_id
        st.state = "LINKED"
        st.fhir_target_mrn = target_mrn
        st.pacs_archived = True
        st.outcome_status = "COMMITTED"
        st.decision_version += 1
        return st

    def correct_study(
        self,
        study_uid: str,
        new_fhir_mrn: str,
        expected_version: int,
        session: QuarantineSession,
        *,
        lost_response: bool = False,
        external_verified: bool = False,
    ) -> QuarantinedStudy:
        """Reassign study-level FHIR target while preserving immutable PACS objects."""
        action = "STUDY_CORRECT_UNCERTAIN" if lost_response else "STUDY_CORRECT"
        self._verify_session(session, self.ALLOWED_ROLES, action)
        st = self._get_study_at_revision(study_uid, expected_version)
        if st.outcome_status == "UNCERTAIN" and not lost_response and not external_verified:
            raise ValueError("E_UNCERTAIN_UNVERIFIED: cannot commit correction over UNCERTAIN without external_verified=True")
        self._require_audit_and_auth(session, action, study_uid)
        if lost_response:
            st.outcome_status = "UNCERTAIN"
            st.correction_task_open = True
            return st
        previous_mrn = st.fhir_target_mrn or st.mrn
        if st.pacs_archived or previous_mrn != new_fhir_mrn:
            st.handoff_records.append(
                {
                    "study_uid": study_uid,
                    "instance_uids": list(st.instance_uids),
                    "previous_fhir_mrn": previous_mrn,
                    "new_fhir_mrn": new_fhir_mrn,
                    "pacs_content_digest": st.pacs_content_digest,
                    "note": "existing PACS content preserved; manual PACS mismatch handoff logged",
                }
            )
        st.fhir_target_mrn = new_fhir_mrn
        st.mrn = new_fhir_mrn
        st.outcome_status = "COMMITTED"
        st.correction_task_open = False
        st.decision_version += 1
        return st

    def batch_action(
        self,
        study_uids: list[str],
        action: str,
        target_mrn: str,
        session: QuarantineSession,
        *,
        expected_versions: dict[str, int],
        max_batch_size: int = 2,
    ) -> list[QuarantinedStudy]:
        """Validate batch bounds, wildcards, revisions, and state up front before mutating anything."""
        self._verify_session(session, self.ALLOWED_ROLES, f"BATCH_{action.upper()}")
        if not study_uids:
            raise ValueError("E_BATCH_EMPTY: select at least one study")
        if any(not isinstance(uid, str) or any(ch in WILDCARD_CHARS for ch in uid) for uid in study_uids):
            raise ValueError("E_WILDCARD_FORBIDDEN: wildcard targets are forbidden in batch actions")
        if len(set(study_uids)) != len(study_uids):
            raise ValueError("E_BATCH_DUPLICATE: duplicate study UIDs in batch request")
        if not isinstance(max_batch_size, int) or max_batch_size < 1:
            raise ValueError("E_BATCH_CAP_INVALID: max_batch_size must be positive")
        effective_cap = min(max_batch_size, self.max_batch_size)
        if len(study_uids) > effective_cap:
            raise ValueError(
                f"E_BATCH_CAP_EXCEEDED: requested {len(study_uids)} items exceeds max_batch_size={effective_cap}"
            )
        if action != "release":
            raise ValueError(f"E_UNSUPPORTED_BATCH_ACTION: unsupported action '{action}'")
        if not isinstance(target_mrn, str) or not target_mrn.strip() or any(ord(c) < 32 for c in target_mrn):
            raise ValueError("E_INVALID_INPUT: invalid target_mrn")
        for uid in study_uids:
            if uid not in expected_versions:
                raise ValueError(f"E_STALE_REVISION: missing expected_version for '{uid}'")
            st = self._get_study_at_revision(uid, expected_versions[uid])
            self._validate_release_preconditions(st)
        if self.audit_outage:
            self._require_audit_and_auth(session, "BATCH_RELEASE", ",".join(study_uids))
        return [self.release(uid, target_mrn, expected_versions[uid], session) for uid in study_uids]
