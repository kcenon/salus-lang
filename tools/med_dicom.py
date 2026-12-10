#!/usr/bin/env python3
"""#58 & #59: med.dicom core (typed tags, Korean charsets ISO 2022 IR 149 / ISO_IR 192, LPS/RAS)
and fsync-backed C-ECHO / C-STORE SCP quarantine receiver."""

from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
from typing import Literal

# --- #58: Typed DICOM tags, Korean charsets, LPS/RAS coordinate frames ---

TAG_SPECIFIC_CHARACTER_SET = (0x0008, 0x0005)
TAG_SOP_INSTANCE_UID = (0x0008, 0x0018)
TAG_PATIENT_NAME = (0x0010, 0x0010)
TAG_PATIENT_ID = (0x0010, 0x0020)
TAG_STUDY_INSTANCE_UID = (0x0020, 0x000D)
TAG_IMAGE_POSITION_PATIENT = (0x0020, 0x0032)

CHARSET_MAP = {
    "": "ascii",
    "ISO_IR 6": "ascii",
    "ISO_IR 192": "utf-8",
    "ISO 2022 IR 149": "euc-kr",
}


def decode_dicom_text(raw: bytes, specific_charset: str) -> str:
    cs = specific_charset.strip()
    if cs not in CHARSET_MAP:
        raise ValueError(f"E_DICOM_CHARSET: unsupported SpecificCharacterSet '{cs}'")
    enc = CHARSET_MAP[cs]
    # Strip ISO 2022 IR 149 escape sequence ESC $ ) C if present before EUC-KR decode
    payload = raw.replace(b"\x1b$)C", b"") if cs == "ISO 2022 IR 149" else raw
    try:
        return payload.decode(enc, errors="strict")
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

class QuarantineScp:
    def __init__(self, store_dir: Path) -> None:
        self.store_dir = store_dir
        self.store_dir.mkdir(parents=True, exist_ok=True)
        self.received_uids: dict[str, str] = {}  # sop_uid -> sha256

    def handle_c_echo(self) -> int:
        return 0x0000  # DICOM Success

    def handle_c_store(self, sop_uid: str, dicom_bytes: bytes) -> tuple[int, Path]:
        if not sop_uid or "/" in sop_uid or "\\" in sop_uid or ".." in sop_uid:
            raise ValueError(f"E_DICOM_UID: invalid SOP Instance UID '{sop_uid}'")
        digest = hashlib.sha256(dicom_bytes).hexdigest()
        existing = self.received_uids.get(sop_uid)
        dest = self.store_dir / f"{sop_uid}.dcm"
        if existing is not None:
            if existing != digest:
                # Conflicting payload for same SOP UID -> fail safely (0xA700/0xC000)
                return 0xC000, dest
            return 0x0000, dest

        tmp = self.store_dir / f".{sop_uid}.tmp"
        fd = os.open(str(tmp), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        try:
            os.write(fd, dicom_bytes)
            os.fsync(fd)
        finally:
            os.close(fd)
        os.replace(tmp, dest)
        dir_fd = os.open(str(self.store_dir), os.O_RDONLY)
        try:
            os.fsync(dir_fd)
        finally:
            os.close(dir_fd)
        self.received_uids[sop_uid] = digest
        return 0x0000, dest
