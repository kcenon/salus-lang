#!/usr/bin/env python3
"""Stage 5-E reference modules for #50 (med.hl7), #51 (med.fhir), and #56 (A01 fault drill)."""

from dataclasses import dataclass, field
from typing import Optional

MLLP_START = b"\x0b"
MLLP_END = b"\x1c\x0d"


def mllp_frame(payload: bytes) -> bytes:
    if MLLP_START in payload or b"\x1c" in payload:
        raise ValueError("E_MLLP_SMUGGLE: embedded MLLP control bytes in outbound payload")
    return MLLP_START + payload + MLLP_END


def mllp_unframe(frame: bytes) -> bytes:
    if not frame.startswith(MLLP_START) or not frame.endswith(MLLP_END):
        raise ValueError("E_MLLP_FRAME: invalid MLLP start/end delimiters")
    payload = frame[len(MLLP_START):-len(MLLP_END)]
    if MLLP_START in payload or b"\x1c" in payload:
        raise ValueError("E_MLLP_SMUGGLE: embedded MLLP framing bytes in payload")
    return payload


@dataclass(frozen=True)
class Hl7Message:
    sending_app: str
    sending_fac: str
    receiving_app: str
    receiving_fac: str
    msg_type: str
    control_id: str
    processing_id: str
    charset: str
    patient_id: Optional[str]


def parse_hl7(raw: bytes) -> Hl7Message:
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError("E_HL7_CHARSET: invalid UTF-8 bytes in HL7 message") from exc
    segs = [s for s in text.split("\r") if s]
    if not segs or not segs[0].startswith("MSH|"):
        raise ValueError("E_HL7_MSH: missing MSH segment")
    msh = segs[0].split("|")
    if len(msh) < 12 or not msh[9]:
        raise ValueError("E_HL7_MSH: incomplete MSH header or missing MSH-10 control ID")
    charset = msh[17] if len(msh) > 17 else ""
    pid_id = None
    for s in segs[1:]:
        if s.startswith("PID|"):
            fields = s.split("|")
            if len(fields) > 3 and fields[3]:
                pid_id = fields[3]
    return Hl7Message(
        sending_app=msh[2], sending_fac=msh[3],
        receiving_app=msh[4], receiving_fac=msh[5],
        msg_type=msh[8], control_id=msh[9],
        processing_id=msh[10], charset=charset, patient_id=pid_id,
    )


def build_ack(msg: Hl7Message, code: str, enhanced: bool = False, reason: str = "") -> bytes:
    # Original mode: AA/AE/AR; Enhanced commit mode: CA/CE/CR
    if enhanced:
        mapping = {"AA": "CA", "AE": "CE", "AR": "CR"}
        code = mapping.get(code, code)
    parts = [p for p in msg.msg_type.split("^") if p]
    trig = parts[1] if len(parts) >= 2 else (parts[0] if parts else "ACK")
    msh = (
        f"MSH|^~\\&|{msg.receiving_app}|{msg.receiving_fac}|{msg.sending_app}|{msg.sending_fac}"
        f"|||ACK^{trig}|ACK-{msg.control_id}|{msg.processing_id}|2.5.1"
    )
    msa = f"MSA|{code}|{msg.control_id}" + (f"|{reason}" if reason else "")
    return (msh + "\r" + msa + "\r").encode("utf-8")


# --- #51: med.fhir R4 client with modifierExtension rejection (CL-22) & lost-response recovery ---

KNOWN_MODIFIER_EXTENSIONS: set[str] = set()


def _check_modifier_value(node: object) -> None:
    if isinstance(node, list):
        for item in node:
            _check_modifier_value(item)
        return
    if not isinstance(node, dict):
        return
    if "modifierExtension" in node:
        exts = node["modifierExtension"]
        if not isinstance(exts, list):
            raise ValueError("E_FHIR_MODIFIER_EXT: malformed non-array modifierExtension (CL-22)")
        for ext in exts:
            if not isinstance(ext, dict):
                raise ValueError("E_FHIR_MODIFIER_EXT: malformed modifierExtension element (CL-22)")
            url = ext.get("url", "")
            if not isinstance(url, str) or url not in KNOWN_MODIFIER_EXTENSIONS:
                raise ValueError(f"E_FHIR_MODIFIER_EXT: unrecognized modifierExtension '{url}' (CL-22)")
    for v in node.values():
        _check_modifier_value(v)


def check_modifier_extensions(resource: dict) -> None:
    if not isinstance(resource, dict):
        raise ValueError("E_FHIR_TYPE: FHIR resource must be a JSON object")
    _check_modifier_value(resource)


class InMemoryFhirR4Server:
    def __init__(self) -> None:
        self.patients: dict[str, dict] = {}
        self.drop_next_response = False
        self._versions: dict[str, int] = {}

    def put_patient(self, pid: str, resource: dict) -> dict:
        check_modifier_extensions(resource)
        next_ver = self._versions.get(pid, 0) + 1
        self._versions[pid] = next_ver
        stored = dict(resource)
        meta = dict(stored.get("meta", {})) if isinstance(stored.get("meta"), dict) else {}
        meta["versionId"] = str(next_ver)
        stored["meta"] = meta
        self.patients[pid] = stored
        if self.drop_next_response:
            self.drop_next_response = False
            raise TimeoutError("simulated HTTP response loss after commit")
        return {"status": 200, "id": pid, "versionId": str(next_ver)}

    def get_patient(self, pid: str) -> Optional[dict]:
        return self.patients.get(pid)


def upsert_patient_with_recovery(server: InMemoryFhirR4Server, pid: str, resource: dict) -> tuple[bool, bool]:
    """Returns (saved, recovered_via_requery)."""
    before = server.get_patient(pid)
    before_ver = int(before.get("meta", {}).get("versionId", "0")) if isinstance(before, dict) else 0
    try:
        server.put_patient(pid, resource)
        return True, False
    except TimeoutError:
        existing = server.get_patient(pid)
        if not isinstance(existing, dict) or existing.get("id") != pid:
            return False, False
        after_ver = int(existing.get("meta", {}).get("versionId", "0"))
        if after_ver <= before_ver:
            return False, False
        for key, val in resource.items():
            if key != "meta" and existing.get(key) != val:
                return False, False
        return True, True


# --- #56: A01 fault-injection drills and demo-only production guard ---

def enforce_demo_only_guard(demo_mode: bool, target_env: str) -> None:
    if demo_mode and target_env.lower() in {"prod", "production", "clinical"}:
        raise PermissionError(f"E_DEMO_GUARD: demo mode is forbidden in '{target_env}' environment")


def process_a01_with_faults(
    raw_mllp: bytes,
    fhir_server: InMemoryFhirR4Server,
    *,
    audit_available: bool = True,
    enhanced_ack: bool = False,
) -> tuple[bytes, str]:
    """Process an MLLP-framed ADT^A01 message and return (mllp_ack_frame, outcome_tag)."""
    payload = mllp_unframe(raw_mllp)
    msg = parse_hl7(payload)
    if not msg.patient_id:
        ack = build_ack(msg, "AE", enhanced=enhanced_ack, reason="ERR-101 Required field missing: PID-3")
        return mllp_frame(ack), "missing_pid3"
    if not audit_available:
        ack = build_ack(msg, "AR", enhanced=enhanced_ack, reason="audit buffer unavailable")
        return mllp_frame(ack), "audit_outage_ar"
    saved, recovered = upsert_patient_with_recovery(
        fhir_server,
        msg.patient_id,
        {"resourceType": "Patient", "id": msg.patient_id, "active": True},
    )
    if not saved:
        ack = build_ack(msg, "AR", enhanced=enhanced_ack, reason="FHIR write failed")
        return mllp_frame(ack), "fhir_failed"
    ack = build_ack(msg, "AA", enhanced=enhanced_ack)
    return mllp_frame(ack), ("recovered_via_requery" if recovered else "committed")
