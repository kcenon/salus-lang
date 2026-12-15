#!/usr/bin/env python3
"""로컬 A01 리허설을 위한 단일 리스너 동기식 MLLP/FHIR 경계다."""
import argparse
from contextlib import nullcontext
import datetime
import hashlib
import json
import math
from pathlib import Path
import re
import selectors
import shutil
import socket
import sqlite3
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare
from a01_journal import FinishWriteBusy, Journal, JournalError
from fhir_http import FhirError, Patients, PreexistingPatient
from salus_transport import END, START, Stores, frames, write_array


class FhirStateMismatch(Exception):
    """전용 서버에 이전에 관측된 Patient가 더 이상 없다."""


def worker_identity(parts):
    """불변 워커 입력을 해시한다. 다시 빌드한 네이티브 워커는 새 스크래치 디렉터리에 있을 수 있다."""
    digest = hashlib.sha256()
    for part in parts:
        if isinstance(part, Path):
            item = hashlib.sha256()
            with part.open("rb") as handle:
                for chunk in iter(lambda: handle.read(1 << 20), b""):
                    item.update(chunk)
            value = b"file:" + item.digest()
        else:
            value = b"arg:" + part.encode("utf-8")
        digest.update(len(value).to_bytes(8, "big"))
        digest.update(value)
    return digest.hexdigest()


def command_identity(command):
    executable = shutil.which(command[0])
    if not executable:
        raise OSError("worker unavailable")
    parts = [Path(executable)]
    for argument in command[1:]:
        path = Path(argument)
        parts.append(path if path.is_file() else argument)
    return worker_identity(parts)


class NetworkStores(Stores):
    def __init__(self, fhir, journal):
        self.fhir = fhir
        self.journal = journal
        self.trace = None

    def phase(self, name):
        if self.trace is not None:
            # SIGKILL can end a timed-out trial before the next phase. Never write request data.
            # On macOS with Python 3.9 monotonic_ns() has a different origin after a restart.
            print(time.clock_gettime_ns(time.CLOCK_MONOTONIC), name, file=self.trace, flush=True)

    def lookup(self, key):
        return self.journal.lookup(key)

    def dispatch(self, command, request, ordinal):
        intent = self.journal.find(request)
        if intent is not None:
            return self.deliver(intent)
        return super().dispatch(command, request, ordinal)

    def commit(self, request, writes, patients, audit, ack):
        if not writes and not patients and not audit:
            if b"\rMSA|AA|" in ack and not self.journal.confirmed(request, ack):
                raise ValueError("uncommitted acceptance")
            return ack  # 거부 또는 워커가 이전에 커밋한 영수증
        self.phase("stage")
        intent = self.journal.stage(request, writes, patients, audit, ack)
        return self.deliver(intent)

    def mark_attempt(self, rid):
        self.phase("mark_attempt")
        self.journal.mark_attempt(rid)
        self.phase("fhir_put")

    # 저널의 쓰기 의도를 먼저 읽어 FHIR에 반영하고 로컬 상태를 마무리한다. 도중에 종료되면 다음 시작에서 남은 의도를 확인할 수 있다.
    def deliver(self, intent):
        try:
            self.phase("fhir_check")
            self.fhir.put_patient(intent.rid, intent.patient, self.journal.ownership(intent.rid),
                                  self.mark_attempt)
            self.phase("finish")
            self.journal.finish(intent)
        except (FhirError, FinishWriteBusy) as exc:
            if isinstance(exc, PreexistingPatient):
                self.journal.discard_unattempted(intent)
            if intent.ack.count(b"\rMSA|AA|") != 1:
                raise ValueError("invalid acceptance")
            return intent.ack.replace(b"\rMSA|AA|", b"\rMSA|AR|")
        return intent.ack


def capture_patient(observer, rid):
    resource = observer.read(rid)
    if resource is None:
        raise FhirStateMismatch()
    # 실제 R4 서버는 같은 시각을 오프셋으로 표기할 수 있다. M2
    # 관측 형식은 끝에 Z가 붙은 UTC를 요구한다.
    meta = resource.get("meta")
    stamp = meta.get("lastUpdated") if isinstance(meta, dict) else None
    if isinstance(stamp, str) and re.fullmatch(
            r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,6})?"
            r"[+-](?:(?:0[0-9]|1[0-3]):[0-5][0-9]|14:00)", stamp):
        try:
            fmt = "%Y-%m-%dT%H:%M:%S" + (".%f" if "." in stamp else "") + "%z"
            instant = datetime.datetime.strptime(stamp, fmt)
            meta["lastUpdated"] = instant.astimezone(datetime.timezone.utc).isoformat().replace("+00:00", "Z")
        except (ValueError, OverflowError):
            raise FhirError("invalid server instant") from None
    return compare.exact_json(resource).encode("utf-8")


# 수신 포트를 열고 합성 MLLP 연결을 처리한다. 재시작 리허설에서는 같은 저널 바인딩을 사용해야 이전 작업을 복구할 수 있다.
def serve(directory, base, timeout, command, journal, trace=None):
    if any(directory.iterdir()):
        raise ValueError("observation directory is in use")
    observer = Patients(base, timeout)
    observer.check_r4()
    initial = observer.ids()
    if not journal.owned_ids().issubset(initial):
        raise FhirStateMismatch()
    stores = NetworkStores(Patients(base, timeout), journal)
    for intent in journal.pending():
        stores.deliver(intent)
    stores.trace = trace
    if trace is not None:
        journal.trace_transaction = stores.phase
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server, selectors.DefaultSelector() as poll:
        server.bind(("127.0.0.1", 0))
        server.listen()
        poll.register(server, selectors.EVENT_READ)
        poll.register(sys.stdin.buffer, selectors.EVENT_READ)
        print("READY", server.getsockname()[1], flush=True)
        active = True
        while active:
            for key, _ in poll.select():
                if key.fileobj is not server:
                    if sys.stdin.buffer.read(1):
                        raise ValueError("invalid control input")
                    active = False
                    break
                conn, _ = server.accept()
                with conn, conn.makefile("rb") as source:
                    conn.settimeout(timeout)
                    try:
                        for request in frames(source):
                            stores.phase("ordinal")
                            ordinal = journal.next_ordinal()
                            stores.phase("dispatch")
                            ack = stores.dispatch(command, request, ordinal)
                            stores.phase("send")
                            conn.sendall(START + ack + END)
                            stores.phase("sent")
                    except (ConnectionError, TimeoutError, socket.timeout, ValueError):
                        # 부분 프레임은 이 연결에만 속한다.
                        continue
    if journal.pending():
        raise compare.Incomparable("not_quiescent")
    final = observer.ids()
    owned = journal.owned_ids()
    if not (initial | owned).issubset(final):
        raise FhirStateMismatch()
    observed = sorted(owned | (final - initial))
    write_array(directory / "patients.json", (capture_patient(observer, rid) for rid in observed))
    write_array(directory / "audit.json", journal.audit_rows())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--journal", type=Path, help="SQLite file to resume across receiver starts")
    parser.add_argument("--scope", help=argparse.SUPPRESS)
    parser.add_argument("--trace-receiver", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("directory", type=Path)
    parser.add_argument("base")
    parser.add_argument("timeout", type=float)
    parser.add_argument("worker", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if not args.worker or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("a worker and a finite positive timeout are required")
    try:
        binding = json.dumps([args.base.rstrip("/"), args.scope, command_identity(args.worker)])
        scratch = nullcontext() if args.journal else tempfile.TemporaryDirectory()
        with scratch as tmp, Journal(args.journal or Path(tmp) / "receiver.sqlite3", binding) as journal:
            # Each restart writes its own trace in the rehearsal's private scratch directory.
            events = (tempfile.NamedTemporaryFile(mode="w", encoding="ascii", delete=False,
                                                  dir=args.directory.parent, prefix="receiver-", suffix=".events")
                      if args.trace_receiver else nullcontext())
            with events as stream:
                serve(args.directory, args.base, args.timeout, args.worker, journal, stream)
    except FhirError:
        sys.exit(3)
    except compare.Incomparable:
        sys.exit(4)
    except JournalError as exc:
        sys.exit({"journal_in_use": 5, "journal_mismatch": 6, "journal_invalid": 7}.get(exc.reason, 7))
    except sqlite3.Error:
        sys.exit(7)
    except FhirStateMismatch:
        sys.exit(8)
    except (OSError, ValueError, RecursionError):
        sys.exit(1)
