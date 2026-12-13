#!/usr/bin/env python3
"""#24: Persistent SQLite work journal and crash-recovery pipeline for the imaging gateway (CL-28, CL-29)."""

from pathlib import Path
import sqlite3
from typing import Callable


class GatewayJournal:
    """Durable state machine matching spec/gateway-transitions.md across crash/restart boundaries."""

    def __init__(self, db_path: Path) -> None:
        self.db_path = db_path
        self.conn = sqlite3.connect(str(db_path))
        self.conn.execute("PRAGMA journal_mode=WAL")
        self.conn.execute("PRAGMA synchronous=FULL")
        self.conn.execute(
            """CREATE TABLE IF NOT EXISTS jobs (
                sop_uid TEXT PRIMARY KEY,
                study_uid TEXT NOT NULL,
                state TEXT NOT NULL,
                decision_version INTEGER NOT NULL DEFAULT 1,
                fhir_registered INTEGER NOT NULL DEFAULT 0,
                uncertain INTEGER NOT NULL DEFAULT 0
            )"""
        )
        self.conn.execute(
            """CREATE TABLE IF NOT EXISTS audit_outbox (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                sop_uid TEXT NOT NULL,
                event TEXT NOT NULL,
                flushed INTEGER NOT NULL DEFAULT 0
            )"""
        )
        self.conn.commit()

    def close(self) -> None:
        self.conn.close()

    def enqueue_received(self, sop_uid: str, study_uid: str) -> None:
        with self.conn:
            self.conn.execute(
                "INSERT OR IGNORE INTO jobs (sop_uid, study_uid, state) VALUES (?, ?, 'RECEIVED')",
                (sop_uid, study_uid),
            )
            self.conn.execute(
                "INSERT INTO audit_outbox (sop_uid, event) VALUES (?, 'C_STORE_COMMITTED')",
                (sop_uid,),
            )

    def process_job(
        self,
        sop_uid: str,
        register_fhir: Callable[[str], bool],
        crash_after_fhir: bool = False,
    ) -> str:
        row = self.conn.execute(
            "SELECT state, fhir_registered FROM jobs WHERE sop_uid = ?", (sop_uid,)
        ).fetchone()
        if row is None:
            raise KeyError(f"unknown job {sop_uid}")
        state, registered = row
        if state == "DONE":
            return "DONE"

        # Commit intent before external FHIR call
        with self.conn:
            self.conn.execute("UPDATE jobs SET state = 'REGISTERING' WHERE sop_uid = ?", (sop_uid,))
            self.conn.execute("INSERT INTO audit_outbox (sop_uid, event) VALUES (?, 'REGISTER_START')", (sop_uid,))

        if not registered:
            try:
                ok = register_fhir(sop_uid)
            except TimeoutError:
                with self.conn:
                    self.conn.execute(
                        "UPDATE jobs SET state = 'UNCERTAIN', uncertain = 1 WHERE sop_uid = ?", (sop_uid,)
                    )
                    self.conn.execute(
                        "INSERT INTO audit_outbox (sop_uid, event) VALUES (?, 'REGISTER_UNCERTAIN')", (sop_uid,)
                    )
                return "UNCERTAIN"
            if not ok:
                with self.conn:
                    self.conn.execute("UPDATE jobs SET state = 'QUARANTINED' WHERE sop_uid = ?", (sop_uid,))
                return "QUARANTINED"

        if crash_after_fhir:
            # Simulate hard process kill after external side effect before local DONE commit
            raise SystemExit(99)

        with self.conn:
            self.conn.execute(
                "UPDATE jobs SET state = 'DONE', fhir_registered = 1, uncertain = 0 WHERE sop_uid = ?", (sop_uid,)
            )
            self.conn.execute("INSERT INTO audit_outbox (sop_uid, event) VALUES (?, 'REGISTER_DONE')", (sop_uid,))
        return "DONE"

    def recover_in_flight(self, check_fhir_exists: Callable[[str], bool]) -> list[str]:
        """On worker restart (E6), reconcile any REGISTERING/UNCERTAIN jobs without duplicate FHIR writes."""
        recovered: list[str] = []
        rows = self.conn.execute(
            "SELECT sop_uid FROM jobs WHERE state IN ('REGISTERING', 'UNCERTAIN')"
        ).fetchall()
        for (sop_uid,) in rows:
            if check_fhir_exists(sop_uid):
                with self.conn:
                    self.conn.execute(
                        "UPDATE jobs SET state = 'DONE', fhir_registered = 1, uncertain = 0 WHERE sop_uid = ?",
                        (sop_uid,),
                    )
                    self.conn.execute(
                        "INSERT INTO audit_outbox (sop_uid, event) VALUES (?, 'RECOVERED_DONE')", (sop_uid,)
                    )
                recovered.append(sop_uid)
        return recovered
