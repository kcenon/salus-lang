#!/usr/bin/env python3
"""Compare two M2 ADT A01 observation captures (format m2-a01-v1).

Usage: python3 compare.py reference.json candidate.json

Exit 0: {"status": "equivalent", "differences": []}
Exit 1: {"status": "different", "differences": [sections in order acks, patients, audit]}
Exit 2: {"status": "incomparable", "reason": "<fixed code>"}

Reports never contain payload values, identifiers or paths.
"""

import argparse
import datetime
import json
import re
import sys
from decimal import Decimal, InvalidOperation

FORMAT = "m2-a01-v1"
TOP_FIELDS = {"format", "scenario", "inputs", "boundary", "acks", "patients", "audit"}
BOUNDARY_FIELDS = {"input_closed", "in_flight", "pending"}
PENDING_FIELDS = {"work", "fhir", "audit"}
AUDIT_FIELDS = {"record_id", "recorded_at", "body"}
ACK_CODES = {"AA", "AE", "AR"}
SECTIONS = ("acks", "patients", "audit")

# Reason codes, in priority order (used to pick a symmetric result).
INVALID_INPUT = "invalid_input"
MALFORMED = "malformed_capture"
NOT_QUIESCENT = "not_quiescent"
INVALID_DUPLICATE = "invalid_duplicate"
INVALID_REFERENCE = "invalid_reference"
SCENARIO_MISMATCH = "scenario_mismatch"
INPUTS_MISMATCH = "inputs_mismatch"
PRIORITY = [INVALID_INPUT, MALFORMED, NOT_QUIESCENT, INVALID_DUPLICATE, INVALID_REFERENCE]

UTC_RE = re.compile(
    r"([0-9]{4})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2})(?:\.([0-9]{1,6}))?Z"
)
FHIR_ID_RE = re.compile(r"[A-Za-z0-9.\-]{1,64}")
PATIENT_PREFIX = "Patient/"
GENERATED = "generated"


class Incomparable(Exception):
    def __init__(self, reason):
        super().__init__(reason)
        self.reason = reason


def _pairs_hook(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise Incomparable(INVALID_INPUT)
        obj[key] = value
    return obj


def _reject_constant(_name):
    raise Incomparable(INVALID_INPUT)


def _check_unicode(value):
    """Iteratively reject strings that are not encodable as UTF-8 (lone surrogates)."""
    stack = [value]
    while stack:
        item = stack.pop()
        if isinstance(item, str):
            try:
                item.encode("utf-8")
            except UnicodeEncodeError:
                raise Incomparable(INVALID_INPUT) from None
        elif isinstance(item, list):
            stack.extend(item)
        elif isinstance(item, dict):
            stack.extend(item.keys())
            stack.extend(item.values())


def load_capture(path):
    try:
        with open(path, "rb") as handle:
            return parse_json(handle.read())
    except OSError:
        raise Incomparable(INVALID_INPUT) from None


def parse_json(raw):
    try:
        data = json.loads(
            raw.decode("utf-8", errors="strict"),
            object_pairs_hook=_pairs_hook,
            parse_float=Decimal,
            parse_int=int,
            parse_constant=_reject_constant,
        )
    except (UnicodeError, ValueError, InvalidOperation, RecursionError):
        raise Incomparable(INVALID_INPUT) from None
    _check_unicode(data)
    return data


def exact_json(value, depth=0):
    """Format a human-readable capture without rounding numbers from external sinks."""
    if isinstance(value, Decimal):
        return str(value)
    if isinstance(value, dict):
        opening, closing = "{", "}"
        fields = [json.dumps(key) + ": " + exact_json(item, depth + 1) for key, item in value.items()]
    elif isinstance(value, list):
        opening, closing = "[", "]"
        fields = [exact_json(item, depth + 1) for item in value]
    else:
        return json.dumps(value, ensure_ascii=False, allow_nan=False)
    if not fields:
        return opening + closing
    indent = "\n" + "  " * depth
    child_indent = indent + "  "
    return opening + child_indent + ("," + child_indent).join(fields) + indent + closing


def is_nonempty_str(value):
    return isinstance(value, str) and value != ""


def is_utc(value):
    if not isinstance(value, str):
        return False
    match = UTC_RE.fullmatch(value)
    if not match:
        return False
    year, month, day, hour, minute, second = (int(g) for g in match.groups()[:6])
    try:
        datetime.datetime(year, month, day, hour, minute, second)
    except ValueError:
        return False
    return True


def is_fhir_id(value):
    return isinstance(value, str) and FHIR_ID_RE.fullmatch(value) is not None


def canon(value, patient_ids=None):
    """Type-tagged canonical form. With patient_ids, resolve local Patient references.

    Numbers (int or Decimal) compare exactly by mathematical value; bools are separate.
    """
    if value is None:
        return ("null",)
    if isinstance(value, bool):
        return ("bool", value)
    if isinstance(value, (int, Decimal)):
        return ("num", value)
    if isinstance(value, str):
        return ("str", value)
    if isinstance(value, list):
        return ("arr", tuple(canon(item, patient_ids) for item in value))
    if isinstance(value, dict):
        items = []
        for key in sorted(value):
            item = value[key]
            if (
                patient_ids is not None
                and key == "reference"
                and isinstance(item, str)
                and item.startswith(PATIENT_PREFIX)
            ):
                items.append((key, ("patient_ref", resolve_patient(item, patient_ids))))
            else:
                items.append((key, canon(item, patient_ids)))
        return ("obj", tuple(items))
    raise Incomparable(MALFORMED)


def resolve_patient(reference, patient_ids):
    raw_id = reference[len(PATIENT_PREFIX):]
    if not is_fhir_id(raw_id) or raw_id not in patient_ids:
        raise Incomparable(INVALID_REFERENCE)
    return patient_ids[raw_id]


def check_structure(cap):
    """Shape checks only; raises malformed_capture."""
    def require(condition):
        if not condition:
            raise Incomparable(MALFORMED)

    def is_json_int(value):
        return type(value) is int

    require(isinstance(cap, dict) and set(cap) == TOP_FIELDS)
    require(cap["format"] == FORMAT)
    require(is_nonempty_str(cap["scenario"]))
    inputs = cap["inputs"]
    require(isinstance(inputs, list) and len(inputs) > 0)
    require(all(is_nonempty_str(item) for item in inputs))

    boundary = cap["boundary"]
    require(isinstance(boundary, dict) and set(boundary) == BOUNDARY_FIELDS)
    require(isinstance(boundary["input_closed"], bool))
    require(is_json_int(boundary["in_flight"]))
    pending = boundary["pending"]
    require(isinstance(pending, dict) and set(pending) == PENDING_FIELDS)
    require(all(is_json_int(pending[key]) for key in PENDING_FIELDS))

    acks = cap["acks"]
    require(isinstance(acks, list))
    for ack in acks:
        require(isinstance(ack, dict))
        require(is_nonempty_str(ack.get("MSH-10")))
        require(is_utc(ack.get("MSH-7")))
        require(isinstance(ack.get("MSA-1"), str) and ack["MSA-1"] in ACK_CODES)
        require(is_nonempty_str(ack.get("MSA-2")))

    patients = cap["patients"]
    require(isinstance(patients, dict))
    for key, resource in patients.items():
        require(key != "")
        require(isinstance(resource, dict))
        require(resource.get("resourceType") == "Patient")
        require(is_fhir_id(resource.get("id")))
        if "meta" in resource:
            meta = resource["meta"]
            require(isinstance(meta, dict))
            if "versionId" in meta:
                require(is_fhir_id(meta["versionId"]))
            if "lastUpdated" in meta:
                require(is_utc(meta["lastUpdated"]))

    audit = cap["audit"]
    require(isinstance(audit, list))
    for row in audit:
        require(isinstance(row, dict) and set(row) == AUDIT_FIELDS)
        require(is_nonempty_str(row["record_id"]))
        require(is_utc(row["recorded_at"]))
        require(isinstance(row["body"], dict))


def check_quiescent(cap):
    boundary = cap["boundary"]
    pending = boundary["pending"]
    if boundary["input_closed"] is not True:
        raise Incomparable(NOT_QUIESCENT)
    if boundary["in_flight"] != 0 or any(pending[key] != 0 for key in PENDING_FIELDS):
        raise Incomparable(NOT_QUIESCENT)


def patient_id_map(cap):
    ids = {}
    for key, resource in cap["patients"].items():
        raw_id = resource["id"]
        if raw_id in ids:
            raise Incomparable(INVALID_DUPLICATE)
        ids[raw_id] = key
    return ids


def distinct_audit(cap):
    """Deduplicate by record_id, preserving first observed order."""
    seen = {}
    rows = []
    for row in cap["audit"]:
        raw = canon(row)
        record_id = row["record_id"]
        if record_id in seen:
            if seen[record_id] != raw:
                raise Incomparable(INVALID_DUPLICATE)
            continue
        seen[record_id] = raw
        rows.append(row)
    return rows


def normalize_acks(acks):
    aliases = {}
    result = []
    for ack in acks:
        msg_id = ack["MSH-10"]
        if msg_id not in aliases:
            aliases[msg_id] = len(aliases)
        items = []
        for key in sorted(ack):
            if key == "MSH-7":
                items.append((key, ("generated", "timestamp")))
            elif key == "MSH-10":
                items.append((key, ("ack_id", aliases[msg_id])))
            else:
                items.append((key, canon(ack[key])))
        result.append(("obj", tuple(items)))
    return tuple(result)


def normalize_patient(resource, patient_ids):
    resource = dict(resource)
    resource["id"] = GENERATED
    if "meta" in resource:
        meta = dict(resource["meta"])
        for key in ("versionId", "lastUpdated"):
            if key in meta:
                meta[key] = GENERATED
        resource["meta"] = meta
    return canon(resource, patient_ids)


def analyze(cap):
    """Validate one capture and return its normalized sections."""
    check_structure(cap)
    check_quiescent(cap)
    patient_ids = patient_id_map(cap)
    rows = distinct_audit(cap)
    patients = tuple(
        (key, normalize_patient(cap["patients"][key], patient_ids))
        for key in sorted(cap["patients"])
    )
    audit = tuple(canon(row["body"], patient_ids) for row in rows)
    return {
        "scenario": cap["scenario"],
        "inputs": tuple(cap["inputs"]),
        "acks": normalize_acks(cap["acks"]),
        "patients": patients,
        "audit": audit,
    }


def evaluate(path):
    try:
        return analyze(load_capture(path)), None
    except Incomparable as exc:
        return None, exc.reason
    except RecursionError:
        return None, INVALID_INPUT


def compare(ref_path, cand_path):
    ref, ref_reason = evaluate(ref_path)
    cand, cand_reason = evaluate(cand_path)
    reasons = [r for r in (ref_reason, cand_reason) if r is not None]
    if reasons:
        return 2, {"status": "incomparable", "reason": min(reasons, key=PRIORITY.index)}
    if ref["scenario"] != cand["scenario"]:
        return 2, {"status": "incomparable", "reason": SCENARIO_MISMATCH}
    if ref["inputs"] != cand["inputs"]:
        return 2, {"status": "incomparable", "reason": INPUTS_MISMATCH}
    try:
        differences = [name for name in SECTIONS if ref[name] != cand[name]]
    except RecursionError:
        return 2, {"status": "incomparable", "reason": INVALID_INPUT}
    if differences:
        return 1, {"status": "different", "differences": differences}
    return 0, {"status": "equivalent", "differences": []}


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Compare two m2-a01-v1 observation captures."
    )
    parser.add_argument("reference", help="capture from the reference run")
    parser.add_argument("candidate", help="capture from the candidate run")
    args = parser.parse_args(argv)
    code, report = compare(args.reference, args.candidate)
    print(json.dumps(report))
    return code


if __name__ == "__main__":
    sys.exit(main())
