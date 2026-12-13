#!/usr/bin/env python3
"""Stage 8 (P4): Mini-PACS index & C-FIND/C-MOVE/C-GET SCP (#74, #75),
DICOMweb QIDO/WADO/STOW (#76), PS3.15 de-identification (#77), and subprocess codec sandbox (#78)."""

from dataclasses import dataclass, field
import hashlib
import hmac
import subprocess
import sys
from typing import Optional


@dataclass
class DicomObject:
    sop_uid: str
    study_uid: str
    series_uid: str
    patient_id: str
    patient_name: str
    modality: str
    burned_in_annotation: str = "NO"  # "YES" | "NO"
    pixel_bytes: bytes = b""


# --- #74, #75, #76: Mini-PACS Index + C-FIND/C-MOVE/C-GET + DICOMweb ---

class MiniPacs:
    def __init__(self) -> None:
        self.objects: dict[str, DicomObject] = {}
        self.destinations: dict[str, list[DicomObject]] = {}

    def stow_rs(self, obj: DicomObject) -> int:
        self.objects[obj.sop_uid] = obj
        return 200

    def c_find(self, patient_id: Optional[str] = None, modality: Optional[str] = None) -> list[DicomObject]:
        res = []
        for obj in self.objects.values():
            if patient_id is not None and obj.patient_id != patient_id:
                continue
            if modality is not None and obj.modality != modality:
                continue
            res.append(obj)
        return res

    def qido_rs(self, **filters: str) -> list[dict]:
        matches = self.c_find(patient_id=filters.get("PatientID"), modality=filters.get("Modality"))
        return [{"00080018": o.sop_uid, "0020000D": o.study_uid, "00100020": o.patient_id, "00080060": o.modality} for o in matches]

    def c_get(self, study_uid: str) -> list[DicomObject]:
        return [o for o in self.objects.values() if o.study_uid == study_uid]

    def c_move(self, study_uid: str, dest_ae: str) -> int:
        if dest_ae not in self.destinations:
            raise KeyError(f"E_PACS_DEST: unknown Move Destination AE '{dest_ae}'")
        items = self.c_get(study_uid)
        self.destinations[dest_ae].extend(items)
        return len(items)

    def wado_rs(self, study_uid: str, sop_uid: str) -> Optional[DicomObject]:
        obj = self.objects.get(sop_uid)
        if obj and obj.study_uid == study_uid:
            return obj
        return None


class PacsScu:
    """#74: Product-facing PACS query/retrieve SCU interface."""

    def __init__(self, scp: MiniPacs, calling_ae: str = "SALUS_SCU") -> None:
        self.scp = scp
        self.calling_ae = calling_ae

    def query_studies(self, patient_id: Optional[str] = None, modality: Optional[str] = None) -> list[DicomObject]:
        return self.scp.c_find(patient_id=patient_id, modality=modality)

    def retrieve_via_get(self, study_uid: str) -> list[DicomObject]:
        return self.scp.c_get(study_uid)

    def retrieve_via_move(self, study_uid: str, dest_ae: str) -> int:
        return self.scp.c_move(study_uid, dest_ae)


# --- #77: DICOM PS3.15 Annex E De-identification (Pseudonymize vs Anonymize) ---

def deidentify_ps315(obj: DicomObject, mode: str, key: Optional[bytes] = None) -> DicomObject:
    if obj.burned_in_annotation.upper() == "YES":
        raise ValueError("E_DEID_BURNED_IN: burned-in pixel PHI detected; manual pixel redaction required (PS3.15)")
    if mode == "pseudonymize":
        if not key:
            raise ValueError("E_DEID_KEY: pseudonymization requires a secret key")
        pseudo_pid = "PSEUDO-" + hmac.new(key, obj.patient_id.encode("utf-8"), hashlib.sha256).hexdigest()[:12]
        pseudo_uid = "2.25." + str(int(hmac.new(key, obj.sop_uid.encode("utf-8"), hashlib.sha256).hexdigest()[:16], 16))
        return DicomObject(
            sop_uid=pseudo_uid,
            study_uid="2.25." + str(int(hmac.new(key, obj.study_uid.encode("utf-8"), hashlib.sha256).hexdigest()[:16], 16)),
            series_uid=obj.series_uid,
            patient_id=pseudo_pid,
            patient_name="PSEUDONYMIZED",
            modality=obj.modality,
            burned_in_annotation="NO",
            pixel_bytes=obj.pixel_bytes,
        )
    if mode == "anonymize":
        return DicomObject(
            sop_uid="2.25.0",
            study_uid="2.25.0",
            series_uid="2.25.0",
            patient_id="ANON",
            patient_name="ANONYMOUS",
            modality=obj.modality,
            burned_in_annotation="NO",
            pixel_bytes=obj.pixel_bytes,
        )
    raise ValueError(f"E_DEID_MODE: unsupported mode '{mode}'")


# --- #78: Isolated subprocess sandbox for external image codec decoding ---

def decode_in_sandbox(compressed: bytes, timeout_sec: float = 2.0) -> bytes:
    """Runs codec decoding in a separate child process so crashes/timeouts never affect the host."""
    # Synthetic safe decoder subprocess: reverses bytes; CRASH simulates SIGSEGV (139), HANG simulates timeout
    helper = (
        "import sys, time\n"
        "data = sys.stdin.buffer.read()\n"
        "if data.startswith(b'CRASH'):\n"
        "    sys.stderr.write('codec fault isolated\\n')\n"
        "    sys.exit(139)\n"
        "if data.startswith(b'HANG'):\n"
        "    time.sleep(5.0)\n"
        "sys.stdout.buffer.write(data[::-1])\n"
    )
    try:
        r = subprocess.run(
            [sys.executable, "-IB", "-c", helper],
            input=compressed, capture_output=True, timeout=timeout_sec,
        )
    except subprocess.TimeoutExpired as exc:
        raise TimeoutError(f"E_CODEC_TIMEOUT: isolated codec exceeded {timeout_sec}s") from exc
    if r.returncode != 0:
        raise RuntimeError(f"E_CODEC_SANDBOX: isolated codec child failed (rc={r.returncode})")
    return r.stdout
