#!/usr/bin/env python3
"""Verify the registered synthetic A01 messages over local pipes or TCP and FHIR R4."""

import argparse
import asyncio
import datetime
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


TCP_FAILURE = {3: "fhir_unavailable", 4: "not_quiescent", 5: "journal_in_use",
               6: "journal_mismatch", 7: "journal_invalid", 8: "fhir_state_mismatch"}


async def exchange(command, directory, messages, tcp=False, crash=False):
    try:
        proc = await asyncio.create_subprocess_exec(
            *map(str, command), cwd=directory, stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE, stderr=subprocess.DEVNULL, start_new_session=True, limit=1 << 20)
    except OSError:
        raise compare.Incomparable("processor_unavailable") from None
    finished = False
    tcp_writer = None
    try:
        acks = []
        reader, writer = proc.stdout, proc.stdin
        if tcp:
            ready = await proc.stdout.readline()
            if not re.fullmatch(rb"READY [0-9]{1,5}\n", ready):
                if not ready:
                    raise compare.Incomparable(TCP_FAILURE.get(await proc.wait(), "processor_failed"))
                raise compare.Incomparable("processor_failed")
            reader, tcp_writer = await asyncio.open_connection("127.0.0.1", int(ready.split()[1]), limit=1 << 20)
            writer = tcp_writer
        for message in messages:
            writer.write(START + message.encode("utf-8") + END)
            await writer.drain()
            frame = await reader.readuntil(END)
            acks.append(parse_ack(frame, message))
        if crash:
            # Leave the TCP connection and control pipe open until SIGKILL.
            # This process cannot publish observations or run shutdown hooks.
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                raise compare.Incomparable("processor_failed") from None
            await proc.communicate()
            if proc.returncode != -signal.SIGKILL:
                raise compare.Incomparable("processor_failed")
            finished = True
            return acks
        writer.write_eof()
        if await reader.read(1):
            raise compare.Incomparable("extra_ack")
        if tcp:
            proc.stdin.close()  # close the control pipe after the TCP listener finished the connection
            if await proc.stdout.read(1):
                raise compare.Incomparable("processor_failed")
        status = await proc.wait()
        if status:
            raise compare.Incomparable(TCP_FAILURE.get(status, "processor_failed") if tcp else "processor_failed")
        finished = True
        return acks
    except asyncio.IncompleteReadError as exc:
        raise compare.Incomparable("invalid_ack" if exc.partial else "missing_ack") from None
    except asyncio.LimitOverrunError:
        raise compare.Incomparable("invalid_ack") from None
    except (BrokenPipeError, ConnectionResetError):
        raise compare.Incomparable("processor_failed") from None
    finally:
        if tcp_writer is not None:
            tcp_writer.close()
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
    if build.returncode or not binary.is_file() or not os.access(binary, os.X_OK):
        raise compare.Incomparable("build_failed")
    return binary


ENGINES = ("rust", "ast", "mir", "native")


def processor_command(engine, args, work, sinks):
    if engine == "rust":
        processor = args.processor.absolute() if args.processor else build_processor(work)
        if not processor.is_file() or not os.access(processor, os.X_OK):
            raise compare.Incomparable("processor_unavailable")
        if args.fhir_base is None:
            return [processor, sinks]
        worker = [processor, "--worker"]
    else:
        worker = salus_worker(engine, args.salus.absolute(), work)
    if args.fhir_base is not None:
        from tcp_transport import worker_identity
        journal = work / "receiver.sqlite3"
        if args.state_dir is not None:
            state_dir = args.state_dir.absolute()
            directory = state_dir / args.case
            try:
                state_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
                directory.mkdir(mode=0o700, exist_ok=True)
            except OSError:
                raise compare.Incomparable("journal_invalid") from None
            journal = directory / (engine + ".sqlite3")
        scope = worker_identity([engine, HERE / "examples" / CASES[args.case]])
        return [sys.executable, "-IB", HERE / "tcp_transport.py", "--journal", journal, "--scope", scope,
                sinks, args.fhir_base, str(args.timeout), *worker]
    return [sys.executable, "-IB", HERE / "salus_transport.py", sinks, *worker]


def salus_worker(engine, compiler, work):
    source = HERE / "admission.sal"
    if engine == "native":
        binary = work / "admission"
        try:
            build = subprocess.run([compiler, "build", "-o", binary, source],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
        except OSError:
            raise compare.Incomparable("salus_unavailable") from None
        except subprocess.TimeoutExpired:
            raise compare.Incomparable("build_failed") from None
        if build.returncode or not binary.is_file() or not os.access(binary, os.X_OK):
            raise compare.Incomparable("build_failed")
        return [binary]
    if not compiler.is_file() or not os.access(compiler, os.X_OK):
        raise compare.Incomparable("salus_unavailable")
    return [compiler, "run", "--engine", engine, source]


async def exchange_scenario(command, sinks, messages, args):
    if args.restart_after is None:
        return await exchange(command, sinks, messages, args.fhir_base is not None)
    split = args.restart_after
    first = await exchange(command, sinks, messages[:split], tcp=True, crash=True)
    return first + await exchange(command, sinks, messages[split:], tcp=True)


def observe(engine, args, root, expected, expected_path):
    work = root / engine
    sinks = work / "observations"
    sinks.mkdir(parents=True)
    command = processor_command(engine, args, work, sinks)
    messages = expected["inputs"]
    try:
        acks = asyncio.run(asyncio.wait_for(exchange_scenario(command, sinks, messages, args), args.timeout))
    except asyncio.TimeoutError:
        raise compare.Incomparable("processor_timeout") from None
    if not all((sinks / name).is_file() for name in ("patients.json", "audit.json")):
        raise compare.Incomparable("invalid_input")
    patients = patient_table(compare.load_capture(sinks / "patients.json"))
    audit = compare.load_capture(sinks / "audit.json")
    # EOF, a closed ACK stream, successful process exit and both final stores
    # establish the observation boundary for these synchronous processors.
    capture = {"format": compare.FORMAT, "scenario": args.case, "inputs": messages,
               "boundary": {"input_closed": True, "in_flight": 0, "pending": {"work": 0, "fhir": 0, "audit": 0}},
               "acks": acks, "patients": patients, "audit": audit}
    actual = root / (engine + ".json")
    actual.write_text(compare.exact_json(capture) + "\n", encoding="utf-8")
    return compare.compare(expected_path, actual)


def publish(output, root, engines):
    try:
        if len(engines) == 1:
            os.link(root / (engines[0] + ".json"), output)
            return
        output.mkdir(mode=0o700)
    except FileExistsError:
        raise compare.Incomparable("output_exists") from None
    created = []
    try:
        for engine in engines:
            name = engine + ".json"
            os.link(root / name, output / name)
            created.append(output / name)
    except OSError:
        for path in created:
            path.unlink()
        output.rmdir()
        raise


def rehearse(args):
    expected_path = HERE / "examples" / CASES[args.case]
    expected = compare.load_capture(expected_path)
    compare.analyze(expected)
    if expected["scenario"] != args.case:
        raise compare.Incomparable("scenario_mismatch")
    if args.restart_after is not None and not 1 <= args.restart_after <= len(expected["inputs"]):
        raise compare.Incomparable("invalid_restart")
    engines = ENGINES if args.engine == "all" else (args.engine,)
    with tempfile.TemporaryDirectory(dir=args.output.parent if args.output else None) as scratch:
        root = Path(scratch).resolve()
        results = {}
        for engine in engines:
            try:
                results[engine] = observe(engine, args, root, expected, expected_path)
            except compare.Incomparable as exc:
                results[engine] = 2, {"status": "incomparable", "reason": exc.reason}
            except (OSError, RecursionError):
                results[engine] = 2, {"status": "incomparable", "reason": "invalid_input"}
        code, report = results[engines[0]]
        if args.engine == "all":
            code = max(result[0] for result in results.values())
            pairs = {}
            for engine in ENGINES[1:]:
                if results["rust"][0] == 2 or results[engine][0] == 2:
                    pairs[engine] = {"status": "incomparable", "reason": "capture_unavailable"}
                else:
                    pair_code, pairs[engine] = compare.compare(root / "rust.json", root / (engine + ".json"))
                    code = max(code, pair_code)
            report = {"status": ("equivalent", "different", "incomparable")[code],
                      "expected": {engine: result[1] for engine, result in results.items()},
                      "against_rust": pairs}
        if args.output and code != 2:
            publish(args.output, root, engines)
        return code, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=tuple(CASES), default="retry-and-rejection")
    parser.add_argument("--engine", choices=(*ENGINES, "all"), default="rust",
                        help="run Rust, a Salus engine, or all four with differential comparison")
    parser.add_argument("--salus", type=Path, default=HERE.parents[1] / "compiler/prototype/build/salus",
                        help="path to the Salus compiler for the AST, MIR and native engines")
    parser.add_argument("--processor", type=Path, help="use this Rust executable (TCP mode invokes it with --worker)")
    parser.add_argument("--fhir-base", metavar="LOOPBACK_URL",
                        help="use a TCP MLLP listener and a dedicated local FHIR R4 test server")
    parser.add_argument("--state-dir", type=Path,
                        help="keep separate SQLite journals for each TCP scenario and engine across invocations")
    parser.add_argument("--restart-after", type=int, metavar="N",
                        help="kill the TCP receiver after the Nth ACK, then resume its journal in a fresh process")
    parser.add_argument("--output", type=Path, help="new capture file, or a new directory of four captures with --engine all")
    parser.add_argument("--timeout", type=float, default=10, help="maximum seconds for the complete scenario, including EOF")
    args = parser.parse_args()
    if args.processor and args.engine not in ("rust", "all"):
        parser.error("--processor selects the Rust/reference executable for --engine rust or all")
    if (args.state_dir is not None or args.restart_after is not None) and args.fhir_base is None:
        parser.error("--state-dir and --restart-after use TCP and require --fhir-base")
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
