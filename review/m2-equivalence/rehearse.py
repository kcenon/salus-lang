#!/usr/bin/env python3
"""등록된 합성 A01 메시지를 로컬 파이프 또는 TCP와 FHIR R4로 검증한다."""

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
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import compare

CASES = {"training-admission": "reference.json", "retry-and-rejection": "retry-and-rejection.json"}
# 프로세서가 생성한 리소스 ID와 독립적으로 선언한 테스트 신원이다.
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


class AckDeadlineExceeded(compare.Incomparable):
    def __init__(self, request_ordinal, phase, elapsed_ns, deadline_ms):
        super().__init__("ack_timeout")
        self.details = {"request_ordinal": request_ordinal, "phase": phase,
                        "elapsed_ns": elapsed_ns, "deadline_ms": deadline_ms}


async def read_timed_ack(reader, message, expected_ack, limit_ms, *, request_ordinal):
    # 호출자가 송신 프레임 전체를 넘긴 뒤 이 시계를 시작한다.
    started = time.monotonic_ns()
    try:
        frame = await asyncio.wait_for(reader.readuntil(END), limit_ms / 1000)
    except asyncio.TimeoutError:
        raise AckDeadlineExceeded(request_ordinal, "frame_wait", time.monotonic_ns() - started, limit_ms) from None
    frame_elapsed_ns = time.monotonic_ns() - started
    ack = parse_ack(frame, message)
    msh = message.partition("\r")[0].split("|")
    if len(msh) <= 9 or not msh[9] or ack["MSA-2"] != msh[9]:
        raise compare.Incomparable("ack_correlation")
    if not ack["MSH-10"] or any(ack.get(key) != expected_ack.get(key)
                                for key in ("MSH-9", "MSH-11", "MSA-1", "ERR-3")):
        raise compare.Incomparable("invalid_ack")
    elapsed_ns = time.monotonic_ns() - started
    # 이벤트 루프가 늦게 깨어나면 타이머 한도를 지난 읽기가 완료될 수 있다.
    limit_ns = limit_ms * 1_000_000
    # 완전한 프레임의 수신 지연과 ACK 검증 완료 지연을 구분한다.
    # 한도를 판정하는 시간에는 두 단계가 모두 포함된다.
    if elapsed_ns > limit_ns:
        if frame_elapsed_ns > limit_ns:
            raise AckDeadlineExceeded(request_ordinal, "frame_wait", frame_elapsed_ns, limit_ms)
        raise AckDeadlineExceeded(request_ordinal, "post_validation", elapsed_ns, limit_ms)
    return ack, elapsed_ns


async def exchange(command, directory, messages, expected_acks, *, elapsed, tcp=False, crash=False,
                   ack_deadline_ms=None, request_offset=0):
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
        for i, message in enumerate(messages):
            writer.write(START + message.encode("utf-8") + END)
            await writer.drain()
            if ack_deadline_ms is None:
                acks.append(parse_ack(await reader.readuntil(END), message))
            else:
                ack, duration = await read_timed_ack(reader, message, expected_acks[i], ack_deadline_ms,
                                                     request_ordinal=request_offset + i + 1)
                acks.append(ack)
                elapsed.append(duration)
        if crash:
            # SIGKILL까지 TCP 연결과 제어 파이프를 열어 둔다.
            # 이 프로세스는 관측 결과를 게시하거나 종료 훅을 실행할 수 없다.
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
            proc.stdin.close()  # TCP 리스너가 연결을 마친 뒤 제어 파이프를 닫는다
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
    elif engine == "native" and args.native_processor:
        processor = args.native_processor.absolute()
        if not processor.is_file() or not os.access(processor, os.X_OK):
            raise compare.Incomparable("processor_unavailable")
        worker = [processor]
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
        trace = ["--trace-receiver"] if args.trace_receiver else []
        return [sys.executable, "-IB", HERE / "tcp_transport.py", "--journal", journal, "--scope", scope,
                *trace, sinks, args.fhir_base, str(args.timeout), *worker]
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


async def exchange_scenario(command, sinks, messages, expected_acks, args, elapsed):
    deadline_ms = args.ack_deadline_ms
    if args.restart_after is None:
        return await exchange(command, sinks, messages, expected_acks, tcp=args.fhir_base is not None,
                              ack_deadline_ms=deadline_ms, elapsed=elapsed)
    split = args.restart_after
    first = await exchange(command, sinks, messages[:split], expected_acks[:split], tcp=True,
                           crash=True, ack_deadline_ms=deadline_ms, elapsed=elapsed)
    last = await exchange(command, sinks, messages[split:], expected_acks[split:], tcp=True,
                          ack_deadline_ms=deadline_ms, request_offset=split, elapsed=elapsed)
    return first + last


# 합성 입력을 처리기에 보내고 즉시 보이는 ACK와 마지막 환자 상태·감사를 같은 실행의 관측 묶음으로 모은다.
def observe(engine, args, root, expected, expected_path, elapsed):
    work = root / engine
    sinks = work / "observations"
    sinks.mkdir(parents=True)
    command = processor_command(engine, args, work, sinks)
    messages = expected["inputs"]
    try:
        scenario = exchange_scenario(command, sinks, messages, expected["acks"], args, elapsed)
        acks = asyncio.run(asyncio.wait_for(scenario, args.timeout))
    except asyncio.TimeoutError:
        raise compare.Incomparable("processor_timeout") from None
    if not all((sinks / name).is_file() for name in ("patients.json", "audit.json")):
        raise compare.Incomparable("invalid_input")
    patients = patient_table(compare.load_capture(sinks / "patients.json"))
    audit = compare.load_capture(sinks / "audit.json")
    # EOF, 닫힌 ACK 스트림, 성공적인 프로세스 종료, 두 최종 저장소가 함께
    # 이 동기식 프로세서들의 관측 경계를 확정한다.
    capture = {"format": compare.FORMAT, "scenario": args.case, "inputs": messages,
               "boundary": {"input_closed": True, "in_flight": 0, "pending": {"work": 0, "fhir": 0, "audit": 0}},
               "acks": acks, "patients": patients, "audit": audit}
    actual = root / (engine + ".json")
    actual.write_text(compare.exact_json(capture) + "\n", encoding="utf-8")
    return compare.compare(expected_path, actual)


# 비교에 필요한 자료를 완성한 뒤 결과로 공개해 중간에 실패한 호출의 일부 출력이 다음 실행에 섞이지 않게 한다.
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


def receiver_phases(work):
    """Group monotonic phase starts by frame, retaining the last partial frame after a timeout."""
    requests = []
    for path in work.glob("receiver-*.events"):
        current = None
        with path.open("rb") as events:
            for line in events:
                # A forced stop may truncate the final line.
                match = re.fullmatch(rb"(\d+) ((?:ordinal|stage|mark_attempt|finish)(?:_locked|_commit)?|"
                                     rb"dispatch|fhir_check|fhir_put|send|sent)\n",
                                     line)
                if not match:
                    continue
                name = match[2].decode("ascii")
                if name == "ordinal":
                    current = {}
                    requests.append(current)
                if current is not None:
                    current[name] = int(match[1])
    return sorted(requests, key=lambda item: item["ordinal"])


def rehearse(args):
    expected_path = HERE / "examples" / CASES[args.case]
    expected = compare.load_capture(expected_path)
    compare.analyze(expected)
    if expected["scenario"] != args.case:
        raise compare.Incomparable("scenario_mismatch")
    if args.ack_deadline_ms is not None and len(expected["acks"]) != len(expected["inputs"]):
        raise compare.Incomparable("invalid_input")
    if args.restart_after is not None and not 1 <= args.restart_after <= len(expected["inputs"]):
        raise compare.Incomparable("invalid_restart")
    engines = ENGINES if args.engine == "all" else (args.engine,)
    with tempfile.TemporaryDirectory(dir=args.output.parent if args.output else None) as scratch:
        root = Path(scratch).resolve()
        results = {}
        # Keep one list per engine across restarts. Only a fully validated ACK enters the list.
        elapsed = {engine: [] for engine in engines}
        for engine in engines:
            try:
                results[engine] = observe(engine, args, root, expected, expected_path, elapsed[engine])
            except compare.Incomparable as exc:
                error = {"status": "incomparable", "reason": exc.reason}
                if isinstance(exc, AckDeadlineExceeded):
                    error["ack_timeout"] = exc.details
                results[engine] = 2, error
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
        if args.ack_deadline_ms is not None and code == 0:
            report["ack_timing"] = {"deadline_ms": args.ack_deadline_ms,
                                    "transport": "tcp" if args.fhir_base is not None else "pipe",
                                    "elapsed_ns": elapsed}
        if args.trace_receiver:
            report["receiver_phases_ns"] = {engine: receiver_phases(root / engine) for engine in engines}
            if code != 0 and args.ack_deadline_ms is not None:
                # Diagnostics only. A failed scenario must never publish success timing.
                report["validated_ack_ns"] = elapsed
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
    parser.add_argument("--native-processor", type=Path,
                        help="use this prebuilt native admission.sal worker")
    parser.add_argument("--fhir-base", metavar="LOOPBACK_URL",
                        help="use a TCP MLLP listener and a dedicated local FHIR R4 test server")
    parser.add_argument("--trace-receiver", action="store_true",
                        help="include TCP receiver phases and validated ACK durations on a timed failure")
    parser.add_argument("--state-dir", type=Path,
                        help="keep separate SQLite journals for each TCP scenario and engine across invocations")
    parser.add_argument("--restart-after", type=int, metavar="N",
                        help="kill the TCP receiver after the Nth ACK, then resume its journal in a fresh process")
    parser.add_argument("--output", type=Path, help="new capture file, or a new directory of four captures with --engine all")
    parser.add_argument("--timeout", type=float, default=10, help="maximum seconds for the complete scenario, including EOF")
    parser.add_argument("--ack-deadline-ms", type=int, metavar="MILLISECONDS",
                        help="bound each ACK after handing off its full MLLP input; report monotonic elapsed ns")
    args = parser.parse_args()
    if args.processor and args.engine not in ("rust", "all"):
        parser.error("--processor selects the Rust/reference executable for --engine rust or all")
    if args.native_processor and args.engine not in ("native", "all"):
        parser.error("--native-processor requires --engine native or all")
    if (args.state_dir is not None or args.restart_after is not None or args.trace_receiver) and args.fhir_base is None:
        parser.error("--state-dir, --restart-after and --trace-receiver use TCP and require --fhir-base")
    if not (math.isfinite(args.timeout) and args.timeout > 0):
        parser.error("--timeout must be a finite positive number")
    if args.ack_deadline_ms is not None:
        try:
            valid_deadline = 0 < args.ack_deadline_ms / 1000 < math.inf
        except OverflowError:
            valid_deadline = False
        if not valid_deadline:
            parser.error("--ack-deadline-ms must be a representable positive integer")
    if sys.stderr.isatty():
        print("Salus M2 A01 synthetic demo. For training and debugging only. Do not use in production.",
              file=sys.stderr, flush=True)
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
