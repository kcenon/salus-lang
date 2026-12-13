#!/usr/bin/env python3
"""#22: M2 FHIR reference extension for HL7 ADT A08 (patient update) and A40 (patient merge)."""

from dataclasses import dataclass, field
from typing import Optional


@dataclass
class PatientRecord:
    mrn: str
    issuer: str
    name: str
    active: bool = True
    version: int = 1
    replaced_by: Optional[str] = None


class FhirPatientLedger:
    """Reference ledger implementing A01 admission, A08 update, and A40 merge with E5 version bump."""

    def __init__(self, allowed_issuer: str = "SYNTH^MR") -> None:
        self.allowed_issuer = allowed_issuer
        self.patients: dict[str, PatientRecord] = {}
        self.audit: list[dict] = []

    def resolve_survivor(self, mrn: str) -> Optional[PatientRecord]:
        visited: set[str] = set()
        cur = mrn
        while cur in self.patients:
            if cur in visited:
                raise RuntimeError("E_MERGE_CYCLE: patient merge cycle detected")
            visited.add(cur)
            rec = self.patients[cur]
            if rec.replaced_by is None:
                return rec
            cur = rec.replaced_by
        return None

    def apply_a01(self, mrn: str, issuer: str, name: str) -> PatientRecord:
        if issuer != self.allowed_issuer:
            raise ValueError(f"E_ISSUER: unauthorized issuer '{issuer}'")
        if mrn in self.patients:
            return self.resolve_survivor(mrn)  # type: ignore[return-value]
        rec = PatientRecord(mrn=mrn, issuer=issuer, name=name)
        self.patients[mrn] = rec
        self.audit.append({"event": "ADT_A01", "mrn": mrn, "version": rec.version})
        return rec

    def apply_a08(self, mrn: str, issuer: str, new_name: str) -> PatientRecord:
        if issuer != self.allowed_issuer:
            raise ValueError(f"E_ISSUER: unauthorized issuer '{issuer}'")
        rec = self.resolve_survivor(mrn)
        if rec is None:
            raise KeyError(f"E_A08_UNKNOWN: cannot update unknown patient '{mrn}'")
        rec.name = new_name
        rec.version += 1  # E5 판 올림 (spec/gateway-transitions.md)
        self.audit.append({"event": "ADT_A08", "mrn": rec.mrn, "version": rec.version})
        return rec

    def apply_a40(self, survivor_mrn: str, subsumed_mrn: str, issuer: str) -> PatientRecord:
        if issuer != self.allowed_issuer:
            raise ValueError(f"E_ISSUER: unauthorized issuer '{issuer}'")
        if survivor_mrn == subsumed_mrn:
            raise ValueError("E_A40_SELF: survivor and subsumed MRN must differ")
        survivor = self.resolve_survivor(survivor_mrn)
        subsumed = self.resolve_survivor(subsumed_mrn)
        if survivor is None or subsumed is None:
            raise KeyError("E_A40_UNKNOWN: both survivor and subsumed patients must exist")
        if survivor.mrn == subsumed.mrn:
            return survivor  # idempotent duplicate A40
        subsumed.active = False
        subsumed.replaced_by = survivor.mrn
        subsumed.version += 1
        survivor.version += 1  # E5 판 올림
        self.audit.append({
            "event": "ADT_A40",
            "survivor": survivor.mrn,
            "subsumed": subsumed.mrn,
            "survivor_version": survivor.version,
        })
        return survivor
