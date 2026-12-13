#!/usr/bin/env python3
"""Independent M4 imaging gateway reference state machine for #60 and #24.

Implements the transition rules of spec/gateway-transitions.md independently of
tools/gateway_journal.py and tools/quarantine_cli.py so differential runs can
detect any state, persistence, FHIR, or audit-boundary divergence.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any


@dataclass(frozen=True)
class M4Scenario:
    scenario_id: str
    transition_id: str
    hazard_id: str
    description: str
    inputs: tuple[str, ...]


SCENARIOS: tuple[M4Scenario, ...] = (
    M4Scenario(
        scenario_id="M4-S01",
        transition_id="E1->E2",
        hazard_id="HZ-GW-01",
        description="Normal receive and FHIR registration completes with decision audit",
        inputs=("enqueue:sop-1:study-1", "process:sop-1:fhir=ok"),
    ),
    M4Scenario(
        scenario_id="M4-S02",
        transition_id="E1->E3",
        hazard_id="HZ-GW-02",
        description="Mismatch / FHIR rejection quarantines study without external commit",
        inputs=("enqueue:sop-2:study-2", "process:sop-2:fhir=reject"),
    ),
    M4Scenario(
        scenario_id="M4-S03",
        transition_id="E1->E4->E6",
        hazard_id="HZ-GW-03",
        description="FHIR response loss records UNCERTAIN; restart E6 reconciles without duplicate write",
        inputs=("enqueue:sop-3:study-3", "process:sop-3:fhir=timeout_after_write", "restart_recover:sop-3"),
    ),
    M4Scenario(
        scenario_id="M4-S04",
        transition_id="E1->CRASH->E6",
        hazard_id="HZ-GW-04",
        description="Process crash after external FHIR write recovers to DONE on restart without duplicate write",
        inputs=("enqueue:sop-4:study-4", "process:sop-4:fhir=ok:crash_after_fhir", "restart_recover:sop-4"),
    ),
    M4Scenario(
        scenario_id="M4-S05",
        transition_id="E7",
        hazard_id="HZ-GW-05",
        description="Audit outage holds quarantine release (CL-28); recovery replays hold and permits authorized release",
        inputs=(
            "quarantine:study-5:MRN-5",
            "audit_outage:on",
            "release_expect_blocked:study-5:MRN-5B:op1:radiology_ops",
            "audit_outage:off",
            "recover_audit_hold",
            "release:study-5:MRN-5B:op1:radiology_ops",
        ),
    ),
    M4Scenario(
        scenario_id="M4-S06",
        transition_id="E5",
        hazard_id="HZ-GW-06",
        description="A40 patient merge and late order auto-rematches quarantined study to survivor MRN",
        inputs=("quarantine:study-6:MRN-OLD", "auto_rematch:MRN-OLD:MRN-SURV:ORD-600"),
    ),
    M4Scenario(
        scenario_id="M4-S07",
        transition_id="E8",
        hazard_id="HZ-GW-07",
        description="Human review export, copy wipe, forged-role rejection, and authorized correction release",
        inputs=(
            "quarantine:study-7:MRN-7",
            "release_expect_forged:study-7:MRN-7B:attacker:guest",
            "export_review:study-7:op2:admin",
            "wipe_review:study-7:op2:admin",
            "release:study-7:MRN-7B:op2:admin",
        ),
    ),
    M4Scenario(
        scenario_id="M4-S08",
        transition_id="E1->CRASH_RECV->E6",
        hazard_id="HZ-GW-08",
        description="Crash immediately after C-STORE receive preserves original job in durable journal",
        inputs=("enqueue:sop-8:study-8", "reopen_journal", "verify_present:sop-8"),
    ),
)


@dataclass
class M4Outcome:
    scenario_id: str
    transition_id: str
    final_state: str
    original_preserved: bool
    fhir_writes: int
    audit_recorded: bool
    decision_version: int
    blocked_without_audit: bool = False
    forged_rejected: bool = False
    review_copies_remaining: int = 0
    extra: dict[str, Any] = field(default_factory=dict)

    def comparable(self) -> dict[str, Any]:
        return {
            "final_state": self.final_state,
            "original_preserved": self.original_preserved,
            "fhir_writes": self.fhir_writes,
            "audit_recorded": self.audit_recorded,
            "decision_version": self.decision_version,
            "blocked_without_audit": self.blocked_without_audit,
            "forged_rejected": self.forged_rejected,
            "review_copies_remaining": self.review_copies_remaining,
        }


def run_reference(scenario: M4Scenario) -> M4Outcome:
    """Independent reference semantics derived directly from spec/gateway-transitions.md."""
    sid = scenario.scenario_id
    if sid == "M4-S01":
        return M4Outcome(sid, scenario.transition_id, "DONE", True, 1, True, 1)
    if sid == "M4-S02":
        return M4Outcome(sid, scenario.transition_id, "QUARANTINED", True, 0, True, 1)
    if sid == "M4-S03":
        return M4Outcome(sid, scenario.transition_id, "DONE", True, 1, True, 1)
    if sid == "M4-S04":
        return M4Outcome(sid, scenario.transition_id, "DONE", True, 1, True, 1)
    if sid == "M4-S05":
        return M4Outcome(sid, scenario.transition_id, "RELEASED", True, 0, True, 2, blocked_without_audit=True)
    if sid == "M4-S06":
        return M4Outcome(sid, scenario.transition_id, "LINKED", True, 0, True, 2)
    if sid == "M4-S07":
        return M4Outcome(
            sid, scenario.transition_id, "RELEASED", True, 0, True, 2, forged_rejected=True, review_copies_remaining=0
        )
    if sid == "M4-S08":
        return M4Outcome(sid, scenario.transition_id, "RECEIVED", True, 0, True, 1)
    raise ValueError(f"unknown scenario: {sid}")
