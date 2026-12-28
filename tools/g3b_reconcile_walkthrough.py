#!/usr/bin/env python3
"""G3b item 9 synthetic reconciliation CLI task walkthrough (G3B-WALKTHROUGH-2026-001).

Executes the four frozen med.ops reconciliation tasks (Assign, Release, Correct,
Batch) across valid and blocked branches with independent state, side-effect,
and audit assertions while keeping representative-user formative evaluation
explicitly recorded as "not measured".
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import quarantine_cli as qc  # noqa: E402

WALKTHROUGH_ID = "G3B-WALKTHROUGH-2026-001"


def _verify_assign_task() -> dict[str, Any]:
    ctrl = qc.QuarantineController()
    ingest = ctrl.issue_session("ingest-svc", "ingest")
    ops = ctrl.issue_session("op1", "radiology_ops")
    ctrl.quarantine("STUDY-A", "MRN-PEND-A", session=ingest)
    ctrl.quarantine("STUDY-A-DIST", "P12", session=ingest).order_id = "O12"

    assigned = ctrl.assign("STUDY-A", "P11", "O11", expected_version=1, session=ops)
    assert assigned.state == "LINKED" and assigned.mrn == "P11" and assigned.order_id == "O11"
    assert assigned.fhir_target_mrn == "P11" and assigned.pacs_archived is True
    assert assigned.decision_version == 2
    assert ctrl.studies["STUDY-A-DIST"].mrn == "P12" and ctrl.studies["STUDY-A-DIST"].order_id == "O12"
    assert ctrl.studies["STUDY-A-DIST"].state == "QUARANTINED"
    assert len(ctrl.audit_log) == 1 and ctrl.audit_log[0]["action"] == "ORDER_ASSIGN"

    audit_before = len(ctrl.audit_log)
    stale_blocked = False
    try:
        ctrl.assign("STUDY-A", "P12", "O12", expected_version=1, session=ops)
    except ValueError as exc:
        stale_blocked = "E_STALE_REVISION" in str(exc)
    assert stale_blocked
    assert ctrl.studies["STUDY-A"].mrn == "P11" and ctrl.studies["STUDY-A"].order_id == "O11"
    assert ctrl.studies["STUDY-A"].decision_version == 2
    assert len(ctrl.audit_log) == audit_before
    return {"task": "assign", "valid_passed": True, "blocked_stale_revision_passed": True}


def _verify_release_task() -> dict[str, Any]:
    ctrl = qc.QuarantineController()
    ingest = ctrl.issue_session("ingest-svc", "ingest")
    ops = ctrl.issue_session("op1", "radiology_ops")
    ctrl.quarantine("STUDY-B", "MRN-PEND-B", session=ingest)

    # Blocked branch: audit outage holds release and leaves zero external writes (break-glass disabled).
    ctrl.audit_outage = True
    outage_blocked = False
    try:
        ctrl.release("STUDY-B", "P20", 1, ops)
    except RuntimeError as exc:
        outage_blocked = "E_AUDIT_OUTAGE" in str(exc)
    assert outage_blocked
    assert ctrl.studies["STUDY-B"].state == "QUARANTINED"
    assert ctrl.studies["STUDY-B"].order_id is None
    assert ctrl.studies["STUDY-B"].pacs_archived is False
    assert len(ctrl.audit_log) == 0 and len(ctrl.pending_audit_hold) == 1

    ctrl.audit_outage = False
    recovered = ctrl.recover_audit_hold()
    assert recovered == 1
    assert ctrl.audit_log[-1]["action"] == "ACTION_HELD_AUDIT_OUTAGE"
    assert ctrl.audit_log[-1]["committed"] is False
    audits_before = len(ctrl.audit_log)

    released = ctrl.release("STUDY-B", "P20", 1, ops)
    assert released.state == "RELEASED" and released.mrn == "P20" and released.order_id is None
    assert len(ctrl.audit_log) == audits_before + 1
    assert ctrl.audit_log[-1]["action"] == "QUARANTINE_RELEASE"
    return {"task": "release", "valid_passed": True, "blocked_audit_outage_passed": True}


def _verify_correct_task() -> dict[str, Any]:
    ctrl = qc.QuarantineController()
    ingest = ctrl.issue_session("ingest-svc", "ingest")
    ops = ctrl.issue_session("op1", "radiology_ops")
    st = ctrl.quarantine("STUDY-C", "P30", session=ingest)
    st.state = "LINKED"
    st.order_id = "O30"
    st.instance_uids = ["1.2.840.10008.30.1", "1.2.840.10008.30.2"]
    st.pacs_archived = True
    st.pacs_content_digest = "sha256:study-c-frozen"
    st.fhir_target_mrn = "P30"
    st.correction_task_open = True

    audits_before = len(ctrl.audit_log)
    stale_blocked = False
    try:
        ctrl.correct_study("STUDY-C", "P31", expected_version=99, session=ops)
    except ValueError as exc:
        stale_blocked = "E_STALE_REVISION" in str(exc)
    assert stale_blocked
    assert st.fhir_target_mrn == "P30" and st.correction_task_open is True
    assert len(ctrl.audit_log) == audits_before

    # Lost external response: state becomes UNCERTAIN and task stays open without changing target.
    uncertain = ctrl.correct_study(
        "STUDY-C", "P31", expected_version=1, session=ops, lost_response=True
    )
    assert uncertain.outcome_status == "UNCERTAIN"
    assert uncertain.correction_task_open is True
    assert uncertain.fhir_target_mrn == "P30"
    assert uncertain.decision_version == 1
    assert uncertain.pacs_content_digest == "sha256:study-c-frozen"
    assert ctrl.audit_log[-1]["action"] == "STUDY_CORRECT_UNCERTAIN"

    # Valid completion after external verification: updates FHIR target to P31, keeps PACS bytes intact.
    corrected = ctrl.correct_study(
        "STUDY-C", "P31", expected_version=1, session=ops, external_verified=True
    )
    assert corrected.fhir_target_mrn == "P31" and corrected.mrn == "P31"
    assert corrected.pacs_content_digest == "sha256:study-c-frozen"
    assert len(corrected.handoff_records) == 1
    assert corrected.handoff_records[0]["pacs_content_digest"] == "sha256:study-c-frozen"
    assert corrected.outcome_status == "COMMITTED"
    assert corrected.correction_task_open is False
    assert corrected.decision_version == 2
    assert ctrl.audit_log[-1]["action"] == "STUDY_CORRECT"
    return {
        "task": "correct",
        "valid_passed": True,
        "blocked_stale_revision_passed": True,
        "uncertain_lost_response_passed": True,
    }


def _verify_batch_task() -> dict[str, Any]:
    ctrl = qc.QuarantineController()
    ingest = ctrl.issue_session("ingest-svc", "ingest")
    ops = ctrl.issue_session("op1", "radiology_ops")
    for uid, mrn in (("BATCH-1", "MRN-B1"), ("BATCH-2", "MRN-B2"), ("BATCH-3", "MRN-B3")):
        ctrl.quarantine(uid, mrn, session=ingest)

    audits_before = len(ctrl.audit_log)
    cap_blocked = False
    try:
        ctrl.batch_action(
            ["BATCH-1", "BATCH-2", "BATCH-3"],
            "release",
            "P40",
            ops,
            expected_versions={"BATCH-1": 1, "BATCH-2": 1, "BATCH-3": 1},
            max_batch_size=2,
        )
    except ValueError as exc:
        cap_blocked = "E_BATCH_CAP_EXCEEDED" in str(exc)
    assert cap_blocked
    assert all(ctrl.studies[u].state == "QUARANTINED" for u in ("BATCH-1", "BATCH-2", "BATCH-3"))
    assert len(ctrl.audit_log) == audits_before

    wildcard_blocked = False
    try:
        ctrl.batch_action(
            ["*"], "release", "P40", ops, expected_versions={"*": 1}, max_batch_size=2
        )
    except ValueError as exc:
        wildcard_blocked = "E_WILDCARD_FORBIDDEN" in str(exc)
    assert wildcard_blocked
    assert all(ctrl.studies[u].state == "QUARANTINED" for u in ("BATCH-1", "BATCH-2", "BATCH-3"))
    assert len(ctrl.audit_log) == audits_before

    released = ctrl.batch_action(
        ["BATCH-1", "BATCH-2"],
        "release",
        "P40",
        ops,
        expected_versions={"BATCH-1": 1, "BATCH-2": 1},
        max_batch_size=2,
    )
    assert [st.study_uid for st in released] == ["BATCH-1", "BATCH-2"]
    assert ctrl.studies["BATCH-1"].state == "RELEASED" and ctrl.studies["BATCH-2"].state == "RELEASED"
    assert ctrl.studies["BATCH-3"].state == "QUARANTINED"
    assert len(ctrl.audit_log) == audits_before + 2
    assert [row["study_uid"] for row in ctrl.audit_log[-2:]] == ["BATCH-1", "BATCH-2"]
    return {
        "task": "batch",
        "valid_passed": True,
        "blocked_over_cap_passed": True,
        "blocked_wildcard_passed": True,
    }


def _verify_residual_risk_handoff() -> bool:
    manual = (ROOT / "docs" / "safety-manual.md").read_text(encoding="utf-8")
    cli_evidence = (ROOT / "compiler" / "prototype" / "cli" / "cli_evidence.cpp").read_text(encoding="utf-8")
    return (
        "not measured" in manual.lower()
        and "usability/handoff.json" in manual
        and "--usability-handoff" in cli_evidence
        and "usability/handoff.json" in cli_evidence
    )


def run_walkthrough() -> dict[str, Any]:
    tasks = [
        _verify_assign_task(),
        _verify_release_task(),
        _verify_correct_task(),
        _verify_batch_task(),
    ]
    handoff_ok = _verify_residual_risk_handoff()
    if not handoff_ok:
        raise AssertionError("safety manual or evidence package is missing residual usability handoff link")
    return {
        "walkthrough_id": WALKTHROUGH_ID,
        "status": "pass",
        "developer_task_check": "pass",
        "formative_evaluation": "not measured",
        "representative_user_participants": 0,
        "handoff_verified": handoff_ok,
        "tasks": tasks,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report-json", type=Path, help="Optional path to write JSON walkthrough report")
    args = parser.parse_args(argv)
    report = run_walkthrough()
    payload = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(payload, encoding="utf-8")
    print(payload, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
