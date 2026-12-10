#!/usr/bin/env python3
"""Stage 6-C: Quarantine reconciliation CLI (#26, #61), study auto-rematch (#62),
and audit-outage hold / forged-release defense (#63, #64)."""

from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional


@dataclass
class QuarantinedStudy:
    study_uid: str
    mrn: str
    order_id: Optional[str] = None
    state: str = "QUARANTINED"  # QUARANTINED -> LINKED -> RELEASED
    decision_version: int = 1
    review_copies: list[Path] = field(default_factory=list)


class QuarantineController:
    ALLOWED_ROLES = {"radiology_ops", "admin"}

    def __init__(self) -> None:
        self.studies: dict[str, QuarantinedStudy] = {}
        self.orders: dict[str, str] = {}  # mrn -> order_id
        self.audit_log: list[dict] = []
        self.pending_audit_hold: list[dict] = []
        self.audit_outage: bool = False

    def _require_audit_and_auth(self, actor: str, role: str, action: str, study_uid: str) -> None:
        if role not in self.ALLOWED_ROLES:
            raise PermissionError(f"E_OPS_FORGED: role '{role}' cannot execute '{action}'")
        if self.audit_outage:
            self.pending_audit_hold.append({"actor": actor, "role": role, "action": action, "study_uid": study_uid})
            raise RuntimeError("E_AUDIT_OUTAGE: audit sink unavailable; external state change held (CL-28)")
        self.audit_log.append({"actor": actor, "role": role, "action": action, "study_uid": study_uid})

    def recover_audit_hold(self) -> int:
        if self.audit_outage:
            return 0
        count = len(self.pending_audit_hold)
        for rec in self.pending_audit_hold:
            rec["recovered"] = True
            self.audit_log.append(rec)
        self.pending_audit_hold.clear()
        return count

    def quarantine(self, study_uid: str, mrn: str) -> QuarantinedStudy:
        st = QuarantinedStudy(study_uid=study_uid, mrn=mrn)
        self.studies[study_uid] = st
        return st

    def release(self, study_uid: str, target_mrn: str, actor: str, role: str) -> QuarantinedStudy:
        self._require_audit_and_auth(actor, role, "QUARANTINE_RELEASE", study_uid)
        st = self.studies[study_uid]
        st.mrn = target_mrn
        st.state = "RELEASED"
        st.decision_version += 1
        return st

    def export_for_review(self, study_uid: str, export_dir: Path, actor: str, role: str) -> Path:
        self._require_audit_and_auth(actor, role, "REVIEW_EXPORT", study_uid)
        export_dir.mkdir(parents=True, exist_ok=True)
        copy_path = export_dir / f"review_{study_uid}.dcm"
        copy_path.write_bytes(b"REDACTED_REVIEW_COPY")
        self.studies[study_uid].review_copies.append(copy_path)
        return copy_path

    def wipe_review_copies(self, study_uid: str, actor: str, role: str) -> int:
        self._require_audit_and_auth(actor, role, "REVIEW_WIPE", study_uid)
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
        self.orders[survivor_mrn] = order_id
        rematched: list[str] = []
        if self.audit_outage:
            return rematched  # Hold during audit outage (CL-28)
        for uid, st in self.studies.items():
            if st.state == "QUARANTINED" and st.mrn in (old_mrn, survivor_mrn):
                st.mrn = survivor_mrn
                st.order_id = order_id
                st.state = "LINKED"
                st.decision_version += 1
                self.audit_log.append({"actor": "system", "action": "AUTO_REMATCH", "study_uid": uid, "order_id": order_id})
                rematched.append(uid)
        return rematched
