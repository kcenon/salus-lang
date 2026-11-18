#!/usr/bin/env python3
"""Single-listener synchronous MLLP/FHIR boundary for the local A01 rehearsal."""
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

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare
from a01_journal import Journal, JournalError
from fhir_http import FhirError, Patients, PreexistingPatient
from salus_transport import END, START, Stores, frames, write_array


class FhirStateMismatch(Exception):
    """The dedicated server no longer contains a previously observed Patient."""


def worker_identity(parts):
    """Hash immutable worker inputs. A rebuilt native worker can live in a new scratch directory."""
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
            return ack  # rejection or the worker's previously committed receipt
        intent = self.journal.stage(request, writes, patients, audit, ack)
        return self.deliver(intent)

    def deliver(self, intent):
        try:
            self.fhir.put_patient(intent.rid, intent.patient, self.journal.ownership(intent.rid),
                                  self.journal.mark_attempt)
        except FhirError as exc:
            if isinstance(exc, PreexistingPatient):
                self.journal.discard_unattempted(intent)
            if intent.ack.count(b"\rMSA|AA|") != 1:
                raise ValueError("invalid acceptance")
            return intent.ack.replace(b"\rMSA|AA|", b"\rMSA|AR|")
        self.journal.finish(intent)
        return intent.ack


def capture_patient(observer, rid):
    resource = observer.read(rid)
    if resource is None:
        raise FhirStateMismatch()
    # Real R4 servers may spell the same instant with an offset. The M2
    # observation format requires UTC with a trailing Z.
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


def serve(directory, base, timeout, command, journal):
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
                            ack = stores.dispatch(command, request, journal.next_ordinal())
                            conn.sendall(START + ack + END)
                    except (ConnectionError, TimeoutError, socket.timeout, ValueError):
                        # A partial frame belongs to this connection only.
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
            serve(args.directory, args.base, args.timeout, args.worker, journal)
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
