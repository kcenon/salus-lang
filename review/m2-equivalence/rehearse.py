#!/usr/bin/env python3
"""Send the registered synthetic messages to a local process and verify its observations."""

import argparse
import asyncio
import datetime
from decimal import Decimal
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import compare

CASES = {"training-admission": "reference.json", "retry-and-rejection": "retry-and-rejection.json"}
# Test identities declared independently of the processor's generated resource IDs.
PATIENT_KEYS = {"TEST-001": "case-a", "TEST-002": "case-b", "TEST-003": "case-c", "TEST-004": "case-d"}
PATIENT_SYSTEM = "urn:salus:example:patient"
START, END = b"\x0b", b"\x1c\r"


def utc_timestamp(raw):
    if not re.fullmatch(r"[0-9]{14}(?:\.[0-9]{1,4})?[+-][0-9]{4}", raw):
        raise compare.Incomparable("invalid_ack")
    pattern = "%Y%m%d%H%M%S" + (".%f" if "." in raw else "") + "%z"
    try:
        timestamp = datetime.datetime.strptime(raw, pattern).astimezone(datetime.timezone.utc)
    except (ValueError, OverflowError):
        raise compare.Incomparable("invalid_ack") from None
    return timestamp.isoformat().replace("+00:00", "Z")


def parse_ack(frame, request):
    payload = frame[1:-len(END)]
    if not frame.startswith(START) or not re.fullmatch(rb"[ -~\r]+\r", payload):
        raise compare.Incomparable("invalid_ack")
    rows = [row.split("|") for row in payload[:-1].decode("ascii").split("\r")]
    if len(rows) not in (2, 3):
        raise compare.Incomparable("invalid_ack")
    msh, msa = rows[:2]
    if (len(msh) != 12 or msh[:2] != ["MSH", "^~\\&"] or msh[7] or msh[11] != "2.5.1"
            or len(msa) != 3 or msa[0] != "MSA"):
        raise compare.Incomparable("invalid_ack")
    sender = request.partition("\r")[0].split("|")
    if msh[2:6] != sender[4:6] + sender[2:4]:
        raise compare.Incomparable("ack_route")
    ack = {"MSH-7": utc_timestamp(msh[6]), "MSH-9": msh[8], "MSH-10": msh[9],
           "MSH-11": msh[10], "MSA-1": msa[1], "MSA-2": msa[2]}
    if len(rows) == 3:
        err = rows[2]
        if len(err) != 4 or err[:3] != ["ERR", "", ""] or not err[3]:
            raise compare.Incomparable("invalid_ack")
        ack["ERR-3"] = err[3]
    return ack


async def exchange(processor, directory, messages):
    try:
        proc = await asyncio.create_subprocess_exec(
            str(processor), str(directory), cwd=directory, stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE, stderr=subprocess.DEVNULL, start_new_session=True, limit=1 << 20)
    except OSError:
        raise compare.Incomparable("processor_unavailable") from None
    finished = False
    try:
        acks = []
        for message in messages:
            proc.stdin.write(START + message.encode("utf-8") + END)
            await proc.stdin.drain()
            frame = await proc.stdout.readuntil(END)
            acks.append(parse_ack(frame, message))
        proc.stdin.close()
        if await proc.stdout.read(1):
            raise compare.Incomparable("extra_ack")
        if await proc.wait() != 0:
            raise compare.Incomparable("processor_failed")
        finished = True
        return acks
    except asyncio.IncompleteReadError as exc:
        raise compare.Incomparable("invalid_ack" if exc.partial else "missing_ack") from None
    except asyncio.LimitOverrunError:
        raise compare.Incomparable("invalid_ack") from None
    except (BrokenPipeError, ConnectionResetError):
        raise compare.Incomparable("processor_failed") from None
    finally:
        if not finished:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            await proc.communicate()


def patient_table(resources):
    if not isinstance(resources, list):
        raise compare.Incomparable("patient_mapping")
    result = {}
    for resource in resources:
        identifiers = resource.get("identifier") if isinstance(resource, dict) else None
        if not isinstance(identifiers, list):
            raise compare.Incomparable("patient_mapping")
        values = [item.get("value") for item in identifiers
                  if isinstance(item, dict) and item.get("system") == PATIENT_SYSTEM]
        if len(values) != 1 or not isinstance(values[0], str) or values[0] not in PATIENT_KEYS:
            raise compare.Incomparable("patient_mapping")
        key = PATIENT_KEYS[values[0]]
        if key in result:
            raise compare.Incomparable("invalid_duplicate")
        result[key] = resource
    return result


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


def build_processor(directory):
    compiler = shutil.which("rustc")
    if not compiler:
        raise compare.Incomparable("rustc_unavailable")
    binary = directory / "a01-processor"
    try:
        build = subprocess.run([compiler, "--edition=2021", str(HERE / "processor.rs"), "-o", str(binary)],
                               capture_output=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        raise compare.Incomparable("build_failed") from None
    if build.returncode:
        raise compare.Incomparable("build_failed")
    return binary


def rehearse(args):
    expected_path = HERE / "examples" / CASES[args.case]
    expected = compare.load_capture(expected_path)
    compare.analyze(expected)
    if expected["scenario"] != args.case:
        raise compare.Incomparable("scenario_mismatch")
    # Stage on the destination filesystem so an optional capture can be published atomically.
    with tempfile.TemporaryDirectory(dir=args.output.parent if args.output else None) as scratch:
        work = Path(scratch).resolve()
        processor = args.processor.absolute() if args.processor else build_processor(work)
        sinks = work / "observations"
        sinks.mkdir()
        messages = expected["inputs"]
        try:
            acks = asyncio.run(asyncio.wait_for(exchange(processor, sinks, messages), args.timeout))
        except asyncio.TimeoutError:
            raise compare.Incomparable("processor_timeout") from None
        if not all((sinks / name).is_file() for name in ("patients.json", "audit.json")):
            raise compare.Incomparable("invalid_input")
        patients = patient_table(compare.load_capture(sinks / "patients.json"))
        audit = compare.load_capture(sinks / "audit.json")
        # The synchronous process has consumed EOF, closed ACK output, exited successfully
        # and published both final sinks. No worker or queue survives this boundary.
        capture = {"format": compare.FORMAT, "scenario": args.case, "inputs": messages,
                   "boundary": {"input_closed": True, "in_flight": 0, "pending": {"work": 0, "fhir": 0, "audit": 0}},
                   "acks": acks, "patients": patients, "audit": audit}
        actual = work / "observed.json"
        actual.write_text(exact_json(capture) + "\n", encoding="utf-8")
        code, report = compare.compare(expected_path, actual)
        if args.output and code in (0, 1):
            try:
                os.link(actual, args.output)
            except FileExistsError:
                raise compare.Incomparable("output_exists") from None
        return code, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=tuple(CASES), default="retry-and-rejection")
    parser.add_argument("--processor", type=Path, help="use this executable in place of the bundled Rust processor")
    parser.add_argument("--output", type=Path, help="write the complete observed capture to a new file")
    parser.add_argument("--timeout", type=float, default=10, help="maximum seconds for the complete scenario, including EOF")
    args = parser.parse_args()
    if not (math.isfinite(args.timeout) and args.timeout > 0):
        parser.error("--timeout must be a finite positive number")
    try:
        code, report = rehearse(args)
    except compare.Incomparable as exc:
        code, report = 2, {"status": "incomparable", "reason": exc.reason}
    except (OSError, RecursionError):
        code, report = 2, {"status": "incomparable", "reason": "invalid_input"}
    print(json.dumps(report))
    return code


if __name__ == "__main__":
    sys.exit(main())
