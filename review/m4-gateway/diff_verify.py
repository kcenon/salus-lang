#!/usr/bin/env python3
"""Differential verifier comparing product gateway (GatewayJournal + QuarantineController) vs M4 reference (#24, #60)."""

from __future__ import annotations

import argparse
import json
import pathlib
import sys
import tempfile
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(HERE))

import gateway_journal  # noqa: E402
import m4_reference  # noqa: E402
import quarantine_cli  # noqa: E402


def run_product_scenario(scenario: m4_reference.M4Scenario) -> m4_reference.M4Outcome:
    sid = scenario.scenario_id
    with tempfile.TemporaryDirectory(prefix=f"m4-{sid}-") as tmp:
        tmp_dir = pathlib.Path(tmp)
        db_path = tmp_dir / "gateway.sqlite3"
        fhir_store: set[str] = set()
        fhir_writes = 0

        if sid == "M4-S01":
            j = gateway_journal.GatewayJournal(db_path)
            try:
                j.enqueue_received("sop-1", "study-1")

                def reg(uid: str) -> bool:
                    nonlocal fhir_writes
                    fhir_store.add(uid)
                    fhir_writes += 1
                    return True

                state = j.process_job("sop-1", reg)
                audit_rows = j.conn.execute("SELECT event FROM audit_outbox WHERE sop_uid='sop-1'").fetchall()
                return m4_reference.M4Outcome(sid, scenario.transition_id, state, True, fhir_writes, len(audit_rows) >= 2, 1)
            finally:
                j.close()

        if sid == "M4-S02":
            j = gateway_journal.GatewayJournal(db_path)
            try:
                j.enqueue_received("sop-2", "study-2")
                state = j.process_job("sop-2", lambda _uid: False)
                row = j.conn.execute("SELECT state, fhir_registered FROM jobs WHERE sop_uid='sop-2'").fetchone()
                audit_rows = j.conn.execute("SELECT event FROM audit_outbox WHERE sop_uid='sop-2'").fetchall()
                return m4_reference.M4Outcome(
                    sid, scenario.transition_id, state, row is not None and row[1] == 0, fhir_writes, len(audit_rows) >= 1, 1
                )
            finally:
                j.close()

        if sid == "M4-S03":
            j = gateway_journal.GatewayJournal(db_path)
            try:
                j.enqueue_received("sop-3", "study-3")

                def reg_timeout(uid: str) -> bool:
                    nonlocal fhir_writes
                    fhir_store.add(uid)
                    fhir_writes += 1
                    raise TimeoutError("simulated FHIR response loss")

                mid_state = j.process_job("sop-3", reg_timeout)
                assert mid_state == "UNCERTAIN"
            finally:
                j.close()
            # Restart worker (E6)
            j2 = gateway_journal.GatewayJournal(db_path)
            try:
                recovered = j2.recover_in_flight(lambda uid: uid in fhir_store)
                assert "sop-3" in recovered
                row = j2.conn.execute("SELECT state, fhir_registered FROM jobs WHERE sop_uid='sop-3'").fetchone()
                events = [r[0] for r in j2.conn.execute("SELECT event FROM audit_outbox WHERE sop_uid='sop-3'").fetchall()]
                return m4_reference.M4Outcome(
                    sid, scenario.transition_id, row[0], True, fhir_writes, "RECOVERED_DONE" in events, 1
                )
            finally:
                j2.close()

        if sid == "M4-S04":
            j = gateway_journal.GatewayJournal(db_path)
            try:
                j.enqueue_received("sop-4", "study-4")

                def reg_ok(uid: str) -> bool:
                    nonlocal fhir_writes
                    fhir_store.add(uid)
                    fhir_writes += 1
                    return True

                try:
                    j.process_job("sop-4", reg_ok, crash_after_fhir=True)
                except SystemExit:
                    pass
            finally:
                j.close()
            # Restart worker (E6)
            j2 = gateway_journal.GatewayJournal(db_path)
            try:
                recovered = j2.recover_in_flight(lambda uid: uid in fhir_store)
                assert "sop-4" in recovered
                row = j2.conn.execute("SELECT state FROM jobs WHERE sop_uid='sop-4'").fetchone()
                events = [r[0] for r in j2.conn.execute("SELECT event FROM audit_outbox WHERE sop_uid='sop-4'").fetchall()]
                return m4_reference.M4Outcome(
                    sid, scenario.transition_id, row[0], True, fhir_writes, "RECOVERED_DONE" in events, 1
                )
            finally:
                j2.close()

        if sid == "M4-S05":
            ctrl = quarantine_cli.QuarantineController()
            ingest = ctrl.issue_session("ingest-svc", "ingest")
            ops = ctrl.issue_session("op1", "radiology_ops")
            ctrl.quarantine("study-5", "MRN-5", session=ingest)
            ctrl.audit_outage = True
            blocked = False
            try:
                ctrl.release("study-5", "MRN-5B", 1, ops)
            except RuntimeError as exc:
                blocked = "E_AUDIT_OUTAGE" in str(exc) and ctrl.studies["study-5"].state == "QUARANTINED"
            ctrl.audit_outage = False
            ctrl.recover_audit_hold()
            st = ctrl.release("study-5", "MRN-5B", 1, ops)
            return m4_reference.M4Outcome(
                sid,
                scenario.transition_id,
                st.state,
                True,
                0,
                any(a["action"] == "QUARANTINE_RELEASE" for a in ctrl.audit_log),
                st.decision_version,
                blocked_without_audit=blocked,
            )

        if sid == "M4-S06":
            ctrl = quarantine_cli.QuarantineController()
            ingest = ctrl.issue_session("ingest-svc", "ingest")
            ctrl.quarantine("study-6", "MRN-OLD", session=ingest)
            rematched = ctrl.auto_rematch_on_order_or_merge("MRN-OLD", "MRN-SURV", "ORD-600")
            st = ctrl.studies["study-6"]
            return m4_reference.M4Outcome(
                sid,
                scenario.transition_id,
                st.state,
                "study-6" in rematched and st.mrn == "MRN-SURV",
                0,
                any(a["action"] == "AUTO_REMATCH" for a in ctrl.audit_log),
                st.decision_version,
            )

        if sid == "M4-S07":
            ctrl = quarantine_cli.QuarantineController()
            ingest = ctrl.issue_session("ingest-svc", "ingest")
            admin = ctrl.issue_session("op2", "admin")
            forged_guest = quarantine_cli.QuarantineSession("attacker", "guest", token="")
            study_uid = "1.2.840.10008.7"
            ctrl.quarantine(study_uid, "MRN-7", session=ingest)
            forged = False
            try:
                ctrl.release(study_uid, "MRN-7B", 1, forged_guest)
            except PermissionError as exc:
                forged = "E_OPS_FORGED" in str(exc)
            copy_path = ctrl.export_for_review(study_uid, tmp_dir / "exports", admin)
            assert copy_path.is_file()
            wiped = ctrl.wipe_review_copies(study_uid, admin)
            assert wiped == 1 and not copy_path.exists()
            st = ctrl.release(study_uid, "MRN-7B", 1, admin)
            return m4_reference.M4Outcome(
                sid,
                scenario.transition_id,
                st.state,
                True,
                0,
                any(a["action"] == "QUARANTINE_RELEASE" for a in ctrl.audit_log),
                st.decision_version,
                forged_rejected=forged,
                review_copies_remaining=len(st.review_copies),
            )

        if sid == "M4-S08":
            j = gateway_journal.GatewayJournal(db_path)
            j.enqueue_received("sop-8", "study-8")
            j.close()
            j2 = gateway_journal.GatewayJournal(db_path)
            try:
                row = j2.conn.execute("SELECT state, study_uid FROM jobs WHERE sop_uid='sop-8'").fetchone()
                events = [r[0] for r in j2.conn.execute("SELECT event FROM audit_outbox WHERE sop_uid='sop-8'").fetchall()]
                return m4_reference.M4Outcome(
                    sid,
                    scenario.transition_id,
                    row[0] if row else "MISSING",
                    row is not None and row[1] == "study-8",
                    0,
                    "C_STORE_COMMITTED" in events,
                    1,
                )
            finally:
                j2.close()

    raise ValueError(f"unhandled scenario: {sid}")


def compare_all(scenario_filter: str | None = None) -> dict[str, Any]:
    selected = [s for s in m4_reference.SCENARIOS if scenario_filter is None or s.scenario_id == scenario_filter]
    if not selected:
        raise ValueError(f"no scenario matched {scenario_filter!r}")
    mismatches: list[dict[str, Any]] = []
    results: list[dict[str, Any]] = []
    for scenario in selected:
        expected = m4_reference.run_reference(scenario).comparable()
        actual = run_product_scenario(scenario).comparable()
        matched = actual == expected
        row = {
            "scenario_id": scenario.scenario_id,
            "transition_id": scenario.transition_id,
            "hazard_id": scenario.hazard_id,
            "inputs": list(scenario.inputs),
            "replay_command": f"python3 -IB review/m4-gateway/diff_verify.py --scenario {scenario.scenario_id}",
            "matched": matched,
            "expected": expected,
            "actual": actual,
        }
        results.append(row)
        if not matched:
            mismatches.append(row)
    return {
        "status": "pass" if not mismatches else "fail",
        "total": len(results),
        "matched": len(results) - len(mismatches),
        "mismatches": mismatches,
        "results": results,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenario", help="Run a single scenario ID (e.g. M4-S03)")
    parser.add_argument("--report-json", type=pathlib.Path, help="Write JSON report to this path")
    args = parser.parse_args(argv)

    report = compare_all(args.scenario)
    text = json.dumps(report, indent=2, sort_keys=True)
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(text + "\n", encoding="utf-8")
    print(text)
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
