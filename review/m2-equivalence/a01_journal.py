"""Durable SQLite transaction journal for the local synthetic A01 MLLP receiver.

An admission is staged as one pending Intent holding the worker's exact store
writes, Patient JSON, raw audit rows and ACK. Pending writes are visible to
lookup() so retries and other admissions reuse reserved ids, but nothing counts
as done until finish() applies the whole intent in one transaction.
"""
from contextlib import contextmanager
from dataclasses import dataclass
import fcntl
import hashlib
import os
from pathlib import Path
import secrets
import sqlite3
import stat

import compare

SCHEMA, VERSION, APP_ID = "salus-a01-journal", 1, 0x53413031
ORDINAL_MIN, ORDINAL_MAX = 100_000_000_000, 999_999_999_999
DDL = (
    "CREATE TABLE meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)",
    "CREATE TABLE kv (key BLOB PRIMARY KEY, value BLOB NOT NULL, request_hash BLOB)",
    "CREATE INDEX confirmed_requests ON kv(request_hash) WHERE request_hash IS NOT NULL",
    "CREATE TABLE intents (id INTEGER PRIMARY KEY AUTOINCREMENT, request BLOB NOT NULL UNIQUE,"
    " msgkey BLOB NOT NULL UNIQUE, ack BLOB NOT NULL, rid TEXT NOT NULL, patient BLOB NOT NULL)",
    "CREATE TABLE intent_writes (intent INTEGER NOT NULL REFERENCES intents(id) ON DELETE CASCADE, key BLOB NOT NULL,"
    " value BLOB NOT NULL, PRIMARY KEY (intent, key))",
    "CREATE TABLE intent_audit (intent INTEGER NOT NULL REFERENCES intents(id) ON DELETE CASCADE, seq INTEGER NOT NULL,"
    " row BLOB NOT NULL, PRIMARY KEY (intent, seq))",
    "CREATE TABLE audit (seq INTEGER PRIMARY KEY AUTOINCREMENT, row BLOB NOT NULL)",
    "CREATE TABLE resources (rid TEXT PRIMARY KEY, state TEXT NOT NULL CHECK (state IN ('attempted', 'owned')))",
)
MASTER = "SELECT type, name, tbl_name, sql FROM sqlite_master ORDER BY type, name"


class JournalError(Exception):
    def __init__(self, reason):
        super().__init__(reason)
        self.reason = reason


@dataclass(frozen=True)
class Intent:
    id: int
    request: bytes
    ack: bytes
    rid: str
    patient: bytes


def _expected_schema():
    ref = sqlite3.connect(":memory:")
    try:
        for statement in DDL:
            ref.execute(statement)
        return ref.execute(MASTER).fetchall()
    finally:
        ref.close()


def _wire(data, what):
    if not isinstance(data, bytes) or not data.endswith(b"\r") or b"\t" in data or b"\n" in data:
        raise ValueError(f"invalid {what}")
    data.decode("utf-8")
    return data


def _json_object(data, what):
    if not isinstance(data, bytes) or b"\n" in data:
        raise ValueError(f"invalid {what}")
    try:
        value = compare.parse_json(data)
    except compare.Incomparable:
        raise ValueError(f"invalid {what}") from None
    if not isinstance(value, dict):
        raise ValueError(f"invalid {what}")
    return value


class Journal:
    def __init__(self, path: Path, binding: str):
        self._lock = self._fd = self.db = None
        path = Path(path)
        try:
            self._open(path, binding)
        except BaseException:
            self.close()
            raise

    def _open(self, path, binding):
        flags = os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC
        try:
            # Companion lock is never unlinked, so every process locks the same inode.
            self._lock = os.open(path.with_name(path.name + ".lock"), flags | os.O_CREAT, 0o600)
            if not stat.S_ISREG(os.fstat(self._lock).st_mode):
                raise JournalError("journal_invalid")
            try:
                fcntl.flock(self._lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise JournalError("journal_in_use") from None
            try:
                self._fd = os.open(path, flags | os.O_CREAT | os.O_EXCL, 0o600)
            except FileExistsError:
                self._fd = os.open(path, flags)
            info = os.fstat(self._fd)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise JournalError("journal_invalid")
        except OSError as exc:
            raise JournalError("journal_invalid") from exc

        uri = Path(os.path.abspath(path)).as_uri() + "?mode=rw"
        try:
            self.db = sqlite3.connect(uri, uri=True, isolation_level=None)
            self.db.execute("PRAGMA trusted_schema = OFF")
            self.db.execute("PRAGMA foreign_keys = ON")
            self.db.execute("PRAGMA synchronous = FULL")
            rows = self.db.execute(MASTER).fetchall()  # also recovers any hot journal
            info = os.fstat(self._fd)
            if not os.path.samestat(info, os.lstat(path)):
                raise JournalError("journal_invalid")
            if not rows:
                if info.st_size:
                    raise JournalError("journal_invalid")  # an unrelated database
                os.fchmod(self._fd, 0o600)
                self.db.execute("PRAGMA journal_mode = DELETE")
                self._initialize(binding)
            self._verify(binding)
            if self.db.execute("PRAGMA journal_mode").fetchone()[0].lower() != "delete":
                raise JournalError("journal_invalid")
        except sqlite3.Error as exc:
            raise JournalError("journal_invalid") from exc

    def _initialize(self, binding):
        self.db.execute("BEGIN EXCLUSIVE")
        try:
            if self.db.execute(MASTER).fetchall():
                raise JournalError("journal_invalid")
            for statement in DDL:
                self.db.execute(statement)
            self.db.execute(f"PRAGMA application_id = {APP_ID}")
            self.db.execute(f"PRAGMA user_version = {VERSION}")
            start = secrets.randbelow(ORDINAL_MAX - ORDINAL_MIN - 1_000_000) + ORDINAL_MIN
            self.db.executemany("INSERT INTO meta (k, v) VALUES (?, ?)", [
                ("schema", SCHEMA), ("version", str(VERSION)),
                ("binding", binding), ("ordinal", str(start))])
            self.db.execute("COMMIT")
        except BaseException:
            if self.db.in_transaction:
                self.db.execute("ROLLBACK")
            raise

    def _verify(self, binding):
        if self.db.execute("PRAGMA application_id").fetchone()[0] != APP_ID:
            raise JournalError("journal_invalid")
        if self.db.execute("PRAGMA quick_check").fetchall() != [("ok",)]:
            raise JournalError("journal_invalid")
        if self.db.execute(MASTER).fetchall() != _expected_schema():
            raise JournalError("journal_invalid")
        meta = dict(self.db.execute("SELECT k, v FROM meta").fetchall())
        if set(meta) != {"schema", "version", "binding", "ordinal"} or meta["schema"] != SCHEMA:
            raise JournalError("journal_invalid")
        if meta["version"] != str(VERSION) or self.db.execute("PRAGMA user_version").fetchone()[0] != VERSION:
            raise JournalError("journal_mismatch")
        if meta["binding"] != binding:
            raise JournalError("journal_mismatch")
        if self.db.execute("PRAGMA foreign_key_check").fetchone() is not None:
            raise JournalError("journal_invalid")
        self._ordinal(meta["ordinal"])

    @staticmethod
    def _ordinal(text):
        if not isinstance(text, str) or not (len(text) == 12 and text.isascii() and text.isdigit()):
            raise JournalError("journal_invalid")
        if not ORDINAL_MIN <= int(text) <= ORDINAL_MAX:
            raise JournalError("journal_invalid")
        return int(text)

    def close(self):
        db, fd, lock = self.db, self._fd, self._lock
        self.db = self._fd = self._lock = None
        try:
            if db is not None:
                db.close()
        finally:
            if fd is not None:
                os.close(fd)
            if lock is not None:
                os.close(lock)  # the kernel also releases the lock on SIGKILL

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    @contextmanager
    def _tx(self):
        if self.db is None:
            raise JournalError("journal_invalid")
        try:
            self.db.execute("BEGIN IMMEDIATE")
            yield self.db
            self.db.execute("COMMIT")
        except BaseException as exc:
            if self.db.in_transaction:
                self.db.execute("ROLLBACK")
            if isinstance(exc, sqlite3.Error):
                raise JournalError("journal_invalid") from exc
            raise

    def _read(self, sql, args=()):
        try:
            return self.db.execute(sql, args).fetchall()
        except sqlite3.Error as exc:
            raise JournalError("journal_invalid") from exc

    def lookup(self, key: bytes) -> bytes:
        rows = self._read("SELECT value FROM kv WHERE key = ?", (key,))
        if not rows:
            rows = self._read("SELECT value FROM intent_writes WHERE key = ? ORDER BY intent LIMIT 1", (key,))
        return rows[0][0] if rows else b""

    def confirmed(self, request, ack):
        # Index the digest and compare the entire receipt, including the original bytes.
        return bool(self._read("SELECT 1 FROM kv WHERE request_hash = ? AND value = ?",
                               (hashlib.sha256(request).digest(), request + b"\t" + ack)))

    def next_ordinal(self) -> int:
        with self._tx() as db:
            value = self._ordinal(db.execute("SELECT v FROM meta WHERE k = 'ordinal'").fetchone()[0]) + 1
            if value > ORDINAL_MAX:
                raise JournalError("journal_invalid")
            db.execute("UPDATE meta SET v = ? WHERE k = 'ordinal'", (str(value),))
        return value

    @staticmethod
    def _intent(row):
        ident, request, ack, rid, patient = row
        if (type(ident) is not int or not compare.is_fhir_id(rid)
                or not all(isinstance(field, bytes) for field in (request, ack, patient))
                or ack.count(b"\rMSA|AA|") != 1):
            raise JournalError("journal_invalid")
        return Intent(ident, request, ack, rid, patient)

    def find(self, request: bytes):
        rows = self._read("SELECT id, request, ack, rid, patient FROM intents WHERE request = ?", (request,))
        return self._intent(rows[0]) if rows else None

    def pending(self) -> list:
        return [self._intent(r) for r in self._read("SELECT id, request, ack, rid, patient FROM intents ORDER BY id")]

    def stage(self, request: bytes, writes: dict, patients: dict, audit: list, ack: bytes) -> Intent:
        _wire(request, "request")
        _wire(ack, "ack")
        if ack.count(b"\rMSA|AA|") != 1:
            raise ValueError("invalid staged acceptance")
        if len(patients) != 1:
            raise ValueError("expected exactly one Patient")
        (rid, patient), = patients.items()
        resource = _json_object(patient, "Patient")
        if not compare.is_fhir_id(rid) or resource.get("id") != rid \
                or resource.get("resourceType") != "Patient":
            raise ValueError("invalid Patient")
        if not audit:
            raise ValueError("missing admission audit")
        for row in audit:
            _json_object(row, "audit row")
        msgkeys = [k for k in writes if isinstance(k, bytes) and k.startswith(b"msg:")]
        if len(msgkeys) != 1:
            raise ValueError("expected exactly one message receipt")
        msgkey = msgkeys[0]
        if writes[msgkey] != request + b"\t" + ack:
            raise ValueError("receipt does not match request and ack")
        for key, value in writes.items():
            if not isinstance(key, bytes) or not isinstance(value, bytes) or not key \
                    or b"\t" in key or b"\n" in key or b"\n" in value:
                raise ValueError("invalid store write")
            if key != msgkey and not (key.startswith(b"patient:") and value == rid.encode("utf-8")):
                raise ValueError("unexpected store write")

        with self._tx() as db:
            row = db.execute("SELECT id, request, ack, rid, patient FROM intents WHERE request = ?",
                             (request,)).fetchone()
            if row:
                return self._intent(row)  # retry of the same pending admission
            if db.execute("SELECT 1 FROM kv WHERE key = ?", (msgkey,)).fetchone() \
                    or db.execute("SELECT 1 FROM intents WHERE msgkey = ?", (msgkey,)).fetchone():
                raise ValueError("conflicting request for message key")
            for key, value in writes.items():
                for (prior,) in db.execute("SELECT value FROM kv WHERE key = ? UNION ALL "
                                           "SELECT value FROM intent_writes WHERE key = ?", (key, key)):
                    if bytes(prior) != value:
                        raise ValueError("conflicting reserved mapping")
            cur = db.execute("INSERT INTO intents (request, msgkey, ack, rid, patient) VALUES (?, ?, ?, ?, ?)",
                             (request, msgkey, ack, rid, patient))
            ident = cur.lastrowid
            db.executemany("INSERT INTO intent_writes (intent, key, value) VALUES (?, ?, ?)",
                           [(ident, k, v) for k, v in sorted(writes.items())])
            db.executemany("INSERT INTO intent_audit (intent, seq, row) VALUES (?, ?, ?)",
                           [(ident, i, r) for i, r in enumerate(audit)])
        return Intent(ident, request, ack, rid, patient)

    def ownership(self, rid: str) -> str:
        rows = self._read("SELECT state FROM resources WHERE rid = ?", (rid,))
        return rows[0][0] if rows else "new"

    def mark_attempt(self, rid: str):
        """Durably record a pending external write before it is attempted."""
        if not isinstance(rid, str) or not rid:
            raise ValueError("invalid resource id")
        with self._tx() as db:
            if not db.execute("SELECT 1 FROM intents WHERE rid = ?", (rid,)).fetchone():
                raise JournalError("journal_invalid")
            db.execute("INSERT OR IGNORE INTO resources (rid, state) VALUES (?, 'attempted')", (rid,))

    def discard_unattempted(self, intent):
        """An ID already existed at preflight. No remote write or ACK was issued for this reservation."""
        with self._tx() as db:
            if db.execute("SELECT 1 FROM resources WHERE rid = ?", (intent.rid,)).fetchone():
                raise JournalError("journal_invalid")
            db.execute("DELETE FROM intents WHERE id = ? AND rid = ?", (intent.id, intent.rid))

    def finish(self, intent: Intent):
        with self._tx() as db:
            row = db.execute("SELECT request, ack, rid, patient FROM intents WHERE id = ?", (intent.id,)).fetchone()
            if row is None:
                if self.confirmed(intent.request, intent.ack):
                    return  # already finished
                raise ValueError("intent is not pending")
            if (bytes(row[0]), bytes(row[1]), row[2], bytes(row[3])) != \
                    (intent.request, intent.ack, intent.rid, intent.patient):
                raise ValueError("intent does not match journal")
            if not db.execute("SELECT 1 FROM resources WHERE rid = ?", (intent.rid,)).fetchone():
                raise JournalError("journal_invalid")
            for key, value in db.execute("SELECT key, value FROM intent_writes WHERE intent = ?",
                                         (intent.id,)).fetchall():
                prior = db.execute("SELECT value FROM kv WHERE key = ?", (key,)).fetchone()
                if prior is not None and bytes(prior[0]) != bytes(value):
                    raise ValueError("conflicting committed value")
                digest = hashlib.sha256(intent.request).digest() if key.startswith(b"msg:") else None
                db.execute("INSERT OR IGNORE INTO kv (key, value, request_hash) VALUES (?, ?, ?)", (key, value, digest))
            db.execute("INSERT INTO audit (row) SELECT row FROM intent_audit WHERE intent = ? ORDER BY seq",
                       (intent.id,))
            db.execute("INSERT OR REPLACE INTO resources (rid, state) VALUES (?, 'owned')", (intent.rid,))
            db.execute("DELETE FROM intents WHERE id = ?", (intent.id,))

    def audit_rows(self) -> list:
        return [bytes(r[0]) for r in self._read("SELECT row FROM audit ORDER BY seq")]

    def owned_ids(self) -> set:
        return {r[0] for r in self._read("SELECT rid FROM resources WHERE state = 'owned'")}
