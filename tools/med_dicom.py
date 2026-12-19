#!/usr/bin/env python3
"""#58 & #59: med.dicom core (typed tags, Korean charsets ISO 2022 IR 149 / ISO_IR 192, LPS/RAS)
and fsync-backed C-ECHO / C-STORE SCP quarantine receiver."""

from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import re
import sqlite3
from typing import Literal

# --- #58: Typed DICOM tags, Korean charsets, LPS/RAS coordinate frames ---

TAG_SPECIFIC_CHARACTER_SET = (0x0008, 0x0005)
TAG_SOP_INSTANCE_UID = (0x0008, 0x0018)
TAG_PATIENT_NAME = (0x0010, 0x0010)
TAG_PATIENT_ID = (0x0010, 0x0020)
TAG_STUDY_INSTANCE_UID = (0x0020, 0x000D)
TAG_IMAGE_POSITION_PATIENT = (0x0020, 0x0032)

DICOM_UID_RE = re.compile(r"^(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*))*\Z")

CHARSET_MAP = {
    "": "ascii",
    "ISO_IR 6": "ascii",
    "ISO_IR 192": "utf-8",
    "ISO 2022 IR 149": "euc-kr",
}

ISO2022_KR_MODES = {
    "ISO 2022 IR 149",
    "\\ISO 2022 IR 149",
    "ISO 2022 IR 6\\ISO 2022 IR 149",
}


def _strip_iso2022_kr_escapes(raw: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(raw)
    while i < n:
        b = raw[i]
        if b == 0x1B:
            if raw[i : i + 4] == b"\x1b$)C":
                i += 4
                continue
            if raw[i : i + 3] == b"\x1b(B":
                i += 3
                continue
            raise ValueError("E_DICOM_DECODE: unsupported ISO 2022 escape sequence")
        out.append(b)
        i += 1
    return bytes(out)


def decode_dicom_text(raw: bytes, specific_charset: str) -> str:
    cs = specific_charset.strip()
    if cs in ISO2022_KR_MODES:
        payload = _strip_iso2022_kr_escapes(raw)
        try:
            return payload.decode("euc-kr", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError(f"E_DICOM_DECODE: invalid bytes for charset '{cs}'") from exc
    if cs not in CHARSET_MAP:
        raise ValueError(f"E_DICOM_CHARSET: unsupported SpecificCharacterSet '{cs}'")
    enc = CHARSET_MAP[cs]
    try:
        return raw.decode(enc, errors="strict")
    except UnicodeDecodeError as exc:
        raise ValueError(f"E_DICOM_DECODE: invalid bytes for charset '{cs}'") from exc


@dataclass(frozen=True)
class Point3:
    frame: Literal["Lps", "Ras"]
    x_mm: float
    y_mm: float
    z_mm: float

    def to_ras(self) -> "Point3":
        if self.frame == "Ras":
            return self
        return Point3("Ras", -self.x_mm, -self.y_mm, self.z_mm)

    def to_lps(self) -> "Point3":
        if self.frame == "Lps":
            return self
        return Point3("Lps", -self.x_mm, -self.y_mm, self.z_mm)

    def distance_mm(self, other: "Point3") -> float:
        if self.frame != other.frame:
            raise TypeError(f"E_SPACE: cannot mix Point3<{self.frame}> and Point3<{other.frame}>")
        return ((self.x_mm - other.x_mm) ** 2 + (self.y_mm - other.y_mm) ** 2 + (self.z_mm - other.z_mm) ** 2) ** 0.5


# --- #59: C-ECHO & C-STORE SCP with fsync-backed quarantine store ---

def _write_all_fd(fd: int, data: bytes) -> None:
    view = memoryview(data)
    written = 0
    while written < len(view):
        n = os.write(fd, view[written:])
        if n <= 0:
            raise OSError("short write while persisting quarantine file")
        written += n


class QuarantineScp:
    def __init__(self, store_dir: Path) -> None:
        self.store_dir = store_dir
        self.store_dir.mkdir(parents=True, exist_ok=True)
        self.index_path = self.store_dir / ".quarantine_index.sqlite3"
        self.received_uids: dict[str, str] = {}  # sop_uid -> sha256
        self._init_index()

    def _connect(self) -> sqlite3.Connection:
        conn = sqlite3.connect(str(self.index_path))
        conn.execute("PRAGMA journal_mode=WAL")
        conn.execute("PRAGMA synchronous=FULL")
        return conn

    def _init_index(self) -> None:
        conn = self._connect()
        try:
            conn.execute(
                "CREATE TABLE IF NOT EXISTS received_sops ("
                "sop_uid TEXT PRIMARY KEY, sha256 TEXT NOT NULL)"
            )
            for p in self.store_dir.glob("*.dcm"):
                if p.is_file():
                    sop = p.stem
                    digest = hashlib.sha256(p.read_bytes()).hexdigest()
                    conn.execute(
                        "INSERT OR IGNORE INTO received_sops (sop_uid, sha256) VALUES (?, ?)",
                        (sop, digest),
                    )
            conn.commit()
            for sop_uid, digest in conn.execute("SELECT sop_uid, sha256 FROM received_sops"):
                self.received_uids[sop_uid] = digest
        finally:
            conn.close()

    def handle_c_echo(self) -> int:
        return 0x0000  # DICOM Success

    def handle_c_store(self, sop_uid: str, dicom_bytes: bytes) -> tuple[int, Path]:
        if (
            not isinstance(sop_uid, str)
            or not sop_uid
            or len(sop_uid) > 64
            or not DICOM_UID_RE.match(sop_uid)
        ):
            raise ValueError(f"E_DICOM_UID: invalid SOP Instance UID '{sop_uid}'")
        digest = hashlib.sha256(dicom_bytes).hexdigest()
        dest = (self.store_dir / f"{sop_uid}.dcm").resolve()
        if dest.parent != self.store_dir.resolve():
            raise ValueError(f"E_DICOM_UID: path traversal rejected for '{sop_uid}'")

        existing = self.received_uids.get(sop_uid)
        if existing is None and dest.exists():
            existing = hashlib.sha256(dest.read_bytes()).hexdigest()
            self.received_uids[sop_uid] = existing
        if existing is not None:
            if existing != digest:
                # Conflicting payload for same SOP UID -> fail safely (0xA700/0xC000)
                return 0xC000, dest
            return 0x0000, dest

        tmp = self.store_dir / f".{sop_uid}.tmp"
        flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_NOFOLLOW", 0)
        fd = os.open(str(tmp), flags, 0o600)
        try:
            _write_all_fd(fd, dicom_bytes)
            os.fsync(fd)
        finally:
            os.close(fd)
        os.replace(tmp, dest)
        dir_fd = os.open(str(self.store_dir), os.O_RDONLY)
        try:
            os.fsync(dir_fd)
        finally:
            os.close(dir_fd)
        conn = self._connect()
        try:
            conn.execute(
                "INSERT OR IGNORE INTO received_sops (sop_uid, sha256) VALUES (?, ?)",
                (sop_uid, digest),
            )
            conn.commit()
        finally:
            conn.close()
        self.received_uids[sop_uid] = digest
        return 0x0000, dest
