"""로컬 합성 A01 MLLP 수신기를 위한 내구성 있는 SQLite 트랜잭션 저널이다.

승인은 워커의 정확한 저장소 쓰기, Patient JSON, 원시 감사 행, ACK를 담은
하나의 보류 Intent로 준비된다. 보류된 쓰기는 lookup()에 보이므로
재시도와 다른 승인이 예약된 id를 재사용하지만, finish()가 intent 전체를
한 트랜잭션으로 적용하기 전까지는 어떤 것도 완료로 치지 않는다.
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
import sys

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


class FinishWriteBusy(JournalError):
    """로컬 완료 트랜잭션이 쓰기 예약을 획득하지 못했다."""


def _is_sqlite_busy(exc):
    if not isinstance(exc, sqlite3.OperationalError):
        return False
    if sys.version_info >= (3, 11):
        return getattr(exc, "sqlite_errorcode", None) == sqlite3.SQLITE_BUSY
    # CPython 3.9/3.10은 예외 객체에 SQLite 결과 코드를 제공하지 않는다.
    return exc.args == ("database is locked",)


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


def _chmod_wal_sidecars(path: Path) -> None:
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC
    for suffix in ("-wal", "-shm"):
        sidecar = path.with_name(path.name + suffix)
        try:
            fd = os.open(sidecar, flags)
        except FileNotFoundError:
            continue
        except OSError as exc:
            raise JournalError("journal_invalid") from exc
        try:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode):
                raise JournalError("journal_invalid")
            os.fchmod(fd, 0o600)
        finally:
            os.close(fd)


class Journal:
    def __init__(self, path: Path, binding: str):
        self._lock = self._fd = self.db = None
        self._verified = False
        self.trace_transaction = None
        path = Path(path)
        try:
            self._open(path, binding)
        except BaseException:
            self.close()
            raise

    def _open(self, path, binding):
        flags = os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC
        try:
            # 동반 잠금 파일은 절대 unlink하지 않으므로 모든 프로세스가 같은 inode를 잠근다.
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
            rows = self.db.execute(MASTER).fetchall()  # 핫 저널도 함께 복구한다
            info = os.fstat(self._fd)
            if not os.path.samestat(info, os.lstat(path)):
                raise JournalError("journal_invalid")
            if not rows:
                if info.st_size:
                    raise JournalError("journal_invalid")  # 관련 없는 데이터베이스
                os.fchmod(self._fd, 0o600)
                self.db.execute("PRAGMA journal_mode = WAL")
                self.db.execute("PRAGMA wal_autocheckpoint = 1000")
                self._initialize(binding)
            self._verify(binding)
            if self.db.execute("PRAGMA journal_mode").fetchone()[0].lower() != "wal":
                raise JournalError("journal_invalid")
            self.db.execute("PRAGMA wal_autocheckpoint = 1000")
            _chmod_wal_sidecars(path)
            self._verified = True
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

    # 기존 DB를 재사용하기 전에 형식과 실행 대상의 연결을 확인한다. 다른 서버를 위한 미완료 쓰기를 현재 서버로 보내지 않기 위해서다.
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
        db, fd, lock, verified = self.db, self._fd, self._lock, self._verified
        self.db = self._fd = self._lock = None
        self._verified = False
        try:
            if db is not None:
                if verified:
                    try:
                        db.execute("PRAGMA wal_checkpoint(TRUNCATE)")
                    except sqlite3.Error:
                        pass
                db.close()
        finally:
            if fd is not None:
                os.close(fd)
            if lock is not None:
                os.close(lock)  # SIGKILL 시에도 커널이 잠금을 해제한다

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    @contextmanager
    def _tx(self, phase=None, *, finishing=False):
        if self.db is None:
            raise JournalError("journal_invalid")
        was_idle = not self.db.in_transaction
        begun = False
        try:
            self.db.execute("BEGIN IMMEDIATE")
            begun = True
            if phase and self.trace_transaction:
                self.trace_transaction(phase + "_locked")
            yield self.db
            if phase and self.trace_transaction:
                self.trace_transaction(phase + "_commit")
            self.db.execute("COMMIT")
        except BaseException as exc:
            active = self.db.in_transaction
            if active:
                self.db.execute("ROLLBACK")
            # 완료용 쓰기 예약을 얻지 못한 경우에만 원본 요청과 연결된 재시도 응답을 보낼 수 있다.
            # 트랜잭션 안에서 난 실패는 이 잠금 경합의 증거로 보지 않는다.
            if finishing and was_idle and not begun and not active and _is_sqlite_busy(exc):
                raise FinishWriteBusy("journal_invalid") from exc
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
        # 다이제스트로 색인하고 원래 바이트를 포함한 영수증 전체를 비교한다.
        return bool(self._read("SELECT 1 FROM kv WHERE request_hash = ? AND value = ?",
                               (hashlib.sha256(request).digest(), request + b"\t" + ack)))

    def next_ordinal(self) -> int:
        with self._tx("ordinal") as db:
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

    # 보낼 내용과 ACK·감사 정보를 외부 쓰기보다 먼저 보관한다. 수신기가 여기서 멈춰도 같은 요청에서 작업을 복구할 수 있다.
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

        with self._tx("stage") as db:
            row = db.execute("SELECT id, request, ack, rid, patient FROM intents WHERE request = ?",
                             (request,)).fetchone()
            if row:
                return self._intent(row)  # 같은 보류 중인 입원 요청의 재시도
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
        """외부 쓰기를 시도하기 전에 보류 중인 쓰기를 영속적으로 기록한다."""
        if not isinstance(rid, str) or not rid:
            raise ValueError("invalid resource id")
        with self._tx("mark_attempt") as db:
            if not db.execute("SELECT 1 FROM intents WHERE rid = ?", (rid,)).fetchone():
                raise JournalError("journal_invalid")
            db.execute("INSERT OR IGNORE INTO resources (rid, state) VALUES (?, 'attempted')", (rid,))

    def discard_unattempted(self, intent):
        """사전 점검 시점에 ID가 이미 존재했다. 이 예약에 대해서는 원격 쓰기나 ACK를 내보내지 않았다."""
        with self._tx() as db:
            if db.execute("SELECT 1 FROM resources WHERE rid = ?", (intent.rid,)).fetchone():
                raise JournalError("journal_invalid")
            db.execute("DELETE FROM intents WHERE id = ? AND rid = ?", (intent.id, intent.rid))

    # 외부 처리가 확인된 작업의 로컬 결과를 한 트랜잭션에서 확정한다. 재전송으로 환자와 감사 기록이 중복되지 않게 한다.
    def finish(self, intent: Intent):
        with self._tx("finish", finishing=True) as db:
            row = db.execute("SELECT request, ack, rid, patient FROM intents WHERE id = ?", (intent.id,)).fetchone()
            if row is None:
                if self.confirmed(intent.request, intent.ack):
                    return  # 이미 완료됨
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
