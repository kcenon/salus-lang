#!/usr/bin/env python3
"""Single-listener synchronous MLLP/FHIR boundary for the local A01 rehearsal."""
import datetime
from pathlib import Path
import re
import secrets
import selectors
import socket
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare
from fhir_http import FhirError, Patients, UnconfirmedWrite
from salus_transport import END, START, Stores, frames, write_array


class NetworkStores(Stores):
    def __init__(self, fhir):
        super().__init__()
        self.fhir = fhir
        self.unconfirmed = set()

    def commit(self, request, writes, patients, audit, ack):
        try:
            self.fhir.deliver(patients)
        except FhirError as exc:
            # Reserve the worker's chosen id even if the PUT response was lost.
            # A retry or a different admission for the same identifier can now
            # reconcile the same Patient. The receipt and audit are still staged.
            if isinstance(exc, UnconfirmedWrite):
                self.unconfirmed.add(request)
                for key, value in writes.items():
                    if key.startswith(b"patient:") and value.decode("ascii") in patients:
                        self.values.setdefault(key, value)
            if ack.count(b"\rMSA|AA|") != 1:
                raise ValueError("invalid acceptance")
            return ack.replace(b"\rMSA|AA|", b"\rMSA|AR|")
        self.unconfirmed.discard(request)
        return super().commit(request, writes, {}, audit, ack)


def capture_patient(observer, rid):
    resource = observer.read(rid)
    if resource is None:
        raise FhirError("Patient disappeared during readback")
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


def serve(directory, base, timeout, command):
    if any(directory.iterdir()):
        raise ValueError("observation directory is in use")
    observer = Patients(base, timeout)
    observer.check_r4()
    initial = observer.ids()
    stores = NetworkStores(Patients(base, timeout))
    # Leave room for sal-ack- within MSH-10's 20 characters. Fresh ids isolate
    # consecutive captures on the same dedicated server.
    ordinal = secrets.randbelow(899_999_000_000) + 100_000_000_000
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
                            ordinal += 1
                            ack = stores.dispatch(command, request, ordinal)
                            conn.sendall(START + ack + END)
                    except (ConnectionError, TimeoutError, socket.timeout, ValueError):
                        # Abandon this connection's partial frame. Completed
                        # receipts survive an ACK lost to a disconnected peer.
                        continue
    if stores.unconfirmed:
        raise compare.Incomparable("not_quiescent")
    final = observer.ids()
    if not initial.issubset(final):
        raise FhirError("FHIR test store changed during observation")
    write_array(directory / "patients.json", (capture_patient(observer, rid) for rid in sorted(final - initial)))
    write_array(directory / "audit.json", stores.audit)


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit("usage: tcp_transport.py EMPTY_DIRECTORY FHIR_BASE TIMEOUT WORKER [ARG ...]")
    try:
        serve(Path(sys.argv[1]), sys.argv[2], float(sys.argv[3]), sys.argv[4:])
    except FhirError:
        sys.exit(3)
    except compare.Incomparable:
        sys.exit(4)
    except (OSError, ValueError, RecursionError):
        sys.exit(1)
