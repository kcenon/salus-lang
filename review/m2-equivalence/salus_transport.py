#!/usr/bin/env python3
"""실행 가능한 Salus 핸들러를 위한 MLLP 전송과 로컬 트랜잭션 저장소다.

사용법: salus_transport.py EMPTY_DIRECTORY COMMAND [ARG ...]
핸들러는 호출마다 원시 요청 하나를 받으며 ACK와 효과를 제어한다.
"""
import json
from pathlib import Path
import re
import subprocess
import sys


START, END = b"\x0b", b"\x1c\r"
MAX_FRAME = 1 << 20
CONTROL = re.compile(r"[\x00-\x0c\x0e-\x1f\x7f-\x9f]")


def wire_message(payload):
    if not payload.endswith(b"\r") or CONTROL.search(payload.decode("utf-8")):
        raise ValueError("invalid wire text")
    return payload


# 바이트 스트림에서 MLLP 시작·종료 표지를 찾아 프레임을 조립한다. 한 번 읽을 때 프레임 일부 또는 여러 건이 들어올 수 있다.
def frames(stream):
    pending = bytearray()
    search_from = 1
    while chunk := stream.read1(65536):
        pending.extend(chunk)
        while pending:
            if pending[:1] != START:
                raise ValueError("invalid frame start")
            end = pending.find(END[:1], search_from)
            if end < 0:
                if len(pending) > MAX_FRAME + 1:
                    raise ValueError("oversized frame")
                search_from = len(pending)
                break
            if end > MAX_FRAME + 1:
                raise ValueError("oversized frame")
            if end + len(END) > len(pending):
                search_from = end
                break
            if pending[end:end + len(END)] != END:
                raise ValueError("invalid frame end")
            yield wire_message(bytes(pending[1:end]))
            del pending[:end + len(END)]
            search_from = 1
    if pending:
        raise ValueError("unfinished frame")


def write_array(path, rows):
    with path.open("xb") as handle:
        handle.write(b"[")
        for i, row in enumerate(rows):
            if i:
                handle.write(b",")
            handle.write(row)
        handle.write(b"]\n")


class Stores:
    def __init__(self):
        self.values = {}
        self.patients = {}
        self.audit = []

    def lookup(self, key):
        return self.values.get(key, b"")

    def dispatch(self, command, request, ordinal):
        writes, patients, audit = {}, {}, []
        ack = None
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL) as proc:
            try:
                proc.stdin.write(request + b"\n" + str(ordinal).encode("ascii") + b"\n")
                proc.stdin.flush()
                for line in proc.stdout:
                    op, tab, data = line[:-1].partition(b"\t")
                    if not line.endswith(b"\n") or not tab or ack is not None:
                        raise ValueError("invalid handler response")
                    if op == b"GET":
                        if not data or b"\t" in data:
                            raise ValueError("invalid store key")
                        value = writes[data] if data in writes else self.lookup(data)
                        proc.stdin.write(value + b"\n")
                        proc.stdin.flush()
                    elif op == b"PUT":
                        key, sep, value = data.partition(b"\t")
                        if not key or not sep:
                            raise ValueError("invalid store write")
                        writes[key] = value
                    elif op == b"PATIENT":
                        resource = json.loads(data)
                        rid = resource.get("id") if isinstance(resource, dict) else None
                        if not isinstance(rid, str) or not rid:
                            raise ValueError("missing resource id")
                        patients[rid] = data
                    elif op == b"AUDIT":
                        if not isinstance(json.loads(data), dict):
                            raise ValueError("invalid audit row")
                        audit.append(data)
                    elif op == b"ACK":
                        ack = wire_message(data)
                        proc.stdin.close()
                    else:
                        raise ValueError("unknown handler operation")
                if proc.wait() or ack is None:
                    raise ValueError("handler did not finish")
            finally:
                if proc.poll() is None:
                    proc.kill()
        return self.commit(request, writes, patients, audit, ack)

    def commit(self, request, writes, patients, audit, ack):
        self.values.update(writes)
        self.patients.update(patients)
        self.audit.extend(audit)
        return ack


# Salus 처리기와 주고받는 조회·쓰기 요청과 ACK를 연결한다. 전송 계층이 도메인 계산의 기대값을 대신 만들지 않게 한다.
def run(directory, command, source, destination):
    if any(directory.iterdir()):
        raise ValueError("observation directory is in use")
    stores = Stores()
    count = 0
    for count, request in enumerate(frames(source), 1):
        ack = stores.dispatch(command, request, count)
        destination.write(START + ack + END)
        destination.flush()
    if not count:
        raise ValueError("empty stream")
    write_array(directory / "patients.json", stores.patients.values())
    write_array(directory / "audit.json", stores.audit)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit("usage: salus_transport.py EMPTY_DIRECTORY COMMAND [ARG ...]")
    try:
        run(Path(sys.argv[1]), sys.argv[2:], sys.stdin.buffer, sys.stdout.buffer)
    except (OSError, ValueError, RecursionError, subprocess.SubprocessError):
        sys.exit("Salus A01 rehearsal failed")
