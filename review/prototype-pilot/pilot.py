#!/usr/bin/env python3
"""Salus prototype pilot runner.

Runs the six-slot Salus/Rust repair pilot with durable local records kept in
``DIR/pilot.sqlite3``. The maintainer-owned ``bench.py`` and ``cases.json``
are loaded from the directory that contains this file.

Commands:
    init DIR --mode human|rehearsal
    start DIR Pxx
    check DIR Pxx
    submit DIR Pxx
    give-up DIR Pxx
    report DIR
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
import re
import shlex
import sqlite3
import statistics
import sys
import tempfile
import time
from pathlib import Path
from typing import Any, Dict, Iterator, List, Optional, Tuple

TIME_LIMIT_SECONDS = 900
SLOT_COUNT = 6
SCHEMA_VERSION = "1"
DB_NAME = "pilot.sqlite3"
# submit holds the write lock while grading, so other commands may have to wait
# for a full compile-and-run of both stages; keep this comfortably above that.
BUSY_TIMEOUT_SECONDS = 600.0

HERE = Path(__file__).resolve().parent
CASES_PATH = HERE / "cases.json"

MODES = ("human", "rehearsal")
LANGUAGES = ("salus", "rust")
LANGUAGE_LABEL = {"salus": "Salus", "rust": "Rust"}
TASK_FILE = {"salus": "task.sal", "rust": "task.rs"}
BRIEF_FILE = "brief.txt"
CASE_IDS = ("A1", "A2", "A3", "B1", "B2", "B3")
DOMAINS = ("unit", "frame", "phi")
KINDS = ("ok", "compile_error", "runtime_error")
OUTCOMES = ("correct", "wrong", "uncompiled", "timeout", "gave_up")
PID_PATTERN = re.compile(r"P0[1-6]\Z")

# Two blocks per participant: (language, case family) in session order.
SESSIONS: Dict[int, Tuple[Tuple[str, str], Tuple[str, str]]] = {
    1: (("salus", "A"), ("rust", "B")),
    2: (("rust", "B"), ("salus", "A")),
    3: (("salus", "B"), ("rust", "A")),
    4: (("rust", "A"), ("salus", "B")),
    5: (("salus", "A"), ("rust", "B")),
    6: (("rust", "A"), ("salus", "B")),
}

EXIT_OK = 0
EXIT_FAIL = 1
EXIT_INFRA = 3

SCHEMA = """
CREATE TABLE meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
CREATE TABLE tasks (
    participant      TEXT    NOT NULL,
    slot             INTEGER NOT NULL CHECK (slot BETWEEN 1 AND 6),
    block            INTEGER NOT NULL,
    language         TEXT    NOT NULL CHECK (language IN ('salus', 'rust')),
    case_id          TEXT    NOT NULL,
    domain           TEXT    NOT NULL,
    rel_path         TEXT    NOT NULL,
    original_source  TEXT    NOT NULL,
    started_at       REAL    NOT NULL,
    ended_at         REAL,
    elapsed_seconds  REAL,
    outcome          TEXT CHECK (outcome IS NULL OR outcome IN
                         ('correct', 'wrong', 'uncompiled', 'timeout', 'gave_up')),
    submitted_source TEXT,
    public_kind      TEXT,
    hidden_kind      TEXT,
    check_count      INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (participant, slot)
);
CREATE UNIQUE INDEX tasks_one_active ON tasks (participant) WHERE outcome IS NULL;
CREATE TABLE events (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    participant TEXT    NOT NULL,
    slot        INTEGER NOT NULL,
    at          REAL    NOT NULL,
    action      TEXT    NOT NULL,
    detail      TEXT
);
"""


class PilotError(Exception):
    """A recoverable usage or state problem (exit 1)."""


class InfraError(Exception):
    """A tool, file or database failure; nothing is scored or advanced."""


# --------------------------------------------------------------------------
# Schedule and cases
# --------------------------------------------------------------------------

def schedule(pid: str) -> List[Tuple[int, str, str]]:
    """Return the six (block, language, case_id) slots for a participant."""
    number = int(pid[1:])
    slots: List[Tuple[int, str, str]] = []
    for block, (language, family) in enumerate(SESSIONS[number]):
        shift = (number - 1 + block) % 3
        domains = [1, 2, 3]
        for index in domains[shift:] + domains[:shift]:
            slots.append((block, language, f"{family}{index}"))
    return slots


def load_cases() -> Tuple[Dict[str, Dict[str, Any]], str]:
    try:
        raw = CASES_PATH.read_bytes()
    except OSError as exc:
        raise InfraError(f"cannot read {CASES_PATH}: {exc}") from exc
    try:
        data = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise InfraError(f"{CASES_PATH} is not valid UTF-8 JSON: {exc}") from exc
    return validate_cases(data), hashlib.sha256(raw).hexdigest()


def validate_cases(data: Any) -> Dict[str, Dict[str, Any]]:
    def fail(message: str) -> None:
        raise InfraError(f"invalid cases.json: {message}")

    if not isinstance(data, list) or len(data) != len(CASE_IDS):
        fail(f"expected a JSON array of {len(CASE_IDS)} objects")
    cases: Dict[str, Dict[str, Any]] = {}
    for item in data:
        if not isinstance(item, dict):
            fail("every entry must be an object")
        case_id = item.get("id")
        if case_id not in CASE_IDS or case_id in cases:
            fail(f"unexpected or duplicate id {case_id!r}")
        if item.get("domain") not in DOMAINS:
            fail(f"{case_id}: domain must be one of {', '.join(DOMAINS)}")
        for key in ("brief", "expected_public", "expected_hidden"):
            if not isinstance(item.get(key), str) or not item[key]:
                fail(f"{case_id}: {key} must be a non-empty string")
        for key in ("expected_public", "expected_hidden"):
            if not item[key].endswith("\n"):
                fail(f"{case_id}: {key} must end with a newline")
        for language in LANGUAGES:
            entry = item.get(language)
            if not isinstance(entry, dict):
                fail(f"{case_id}: missing {language} object")
            for key in ("source", "reference", "public", "hidden"):
                if not isinstance(entry.get(key), str) or not entry[key].strip():
                    fail(f"{case_id}.{language}: {key} must be a non-empty string")
            codes = entry.get("codes")
            if not isinstance(codes, list) or not all(isinstance(c, str) for c in codes):
                fail(f"{case_id}.{language}: codes must be a list of strings")
        cases[case_id] = item
    return cases


# --------------------------------------------------------------------------
# bench.py bridge
# --------------------------------------------------------------------------

def load_bench() -> Any:
    if str(HERE) not in sys.path:
        sys.path.insert(0, str(HERE))
    try:
        import bench  # type: ignore[import-not-found]
    except Exception as exc:  # any import failure is infrastructure
        raise InfraError(f"cannot import bench.py from {HERE}: {exc}") from exc
    for name in ("prepare", "evaluate", "matches"):
        if not callable(getattr(bench, name, None)):
            raise InfraError(f"bench.py does not define {name}()")
    return bench


def prepare_toolchain(bench: Any) -> Dict[str, str]:
    try:
        toolchain = bench.prepare()
    except Exception as exc:
        raise InfraError(f"bench.prepare() failed: {exc}") from exc
    if not isinstance(toolchain, dict) or not toolchain:
        raise InfraError("bench.prepare() must return a non-empty dict of tool paths")
    for key, value in toolchain.items():
        if not isinstance(key, str) or not isinstance(value, str):
            raise InfraError("bench.prepare() must return dict[str, str]")
        if not os.path.isabs(value):
            raise InfraError(f"toolchain path {key!r} is not absolute: {value}")
    check_toolchain(toolchain)
    return toolchain


def check_toolchain(toolchain: Dict[str, str]) -> None:
    for key, value in toolchain.items():
        if not os.path.exists(value):
            raise InfraError(f"toolchain path {key!r} no longer exists: {value}")


class Result:
    __slots__ = ("kind", "stdout", "stderr")

    def __init__(self, kind: str, stdout: str, stderr: str) -> None:
        self.kind = kind
        self.stdout = stdout
        self.stderr = stderr


def evaluate(bench: Any, toolchain: Dict[str, str], case: Dict[str, Any],
             language: str, source: str, stage: str) -> Result:
    try:
        outcome = bench.evaluate(toolchain, case, language, source, stage)
    except Exception as exc:
        raise InfraError(f"bench.evaluate({case['id']}, {language}, {stage}) failed: {exc}") from exc
    if (not isinstance(outcome, (tuple, list)) or len(outcome) != 3
            or outcome[0] not in KINDS
            or not isinstance(outcome[1], str) or not isinstance(outcome[2], str)):
        raise InfraError("bench.evaluate() returned an unexpected value")
    return Result(outcome[0], outcome[1], outcome[2])


def stdout_matches(bench: Any, case: Dict[str, Any], stage: str, stdout: str) -> bool:
    """Ask the shared bench.matches() whether stdout is acceptable for a stage.

    bench.matches() owns the comparison rule: finite numeric values within the
    designer's tolerance with units and line order intact for "unit"/"frame"
    cases, exact text for "phi" cases. pilot.py never compares stdout itself.
    """
    try:
        verdict = bench.matches(case, stage, stdout)
    except Exception as exc:
        raise InfraError(f"bench.matches({case['id']}, {stage}) failed: {exc}") from exc
    if not isinstance(verdict, bool):
        raise InfraError("bench.matches() must return a bool")
    return verdict


def is_correct(bench: Any, case: Dict[str, Any], stage: str, result: Result) -> bool:
    """Correct means a clean run whose stdout bench.matches() accepts, with
    nothing at all on runtime stderr.

    bench.evaluate() only reports runtime stderr once compilation succeeded, so
    ordinary compiler warnings never count against a submission.
    """
    return (result.kind == "ok" and result.stderr == ""
            and stdout_matches(bench, case, stage, result.stdout))


def grade(bench: Any, toolchain: Dict[str, str], case: Dict[str, Any],
          language: str, source: str) -> Tuple[str, str, Optional[str]]:
    """Return (outcome, public_kind, hidden_kind) for a submitted source."""
    public = evaluate(bench, toolchain, case, language, source, "public")
    if public.kind == "compile_error":
        return "uncompiled", public.kind, None
    try:
        hidden = evaluate(bench, toolchain, case, language, source, "hidden")
    except InfraError:
        # Never leak hidden-stage details to the participant.
        raise InfraError("grading on the additional inputs could not be completed") from None
    if hidden.kind == "compile_error":
        return "uncompiled", public.kind, hidden.kind
    if not is_correct(bench, case, "public", public):
        return "wrong", public.kind, hidden.kind
    try:
        hidden_ok = is_correct(bench, case, "hidden", hidden)
    except InfraError:
        # Never leak hidden-stage details to the participant.
        raise InfraError("grading on the additional inputs could not be completed") from None
    return ("correct" if hidden_ok else "wrong"), public.kind, hidden.kind


def mentions_code(result: Result, codes: List[str]) -> bool:
    text = result.stderr + "\n" + result.stdout
    return any(re.search(r"(?<![A-Za-z0-9_])" + re.escape(code) + r"(?![A-Za-z0-9_])", text)
               for code in codes)


def preflight(bench: Any, toolchain: Dict[str, str], cases: Dict[str, Dict[str, Any]]) -> None:
    """Verify every reference runs cleanly and every starter fails with a declared code."""
    for case_id in CASE_IDS:
        case = cases[case_id]
        for language in LANGUAGES:
            entry = case[language]
            for stage in ("public", "hidden"):
                result = evaluate(bench, toolchain, case, language, entry["reference"], stage)
                if not is_correct(bench, case, stage, result):
                    raise InfraError(
                        f"preflight: {case_id} {language} reference output is not accepted by "
                        f"bench.matches() for the {stage} stage with empty stderr "
                        f"(kind={result.kind})")
                result = evaluate(bench, toolchain, case, language, entry["source"], stage)
                if result.kind != "compile_error" or not mentions_code(result, entry["codes"]):
                    raise InfraError(
                        f"preflight: {case_id} {language} starter must fail to compile at the "
                        f"{stage} stage with one of {entry['codes']} (kind={result.kind})")
        print(f"  {case_id}: ok", flush=True)


# --------------------------------------------------------------------------
# Files
# --------------------------------------------------------------------------

def write_atomic(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp, path)
    except BaseException:
        with contextlib.suppress(OSError):
            os.unlink(tmp)
        raise


def read_task_source(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise InfraError(f"task file has disappeared: {path}") from exc
    except UnicodeDecodeError as exc:
        raise PilotError(f"task file is not valid UTF-8: {path}") from exc
    except OSError as exc:
        raise InfraError(f"cannot read task file {path}: {exc}") from exc


def try_read_source(path: Path) -> Optional[str]:
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        return None


def command_hint(root: Path, action: str, pid: str) -> str:
    script = shlex.quote(str(Path(__file__).resolve()))
    return f"python3 {script} {action} {shlex.quote(str(root))} {pid}"


def numeric_tolerance(case: Dict[str, Any]) -> bool:
    return case["domain"] in ("unit", "frame")


def output_rule(case: Dict[str, Any]) -> str:
    if numeric_tolerance(case):
        return ("공개 예시를 실행했을 때 표준 출력은 아래 기대 출력과 같은 결과여야 합니다. "
                "줄 수와 줄 순서, 단위 표기는 정확히 같아야 하며, 수치는 값으로 비교하므로 "
                "부동소수점 반올림 수준의 아주 작은 차이는 같은 값으로 인정합니다. "
                "기대 출력에 없는 줄(디버그 로그 등)을 추가로 출력하면 안 되고, "
                "표준 오류에도 아무것도 출력되지 않아야 합니다.")
    return ("공개 예시를 실행했을 때 표준 출력은 아래와 글자 하나까지 정확히 같아야 합니다. "
            "기대 출력에 없는 줄(디버그 로그 등)을 추가로 출력하면 안 되고, "
            "표준 오류에도 아무것도 출력되지 않아야 합니다.")


def brief_text(case: Dict[str, Any], language: str, slot: int, root: Path, pid: str) -> str:
    label = LANGUAGE_LABEL[language]
    return (
        f"{SLOT_COUNT}개 과제 중 {slot}번째 과제이며, 사용할 언어는 {label}입니다. "
        f"제한 시간은 15분({TIME_LIMIT_SECONDS}초)입니다.\n"
        "\n"
        f"{case['brief'].rstrip()}\n"
        "\n"
        f"{output_rule(case)}\n"
        "----\n"
        f"{case['expected_public']}"
        "----\n"
        "\n"
        f"{TASK_FILE[language]}에 있는 함수를 고치면 되며, main 함수는 직접 작성하지 않습니다. "
        "check를 실행하면 공개 예시용 main이 자동으로 붙어 컴파일하고 실행합니다. "
        "제출하면 공개 예시 외의 추가 입력으로도 채점하며, 그 결과는 따로 알려 드리지 않습니다.\n"
        "\n"
        "코드를 확인하려면 다음 명령을 실행하세요.\n"
        f"  {command_hint(root, 'check', pid)}\n"
        "다 고쳤으면 다음 명령으로 제출하세요.\n"
        f"  {command_hint(root, 'submit', pid)}\n"
        "중간에 그만두려면 다음 명령을 실행하세요.\n"
        f"  {command_hint(root, 'give-up', pid)}\n"
    )


def next_task_hint(root: Path, pid: str) -> str:
    return f"다음 과제는 아래 명령으로 시작하세요.\n  {command_hint(root, 'start', pid)}"


def render_result(result: Result) -> str:
    parts: List[str] = []
    status = {
        "ok": "컴파일과 실행이 모두 성공했습니다.",
        "compile_error": "컴파일에 실패했습니다.",
        "runtime_error": "실행 중에 오류가 발생했습니다.",
    }[result.kind]
    parts.append(f"{status} ({result.kind})")
    if result.stderr:
        parts.append("--- 진단 및 표준 오류 ---")
        parts.append(result.stderr.rstrip("\n"))
    if result.stdout:
        parts.append("--- 표준 출력 ---")
        parts.append(result.stdout.rstrip("\n"))
    return "\n".join(parts)


def format_seconds(seconds: float) -> str:
    seconds = max(0, int(seconds))
    return f"{seconds // 60:02d}:{seconds % 60:02d}"


# --------------------------------------------------------------------------
# Study database
# --------------------------------------------------------------------------

def connect(db_path: Path, mode: str) -> sqlite3.Connection:
    uri = f"{db_path.as_uri()}?mode={mode}"
    conn = sqlite3.connect(uri, uri=True, timeout=BUSY_TIMEOUT_SECONDS, isolation_level=None)
    conn.row_factory = sqlite3.Row
    conn.execute(f"PRAGMA busy_timeout = {int(BUSY_TIMEOUT_SECONDS * 1000)}")
    return conn


@contextlib.contextmanager
def immediate(conn: sqlite3.Connection) -> Iterator[None]:
    conn.execute("BEGIN IMMEDIATE")
    try:
        yield
    except BaseException:
        conn.execute("ROLLBACK")
        raise
    conn.execute("COMMIT")


def study_root(value: str) -> Path:
    return Path(value).expanduser().resolve()


class Study:
    def __init__(self, root: Path, conn: sqlite3.Connection) -> None:
        self.root = root
        self.conn = conn
        meta = {row["key"]: row["value"] for row in conn.execute("SELECT key, value FROM meta")}
        if meta.get("schema_version") != SCHEMA_VERSION or meta.get("mode") not in MODES:
            raise InfraError(f"{root / DB_NAME} is not a recognised pilot study database")
        self.meta = meta
        self.mode = meta["mode"]

    @classmethod
    def open(cls, directory: str, read_only: bool = False) -> "Study":
        root = study_root(directory)
        db_path = root / DB_NAME
        if not db_path.is_file():
            raise PilotError(f"no pilot study at {root}; run 'init {root} --mode human|rehearsal' first")
        conn = connect(db_path, "ro" if read_only else "rw")
        try:
            return cls(root, conn)
        except Exception:
            conn.close()
            raise

    def cases(self) -> Dict[str, Dict[str, Any]]:
        cases, digest = load_cases()
        if digest != self.meta.get("cases_sha256"):
            raise InfraError("cases.json has changed since this study was initialised")
        return cases

    def toolchain(self) -> Dict[str, str]:
        toolchain = json.loads(self.meta["toolchain"])
        check_toolchain(toolchain)
        return toolchain

    def task_path(self, task: sqlite3.Row) -> Path:
        return self.root.joinpath(*task["rel_path"].split("/"))

    def active(self, pid: str) -> Optional[sqlite3.Row]:
        return self.conn.execute(
            "SELECT * FROM tasks WHERE participant = ? AND outcome IS NULL", (pid,)).fetchone()

    def closed_count(self, pid: str) -> int:
        return self.conn.execute(
            "SELECT COUNT(*) FROM tasks WHERE participant = ? AND outcome IS NOT NULL",
            (pid,)).fetchone()[0]

    def last_closed(self, pid: str) -> Optional[sqlite3.Row]:
        return self.conn.execute(
            "SELECT * FROM tasks WHERE participant = ? AND outcome IS NOT NULL "
            "ORDER BY slot DESC LIMIT 1", (pid,)).fetchone()

    def log(self, pid: str, slot: int, action: str, detail: Optional[str] = None) -> None:
        self.conn.execute(
            "INSERT INTO events (participant, slot, at, action, detail) VALUES (?, ?, ?, ?, ?)",
            (pid, slot, time.time(), action, detail))

    def close_task(self, task: sqlite3.Row, outcome: str, ended_at: float,
                   source: Optional[str], public_kind: Optional[str] = None,
                   hidden_kind: Optional[str] = None) -> bool:
        elapsed = min(max(0.0, ended_at - task["started_at"]), float(TIME_LIMIT_SECONDS))
        if outcome == "timeout":
            elapsed = float(TIME_LIMIT_SECONDS)
            ended_at = min(ended_at, task["started_at"] + TIME_LIMIT_SECONDS)
        cursor = self.conn.execute(
            "UPDATE tasks SET outcome = ?, ended_at = ?, elapsed_seconds = ?, "
            "submitted_source = ?, public_kind = ?, hidden_kind = ? "
            "WHERE participant = ? AND slot = ? AND started_at = ? AND outcome IS NULL",
            (outcome, ended_at, elapsed, source, public_kind, hidden_kind,
             task["participant"], task["slot"], task["started_at"]))
        if cursor.rowcount == 1:
            self.log(task["participant"], task["slot"], outcome)
            return True
        return False

    def expire_if_due(self, task: sqlite3.Row, now: float) -> bool:
        """Record a timeout for an overdue task (inside a transaction)."""
        if now - task["started_at"] < TIME_LIMIT_SECONDS:
            return False
        self.close_task(task, "timeout", now, try_read_source(self.task_path(task)))
        return True


def expired(task: sqlite3.Row, now: float) -> bool:
    return now - task["started_at"] >= TIME_LIMIT_SECONDS


# --------------------------------------------------------------------------
# Commands
# --------------------------------------------------------------------------

def cmd_init(args: argparse.Namespace) -> int:
    root = study_root(args.dir)
    db_path = root / DB_NAME
    if db_path.exists():
        return report_existing_init(root, args.mode)
    if root.exists() and not root.is_dir():
        raise PilotError(f"{root} exists and is not a directory")

    cases, digest = load_cases()
    bench = load_bench()
    print("Preparing toolchain...", flush=True)
    toolchain = prepare_toolchain(bench)
    print("Preflight: checking references and starters...", flush=True)
    preflight(bench, toolchain, cases)

    created_root = not root.exists()
    root.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".pilot-init-", suffix=".sqlite3", dir=str(root))
    os.close(fd)
    tmp_path = Path(tmp_name)
    linked = False
    try:
        conn = connect(tmp_path, "rw")
        try:
            conn.executescript(SCHEMA)
            meta = {
                "schema_version": SCHEMA_VERSION,
                "mode": args.mode,
                "created_at": repr(time.time()),
                "cases_sha256": digest,
                "toolchain": json.dumps(toolchain, sort_keys=True),
            }
            with immediate(conn):
                conn.executemany("INSERT INTO meta (key, value) VALUES (?, ?)", meta.items())
        finally:
            conn.close()
        try:
            os.link(tmp_path, db_path)  # atomic, fails if a study appeared meanwhile
            linked = True
        except FileExistsError:
            pass
    finally:
        with contextlib.suppress(OSError):
            tmp_path.unlink()
        if not linked and created_root:
            with contextlib.suppress(OSError):
                root.rmdir()
    if not linked:
        return report_existing_init(root, args.mode)
    print(f"Initialised {args.mode} study at {root}")
    return EXIT_OK


def report_existing_init(root: Path, mode: str) -> int:
    study = Study.open(str(root), read_only=True)
    try:
        if study.mode != mode:
            raise PilotError(
                f"{root} already holds a {study.mode} study; modes are never mixed or switched")
        print(f"{root} is already initialised as a {study.mode} study; nothing changed")
        return EXIT_OK
    finally:
        study.conn.close()


def cmd_start(args: argparse.Namespace) -> int:
    pid = args.pid
    study = Study.open(args.dir)
    cases = study.cases()
    toolchain = study.toolchain()
    bench = load_bench()
    conn = study.conn

    notices: List[str] = []
    with immediate(conn):
        task = study.active(pid)
        if task is not None and study.expire_if_due(task, time.time()):
            notices.append(f"{task['slot']}번째 과제는 제한 시간이 지나 시간 초과로 기록했습니다.")
            task = None
        closed = study.closed_count(pid)

    resumed = task is not None
    if task is None:
        if closed >= SLOT_COUNT:
            for line in notices:
                print(line)
            print(f"{pid} 참가자는 {SLOT_COUNT}개 과제를 모두 마쳤습니다. 수고하셨습니다.")
            return EXIT_OK
        slot = closed + 1
        block, language, case_id = schedule(pid)[slot - 1]
        case = cases[case_id]
        original = case[language]["source"]
        # Render the starter diagnostic before the clock starts.
        diagnostic = evaluate(bench, toolchain, case, language, original, "public")
        rel_path = f"{pid}/{slot:02d}/{TASK_FILE[language]}"
        with immediate(conn):
            task = study.active(pid)
            if task is None:
                if study.closed_count(pid) != closed:
                    raise PilotError("study state changed concurrently; run start again")
                task_path = study.root.joinpath(*rel_path.split("/"))
                write_atomic(task_path.parent / BRIEF_FILE,
                             brief_text(case, language, slot, study.root, pid))
                write_atomic(task_path, original)
                started_at = time.time()
                conn.execute(
                    "INSERT INTO tasks (participant, slot, block, language, case_id, domain, "
                    "rel_path, original_source, started_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (pid, slot, block, language, case_id, case["domain"], rel_path,
                     original, started_at))
                study.log(pid, slot, "start")
                task = study.active(pid)
            else:
                resumed = True
        if resumed and task["original_source"] != original:
            diagnostic = evaluate(bench, toolchain, cases[task["case_id"]],
                                  task["language"], task["original_source"], "public")
    else:
        diagnostic = evaluate(bench, toolchain, cases[task["case_id"]],
                              task["language"], task["original_source"], "public")

    case = cases[task["case_id"]]
    language = task["language"]
    task_path = study.task_path(task)
    brief_path = task_path.parent / BRIEF_FILE
    brief = brief_text(case, language, task["slot"], study.root, pid)
    if resumed:
        if not task_path.exists():
            write_atomic(task_path, task["original_source"])
            notices.append("과제 파일이 없어 처음 제공된 코드로 복원했습니다. 타이머는 그대로 진행 중입니다.")
        if not brief_path.exists():
            write_atomic(brief_path, brief)
        with immediate(conn):
            study.log(pid, task["slot"], "resume")

    remaining = TIME_LIMIT_SECONDS - (time.time() - task["started_at"])
    mode_tag = "리허설" if study.mode == "rehearsal" else "본 실험"
    lines = list(notices)
    lines += [
        f"[{mode_tag}] {pid} 참가자의 {task['slot']}번째 과제({LANGUAGE_LABEL[language]})를 "
        + ("이어서 진행합니다." if resumed else "시작합니다."),
        f"과제 파일은 {task_path}에 있고, 설명은 {brief_path}에서 다시 볼 수 있습니다.",
        f"남은 시간은 {format_seconds(remaining)}입니다.",
        "",
        "=== 과제 설명 ===",
        brief.rstrip("\n"),
        "",
        "=== 처음 제공된 코드를 공개 예시로 실행한 결과 ===",
        render_result(diagnostic),
    ]
    print("\n".join(lines))
    return EXIT_OK


def cmd_check(args: argparse.Namespace) -> int:
    pid = args.pid
    study = Study.open(args.dir)
    cases = study.cases()
    toolchain = study.toolchain()
    bench = load_bench()

    with immediate(study.conn):
        task = study.active(pid)
        timed_out = task is not None and study.expire_if_due(task, time.time())
    if task is None:
        raise PilotError(f"{pid} has no active task; run start")
    if timed_out:
        raise PilotError("제한 시간이 지나 이 과제는 시간 초과로 기록되었습니다. start로 다음 과제를 진행하세요.")

    source = read_task_source(study.task_path(task))
    case = cases[task["case_id"]]
    result = evaluate(bench, toolchain, case, task["language"], source, "public")
    # Decide acceptance via bench.matches() before recording anything, so a
    # comparison failure is an infrastructure error that leaves no trace.
    stdout_ok = result.kind == "ok" and stdout_matches(bench, case, "public", result.stdout)
    matches = stdout_ok and result.stderr == ""

    with immediate(study.conn):
        study.conn.execute(
            "UPDATE tasks SET check_count = check_count + 1 "
            "WHERE participant = ? AND slot = ? AND outcome IS NULL", (pid, task["slot"]))
        study.log(pid, task["slot"], "check", result.kind)

    if result.kind == "compile_error":
        summary = "컴파일 오류가 있습니다. 위 진단을 참고해 고쳐 보세요."
    elif result.kind == "runtime_error":
        summary = "실행 중에 오류가 발생했습니다."
    elif not stdout_ok:
        if numeric_tolerance(case):
            rule = ("줄 수와 줄 순서, 단위 표기는 정확히 같아야 하고, 수치는 아주 작은 "
                    "반올림 차이만 허용됩니다. 추가 로그 줄도 출력하면 안 됩니다.")
        else:
            rule = "출력은 글자 하나까지 정확히 같아야 하며, 추가 로그 줄도 출력하면 안 됩니다."
        summary = ("출력이 공개 예시의 기대값과 다릅니다. " + rule + " 기대 출력은 다음과 같습니다.\n"
                   "--- 기대 출력 ---\n" + case["expected_public"].rstrip("\n"))
    elif result.stderr:
        summary = ("표준 출력은 기대값과 맞지만 표준 오류에도 출력이 있어 정답으로 인정되지 않습니다. "
                   "표준 오류로 내보내는 출력을 없애 주세요.")
    elif numeric_tolerance(case):
        summary = ("공개 예시 출력이 기대값과 일치합니다(단위와 줄 순서는 정확히 같고, 수치는 허용 오차 이내). "
                   "준비가 되면 submit으로 제출하세요.")
    else:
        summary = "공개 예시 출력이 기대값과 정확히 일치합니다. 준비가 되면 submit으로 제출하세요."
    remaining = TIME_LIMIT_SECONDS - (time.time() - task["started_at"])
    print(render_result(result))
    print("")
    print(summary)
    print(f"남은 시간은 {format_seconds(remaining)}입니다.")
    return EXIT_OK if matches else EXIT_FAIL


def nothing_to_close(study: Study, pid: str) -> int:
    """Explain an idempotent repeat: the request found no task it may close."""
    active = study.active(pid)
    last = study.last_closed(pid)
    if active is None and last is None:
        raise PilotError(f"{pid} has no active task; run start")
    if last is not None:
        print(f"{pid} 참가자의 {last['slot']}번째 과제는 이미 기록되어 있어 이번 요청으로 바뀐 것은 없습니다.")
    if active is not None:
        print(f"{active['slot']}번째 과제는 이 요청보다 나중에 시작되었으므로 그대로 진행 중입니다.")
    elif last["slot"] < SLOT_COUNT:
        print(next_task_hint(study.root, pid))
    return EXIT_OK


def announce_closed(study: Study, task: sqlite3.Row, outcome: str, elapsed: float) -> None:
    slot = task["slot"]
    if outcome == "timeout":
        print(f"제한 시간 {TIME_LIMIT_SECONDS}초가 지나 {slot}번째 과제를 시간 초과로 기록했습니다.")
    elif outcome == "gave_up":
        print(f"{slot}번째 과제를 포기한 것으로 기록했습니다. 경과 시간은 {format_seconds(elapsed)}입니다.")
    else:
        print(f"{slot}번째 과제의 제출을 기록했습니다. 경과 시간은 {format_seconds(elapsed)}입니다.")
    if slot < SLOT_COUNT:
        print(next_task_hint(study.root, task["participant"]))
    else:
        print(f"{SLOT_COUNT}개 과제를 모두 마쳤습니다. 수고하셨습니다.")


def closable(task: Optional[sqlite3.Row], began_at: float) -> bool:
    """A request may only close a task that had already started when it began."""
    return task is not None and task["started_at"] <= began_at


def cmd_submit(args: argparse.Namespace) -> int:
    submitted_at = time.time()  # captured before waiting for the lock or grading
    pid = args.pid
    study = Study.open(args.dir)
    # The write lock is held from selecting the active row through grading and
    # closing, so no other command can record a competing timeout meanwhile.
    # Any failure (including an unavailable compiler) rolls everything back.
    with immediate(study.conn):
        task = study.active(pid)
        if not closable(task, submitted_at):
            task = None
        elif expired(task, submitted_at):
            source = try_read_source(study.task_path(task))
            outcome, public_kind, hidden_kind = "timeout", None, None
        else:
            cases = study.cases()
            toolchain = study.toolchain()
            bench = load_bench()
            source = read_task_source(study.task_path(task))
            outcome, public_kind, hidden_kind = grade(
                bench, toolchain, cases[task["case_id"]], task["language"], source)
        if task is not None:
            study.close_task(task, outcome, submitted_at, source, public_kind, hidden_kind)
    if task is None:
        return nothing_to_close(study, pid)
    elapsed = min(max(0.0, submitted_at - task["started_at"]), TIME_LIMIT_SECONDS)
    announce_closed(study, task, outcome, elapsed)
    return EXIT_OK


def cmd_give_up(args: argparse.Namespace) -> int:
    began_at = time.time()
    pid = args.pid
    study = Study.open(args.dir)
    with immediate(study.conn):
        task = study.active(pid)
        if not closable(task, began_at):
            task = None
        else:
            outcome = "timeout" if expired(task, began_at) else "gave_up"
            study.close_task(task, outcome, began_at, try_read_source(study.task_path(task)))
    if task is None:
        return nothing_to_close(study, pid)
    elapsed = min(max(0.0, began_at - task["started_at"]), TIME_LIMIT_SECONDS)
    announce_closed(study, task, outcome, elapsed)
    return EXIT_OK


def cmd_report(args: argparse.Namespace) -> int:
    study = Study.open(args.dir)
    # Settle every overdue task first. BEGIN IMMEDIATE waits for any in-flight
    # submit, so an on-time submission being graded is never pre-empted.
    with immediate(study.conn):
        now = time.time()
        for task in study.conn.execute("SELECT * FROM tasks WHERE outcome IS NULL").fetchall():
            study.expire_if_due(task, now)
        rows = study.conn.execute("SELECT * FROM tasks ORDER BY participant, slot").fetchall()

    languages: Dict[str, Dict[str, Any]] = {}
    for language in LANGUAGES:
        subset = [row for row in rows if row["language"] == language]
        closed = [row for row in subset if row["outcome"] is not None]
        counts = {outcome: sum(1 for row in closed if row["outcome"] == outcome)
                  for outcome in OUTCOMES}
        correct_times = [row["elapsed_seconds"] for row in closed if row["outcome"] == "correct"]
        languages[language] = {
            "started": len(subset),
            "active": len(subset) - len(closed),
            "closed": len(closed),
            **counts,
            "correct_rate": counts["correct"] / len(closed) if closed else None,
            "wrong_rate": counts["wrong"] / len(closed) if closed else None,
            "median_correct_seconds":
                statistics.median(correct_times) if correct_times else None,
        }

    participants = sorted({row["participant"] for row in rows})
    completed = [
        pid for pid in participants
        if sum(1 for row in rows if row["participant"] == pid and row["outcome"] is not None)
        == SLOT_COUNT
    ]
    pairs = []
    for pid in completed:
        pair: Dict[str, Any] = {"participant": pid}
        for language in LANGUAGES:
            values = [
                row["elapsed_seconds"] if row["outcome"] == "correct" else float(TIME_LIMIT_SECONDS)
                for row in rows if row["participant"] == pid and row["language"] == language
            ]
            pair[f"{language}_seconds"] = statistics.median(values)
        pairs.append(pair)

    has_records = any(row["outcome"] is not None for row in rows)
    report: Dict[str, Any] = {
        "mode": study.mode,
        # True only when human participant results have actually been recorded.
        "human_data": study.mode == "human" and has_records,
        "started_participants": len(participants),
        "completed_participants": len(completed),
        "time_limit_seconds": TIME_LIMIT_SECONDS,
        "languages": languages,
        "pairs": pairs,
    }
    if study.mode == "rehearsal":
        report["note"] = "rehearsal mode: these records are not human participant results"
    elif not has_records:
        report["note"] = "no participant task has been recorded yet"
    study.conn.close()
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return EXIT_OK


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def participant_id(value: str) -> str:
    if not PID_PATTERN.match(value):
        raise argparse.ArgumentTypeError("participant must be one of P01, P02, ..., P06")
    return value


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="pilot.py",
        description="Salus/Rust repair pilot: six timed tasks per participant (15 minutes each).",
        epilog="Exit status: 0 success, 1 check failed or recoverable error, "
               "2 usage error, 3 infrastructure error (nothing scored or advanced).",
    )
    commands = parser.add_subparsers(dest="command", metavar="COMMAND")
    commands.required = True

    init = commands.add_parser("init", help="create a study directory and prepare tools")
    init.add_argument("dir", metavar="DIR")
    init.add_argument("--mode", required=True, choices=MODES,
                      help="human study or rehearsal; fixed for the life of DIR")
    init.set_defaults(func=cmd_init)

    for name, func, text in (
        ("start", cmd_start, "start the next task or resume the active one"),
        ("check", cmd_check, "compile and run the active task against the public example"),
        ("submit", cmd_submit, "submit the active task for grading"),
        ("give-up", cmd_give_up, "end the active task early"),
    ):
        sub = commands.add_parser(name, help=text)
        sub.add_argument("dir", metavar="DIR")
        sub.add_argument("pid", metavar="Pxx", type=participant_id, help="P01 through P06")
        sub.set_defaults(func=func)

    report = commands.add_parser("report", help="print study summary as JSON")
    report.add_argument("dir", metavar="DIR")
    report.set_defaults(func=cmd_report)
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            with contextlib.suppress(Exception):
                stream.reconfigure(errors="backslashreplace")
    args = build_parser().parse_args(argv)
    try:
        return args.func(args)
    except PilotError as exc:
        print(f"pilot: {exc}", file=sys.stderr)
        return EXIT_FAIL
    except (InfraError, sqlite3.Error, OSError) as exc:
        print(f"pilot: infrastructure error: {exc}", file=sys.stderr)
        print("pilot: nothing was scored or advanced.", file=sys.stderr)
        return EXIT_INFRA
    except KeyboardInterrupt:
        print("pilot: interrupted", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
