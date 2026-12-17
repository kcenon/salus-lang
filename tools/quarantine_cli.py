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
    instance_uids: list[str] = field(default_factory=list)
    pacs_archived: bool = False
    pacs_content_digest: Optional[str] = None
    fhir_target_mrn: Optional[str] = None
    correction_task_open: bool = False
    outcome_status: str = "COMMITTED"
    handoff_records: list[dict] = field(default_factory=list)


class QuarantineController:
    ALLOWED_ROLES = {"radiology_ops", "admin"}

    def __init__(self) -> None:
        self.studies: dict[str, QuarantinedStudy] = {}
        self.orders: dict[str, str] = {}  # mrn -> order_id
        self.audit_log: list[dict] = []
        self.pending_audit_hold: list[dict] = []
        self.audit_outage: bool = False

    def _ensure_role(self, role: str, action: str) -> None:
        if role not in self.ALLOWED_ROLES:
            raise PermissionError(f"E_OPS_FORGED: role '{role}' cannot execute '{action}'")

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

    def _require_audit_and_auth(self, actor: str, role: str, action: str, study_uid: str) -> None:
        self._ensure_role(role, action)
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

    def assign(
        self,
        study_uid: str,
        target_mrn: str,
        order_id: str,
        expected_version: int,
        actor: str,
        role: str,
    ) -> QuarantinedStudy:
        """Assign an order/patient to a quarantined study with optimistic revision check."""
        self._ensure_role(role, "ORDER_ASSIGN")
        st = self._get_study_at_revision(study_uid, expected_version)
        self._require_audit_and_auth(actor, role, "ORDER_ASSIGN", study_uid)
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
        actor: str,
        role: str,
        *,
        lost_response: bool = False,
    ) -> QuarantinedStudy:
        """Reassign study-level FHIR target while preserving immutable PACS objects."""
        action = "STUDY_CORRECT_UNCERTAIN" if lost_response else "STUDY_CORRECT"
        self._ensure_role(role, action)
        st = self._get_study_at_revision(study_uid, expected_version)
        self._require_audit_and_auth(actor, role, action, study_uid)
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
        actor: str,
        role: str,
        *,
        max_batch_size: int = 2,
    ) -> list[QuarantinedStudy]:
        """Validate batch bounds and wildcards up front before mutating any study or audit log."""
        self._ensure_role(role, f"BATCH_{action.upper()}")
        if not study_uids:
            raise ValueError("E_BATCH_EMPTY: select at least one study")
        if any("*" in uid for uid in study_uids):
            raise ValueError("E_WILDCARD_FORBIDDEN: wildcard targets are forbidden in batch actions")
        if len(set(study_uids)) != len(study_uids):
            raise ValueError("E_BATCH_DUPLICATE: duplicate study UIDs in batch request")
        if len(study_uids) > max_batch_size:
            raise ValueError(
                f"E_BATCH_CAP_EXCEEDED: requested {len(study_uids)} items exceeds max_batch_size={max_batch_size}"
            )
        if action != "release":
            raise ValueError(f"E_UNSUPPORTED_BATCH_ACTION: unsupported action '{action}'")
        for uid in study_uids:
            if uid not in self.studies:
                raise KeyError(uid)
        if self.audit_outage:
            self._require_audit_and_auth(actor, role, "BATCH_RELEASE", ",".join(study_uids))
        return [self.release(uid, target_mrn, actor, role) for uid in study_uids]
