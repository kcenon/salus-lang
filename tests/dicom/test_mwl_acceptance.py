"""Issue #97 DICOM Modality Worklist (MWL) 3-engine oracle, wire E2E, and pynetdicom interop tests.

Runs examples/dicom_mwl/main.sal across AST, MIR, and LLVM native engines against an independent
Python reference oracle, verifies wire-level C-FIND SCU/SCP (mwl_scu.sal / mwl_scp.sal) across
Explicit/Implicit VR LE, definite/undefined-length (0040,0100) SQ, and ISO_IR 192 / ISO 2022 IR 149,
and cross-checks bidirectional interoperability with pynetdicom when installed.
"""
import contextlib
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import os
from pathlib import Path
import re
import selectors
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

try:
    from pydicom.dataset import Dataset
    from pydicom.sequence import Sequence
    from pydicom.uid import ExplicitVRLittleEndian, ImplicitVRLittleEndian
    from pynetdicom import AE, evt
    from pynetdicom.sop_class import ModalityWorklistInformationFind as MWL_FIND
    HAS_PYNETDICOM = True
except ImportError:
    Dataset = Sequence = None
    ExplicitVRLittleEndian = ImplicitVRLittleEndian = None
    AE = evt = MWL_FIND = None
    HAS_PYNETDICOM = False

ROOT = Path(__file__).resolve().parents[2]
BINARY = Path(
    os.environ.get("SALUS_DICOM_COMPILER")
    or os.environ.get("SALUS_BIN")
    or ROOT / "compiler/prototype/build/salus"
).resolve()
ENTRY = ROOT / "examples/dicom_mwl/main.sal"
PROJECT = ROOT / "examples/dicom_mwl/dicom_mwl.salproj"
SCP_SOURCE = Path("examples/dicom_mwl/mwl_scp.sal")
SCU_SOURCE = Path("examples/dicom_mwl/mwl_scu.sal")
ENGINES = ("ast", "mir", "native")

APP_CONTEXT = b"1.2.840.10008.3.1.1.1"
MWL_UID = b"1.2.840.10008.5.1.4.31"
IMPLICIT_TS = b"1.2.840.10008.1.2"
EXPLICIT_TS = b"1.2.840.10008.1.2.1"
IMPLEMENTATION_UID = b"1.2.826.0.1.3680043.10.987.1"
PHI_TOKENS = (
    b"KIM^MINJUN",
    "김^민준".encode("utf-8"),
    b"PARK^JIYUN",
    "박^지윤".encode("utf-8"),
    b"CHOI^DOYUN",
    "최^도윤".encode("utf-8"),
    b"P-9001",
    b"P-9002",
    b"P-9003",
    b"P-9004",
)


@dataclass(frozen=True)
class OracleEntry:
    sps_id: str
    accession_no: str
    modality: str
    station_aet: str
    start_date: int
    patient_id: str
    patient_name: str
    birth_date: int
    study_uid: str
    charset: str


@dataclass(frozen=True)
class OracleQuery:
    modality: str = ""
    station_aet: str = ""
    date_from: int = 0
    date_to: int = 0
    accession_no: str = ""
    patient_id: str = ""
    patient_name_prefix: str = ""
    charset: str = "ISO_IR 192"


ALLOWED_CHARSETS = {"", "ISO_IR 6", "ISO_IR 192", "ISO 2022 IR 149", "\\ISO 2022 IR 149"}
ORACLE_ENTRIES = (
    OracleEntry(
        "SPS-1001", "ACC-2026-001", "CT", "CT_SCANNER_01", 20261211,
        "P-9001", "KIM^MINJUN=김^민준", 19840512, "2.25.97001.1", "ISO_IR 192",
    ),
    OracleEntry(
        "SPS-1002", "ACC-2026-002", "CT", "CT_SCANNER_01", 20261212,
        "P-9002", "KIM^MINJUN=김^민준", 19950820, "2.25.97001.2", "ISO_IR 192",
    ),
    OracleEntry(
        "SPS-1003", "ACC-2026-003", "MR", "MR_SCANNER_02", 20261211,
        "P-9003", "PARK^JIYUN=박^지윤", 19651102, "2.25.97001.3", "ISO 2022 IR 149",
    ),
    OracleEntry(
        "SPS-1004", "ACC-2026-004", "CR", "CR_ER_01", 20261215,
        "P-9004", "CHOI^DOYUN=최^도윤", 20010209, "2.25.97001.4", "ISO_IR 192",
    ),
)


def oracle_validate_query(q: OracleQuery):
    if q.charset not in ALLOWED_CHARSETS:
        return "ERR_UNSUPPORTED_CHARSET"
    if "*" in (q.patient_name_prefix, q.patient_id, q.accession_no):
        return "ERR_UNBOUNDED_WILDCARD"
    if q.date_from > 0 and q.date_to > 0 and q.date_from > q.date_to:
        return "ERR_INVALID_DATE_RANGE"
    if not any([
        q.modality, q.station_aet, q.date_from, q.date_to,
        q.accession_no, q.patient_id, q.patient_name_prefix,
    ]):
        return "ERR_EMPTY_QUERY_SCOPE"
    return None


def oracle_matches(q: OracleQuery, e: OracleEntry) -> bool:
    if q.modality and q.modality != e.modality:
        return False
    if q.station_aet and q.station_aet != e.station_aet:
        return False
    if q.date_from > 0 and e.start_date < q.date_from:
        return False
    if q.date_to > 0 and e.start_date > q.date_to:
        return False
    if q.accession_no and q.accession_no != e.accession_no:
        return False
    if q.patient_id and q.patient_id != e.patient_id:
        return False
    if q.patient_name_prefix and not e.patient_name.startswith(q.patient_name_prefix):
        return False
    return True


def oracle_reconcile(expected: OracleEntry, acquired: dict, matched_count: int) -> str:
    if not acquired["accession_no"]:
        return "QUARANTINED_MISSING_ACCESSION"
    if matched_count > 1:
        return "QUARANTINED_DUPLICATE_ORDER"
    if expected.patient_name == acquired["patient_name"] and (
        expected.birth_date != acquired["birth_date"]
        or expected.patient_id != acquired["patient_id"]
    ):
        return "REJECTED_HOMONYM_MISMATCH"
    if (
        expected.patient_id != acquired["patient_id"]
        or expected.birth_date != acquired["birth_date"]
    ):
        return "REJECTED_PATIENT_ID_MISMATCH"
    if expected.modality != acquired["modality"]:
        return "REJECTED_MODALITY_MISMATCH"
    return "VERIFIED"


def expected_oracle_lines():
    entries = list(ORACLE_ENTRIES)
    queries = [
        ("ct_range", OracleQuery(
            modality="CT", station_aet="CT_SCANNER_01",
            date_from=20261211, date_to=20261212, charset="ISO_IR 192",
        )),
        ("mr_korean_prefix", OracleQuery(
            modality="MR", date_from=20261211, date_to=20261211,
            patient_name_prefix="PARK^", charset="ISO 2022 IR 149",
        )),
        ("exact_accession", OracleQuery(
            accession_no="ACC-2026-004", charset="ISO_IR 192",
        )),
        ("wildcard_guard", OracleQuery(
            modality="CT", patient_id="*", charset="ISO_IR 192",
        )),
        ("unsupported_charset", OracleQuery(
            modality="CT", date_from=20261211, date_to=20261211, charset="ISO_IR 100",
        )),
        ("inverted_dates", OracleQuery(
            modality="CT", date_from=20261215, date_to=20261211, charset="ISO_IR 192",
        )),
    ]
    lines = ["MWL SOP=1.2.840.10008.5.1.4.31"]
    for label, q in queries:
        err = oracle_validate_query(q)
        if err is None:
            matched = sum(1 for e in entries if oracle_matches(q, e))
            lines.append(f"QUERY {label}: OK matches={matched}")
        else:
            lines.append(f"QUERY {label}: REJECTED code={err}")

    reconcile_cases = [
        ("exact_match", entries[0], {
            "accession_no": "ACC-2026-001", "modality": "CT",
            "patient_id": "P-9001", "patient_name": "KIM^MINJUN=김^민준", "birth_date": 19840512,
        }, 1),
        ("homonym_dob", entries[0], {
            "accession_no": "ACC-2026-001", "modality": "CT",
            "patient_id": "P-9002", "patient_name": "KIM^MINJUN=김^민준", "birth_date": 19950820,
        }, 1),
        ("missing_accession", entries[2], {
            "accession_no": "", "modality": "MR",
            "patient_id": "P-9003", "patient_name": "PARK^JIYUN=박^지윤", "birth_date": 19651102,
        }, 1),
        ("duplicate_order", entries[2], {
            "accession_no": "ACC-2026-003", "modality": "MR",
            "patient_id": "P-9003", "patient_name": "PARK^JIYUN=박^지윤", "birth_date": 19651102,
        }, 2),
        ("modality_mismatch", entries[3], {
            "accession_no": "ACC-2026-004", "modality": "CT",
            "patient_id": "P-9004", "patient_name": "CHOI^DOYUN=최^도윤", "birth_date": 20010209,
        }, 1),
        ("patient_id_mismatch", entries[3], {
            "accession_no": "ACC-2026-004", "modality": "CR",
            "patient_id": "P-9999", "patient_name": "OTHER^PATIENT", "birth_date": 19900101,
        }, 1),
    ]
    for label, entry, acq, count in reconcile_cases:
        decision = oracle_reconcile(entry, acq, count)
        lines.append(f"RECONCILE {label}: {decision} sps={entry.sps_id}")
    return lines


def pdu(kind: int, body: bytes) -> bytes:
    return struct.pack(">BBI", kind, 0, len(body)) + body


def ul_item(kind: int, body: bytes) -> bytes:
    return struct.pack(">BBH", kind, 0, len(body)) + body


def pdv(context: int, flags: int, fragment: bytes) -> bytes:
    return struct.pack(">IBB", len(fragment) + 2, context, flags) + fragment


def associate_rq(contexts, *, called: bytes = b"SALUS", calling: bytes = b"MWL_RAW", max_pdu: int = 16384) -> bytes:
    fixed = struct.pack(">H2x16s16s32x", 1, called.ljust(16), calling.ljust(16))
    pres = b"".join(
        ul_item(32, bytes((cid, 0, 0, 0)) + ul_item(48, sop) + b"".join(ul_item(64, ts) for ts in syntaxes))
        for cid, sop, syntaxes in contexts
    )
    user = ul_item(81, struct.pack(">I", max_pdu)) + ul_item(82, IMPLEMENTATION_UID)
    return pdu(1, fixed + ul_item(16, APP_CONTEXT) + pres + ul_item(80, user))


def parse_associate_ac(body: bytes) -> dict:
    contexts = {}
    pos = 68
    while pos < len(body):
        kind, _, length = struct.unpack_from(">BBH", body, pos)
        if kind == 33:
            cid, _, result = struct.unpack_from(">BBB", body, pos + 4)
            ts = None
            sub_pos = pos + 8
            while sub_pos < pos + 4 + length:
                skind, _, slen = struct.unpack_from(">BBH", body, sub_pos)
                if skind == 64:
                    ts = body[sub_pos + 4:sub_pos + 4 + slen]
                sub_pos += 4 + slen
            contexts[cid] = (result, ts)
        pos += 4 + length
    return contexts


def command_bytes(fields) -> bytes:
    encoded = b"".join(struct.pack("<HHI", 0, tag, len(val)) + val for tag, val in fields)
    return struct.pack("<HHII", 0, 0, 4, len(encoded)) + encoded


def us(value: int) -> bytes:
    return struct.pack("<H", value)


def cfind_rq_cmd(msg_id: int) -> bytes:
    uid = MWL_UID + (b"\0" if len(MWL_UID) % 2 else b"")
    return command_bytes((
        (0x0002, uid),
        (0x0100, us(0x0020)),
        (0x0110, us(msg_id)),
        (0x0700, us(0x0000)),
        (0x0800, us(0x0000)),
    ))


def cfind_rsp_cmd(msg_id: int, status: int, has_data: bool) -> bytes:
    uid = MWL_UID + (b"\0" if len(MWL_UID) % 2 else b"")
    return command_bytes((
        (0x0002, uid),
        (0x0100, us(0x8020)),
        (0x0120, us(msg_id)),
        (0x0800, us(0x0000 if has_data else 0x0101)),
        (0x0900, us(status)),
    ))


def fields_in(data: bytes) -> dict:
    fields = {}
    pos = 0
    while pos < len(data):
        group, elem, length = struct.unpack_from("<HHI", data, pos)
        if group != 0 or length > len(data) - pos - 8:
            raise AssertionError(f"invalid command field at {pos}")
        fields[elem] = data[pos + 8:pos + 8 + length]
        pos += 8 + length
    if fields.pop(0) != struct.pack("<I", len(data) - 12):
        raise AssertionError("incorrect CommandGroupLength")
    return fields


def elem(group: int, number: int, vr: bytes, value: bytes, *, explicit: bool) -> bytes:
    if len(value) % 2:
        value += b"\0" if vr == b"UI" else b" "
    if not explicit:
        return struct.pack("<HHI", group, number, len(value)) + value
    if vr in (b"OB", b"OW", b"SQ", b"UN", b"UC", b"UR", b"UT"):
        return struct.pack("<HH", group, number) + vr + b"\x00\x00" + struct.pack("<I", len(value)) + value
    return struct.pack("<HH", group, number) + vr + struct.pack("<H", len(value)) + value


def sq_undef(group: int, number: int, items: list[bytes], *, explicit: bool) -> bytes:
    hdr = struct.pack("<HH", group, number)
    if explicit:
        hdr += b"SQ\x00\x00"
    hdr += struct.pack("<I", 0xFFFFFFFF)
    body = b"".join(items) + struct.pack("<HHI", 0xFFFE, 0xE0DD, 0)
    return hdr + body


def item_undef(payload: bytes) -> bytes:
    return struct.pack("<HHI", 0xFFFE, 0xE000, 0xFFFFFFFF) + payload + struct.pack("<HHI", 0xFFFE, 0xE00D, 0)


def read_exact(sock: socket.socket, count: int) -> bytes:
    buf = bytearray()
    while len(buf) < count:
        chunk = sock.recv(count - len(buf))
        if not chunk:
            raise EOFError(f"expected {count} bytes, got {len(buf)}")
        buf.extend(chunk)
    return bytes(buf)


def recv_pdu(sock: socket.socket):
    kind, _, count = struct.unpack(">BBI", read_exact(sock, 6))
    return kind, read_exact(sock, count)


def recv_cfind_exchange(sock: socket.socket):
    responses = []
    cmd_buf = bytearray()
    data_buf = bytearray()
    cmd_done = False
    while True:
        kind, body = recv_pdu(sock)
        if kind != 4:
            raise AssertionError(f"expected P-DATA-TF, got PDU kind={kind}")
        pos = 0
        while pos < len(body):
            length, _ctx, flags = struct.unpack_from(">IBB", body, pos)
            frag = body[pos + 6:pos + 4 + length]
            pos += 4 + length
            if flags & 1:
                cmd_buf.extend(frag)
                if flags & 2:
                    fields = fields_in(bytes(cmd_buf))
                    dtype = struct.unpack("<H", fields[0x0800])[0]
                    status = struct.unpack("<H", fields[0x0900])[0]
                    cmd_buf.clear()
                    if dtype == 0x0101:
                        responses.append((status, None))
                        return responses
                    cmd_done = True
                    pending_status = status
            else:
                if not cmd_done:
                    raise AssertionError("data fragment before command finished")
                data_buf.extend(frag)
                if flags & 2:
                    responses.append((pending_status, bytes(data_buf)))
                    data_buf.clear()
                    cmd_done = False


def clean_release(sock: socket.socket):
    sock.sendall(pdu(5, bytes(4)))
    if recv_pdu(sock) != (6, bytes(4)):
        raise AssertionError("release not acknowledged")
    sock.shutdown(socket.SHUT_WR)


class MwlProgramHarness(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus-mwl-wire-")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.native = {}
        flags = ["--sanitize-native"] if os.environ.get("SALUS_DICOM_SANITIZE_NATIVE") == "1" else []
        for name, src in (("mwl_scp", SCP_SOURCE), ("mwl_scu", SCU_SOURCE)):
            target = Path(cls.scratch.name) / name
            subprocess.run(
                [BINARY, "build", *flags, "-o", target, src],
                cwd=ROOT,
                check=True,
                timeout=60,
            )
            cls.native[name] = [target]

    def entry(self, engine: str, app: str):
        if engine == "native":
            return self.native[app]
        src = SCP_SOURCE if app == "mwl_scp" else SCU_SOURCE
        return [BINARY, "run", "--engine", engine, src]

    @contextlib.contextmanager
    def running_scp(self, engine: str, expected_outcome: str = "released"):
        argv = self.entry(engine, "mwl_scp")
        with subprocess.Popen(
            argv,
            cwd=ROOT,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as server:
            try:
                with selectors.DefaultSelector() as monitor:
                    monitor.register(server.stdout, selectors.EVENT_READ)
                    self.assertTrue(monitor.select(10), "MWL SCP did not announce ready port")
                line = server.stdout.readline().decode("utf-8")
                self.assertRegex(line, r"^ready [1-9][0-9]*\n$")
                yield int(line.split()[1])
                out, err = server.communicate(timeout=10)
                for tok in PHI_TOKENS:
                    self.assertNotIn(tok, err)
                self.assertEqual((server.returncode, out, err), (0, f"{expected_outcome}\n".encode("utf-8"), b""))
            finally:
                if server.poll() is None:
                    server.kill()
                    server.communicate()

    def run_scu(self, engine: str, port: int, called_ae: str, syntax_mode: str, *kv_lines: str):
        payload = "\n".join([str(port), called_ae, syntax_mode, *kv_lines, ""]) + "\n"
        return subprocess.run(
            self.entry(engine, "mwl_scu"),
            cwd=ROOT,
            input=payload.encode("utf-8"),
            capture_output=True,
            timeout=15,
        )


class DicomMwlAcceptanceTest(unittest.TestCase):
    def _run_salus(self, *args):
        return subprocess.run(
            [str(BINARY), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def _stdout_non_audit_lines(self, stdout: str):
        return [
            line for line in stdout.splitlines()
            if not line.startswith("audit:")
        ]

    def test_three_engines_match_independent_oracle(self):
        expected = expected_oracle_lines()

        ast_res = self._run_salus("run", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
        self.assertEqual(self._stdout_non_audit_lines(ast_res.stdout), expected)

        mir_res = self._run_salus("run", "--engine", "mir", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
        self.assertEqual(mir_res.stdout, ast_res.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "dicom_mwl"
            build_res = self._run_salus("build", "-o", str(exe), str(ENTRY.relative_to(ROOT)))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

    def test_salproj_verify_and_tests_pass(self):
        verify_res = self._run_salus("verify", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(verify_res.returncode, 0, verify_res.stderr)
        self.assertIn("8 IDs, 0 issues", verify_res.stdout)

        test_res = self._run_salus("test", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(test_res.returncode, 0, test_res.stderr)
        self.assertIn("8 passed, 0 failed, 0 errors", test_res.stdout)


class DicomMwlWireE2ETest(MwlProgramHarness):
    def test_salus_scu_scp_matrix_across_three_engines_and_both_syntaxes(self):
        cases = (
            (
                "ct_range",
                (
                    "SpecificCharacterSet=ISO_IR 192",
                    "Modality=CT",
                    "ScheduledStationAETitle=CT_SCANNER_01",
                    "ScheduledProcedureStepStartDate=20261211-20261212",
                ),
                (
                    "match sps=SPS-1001 acc=ACC-2026-001 mod=CT aet=CT_SCANNER_01 date=20261211 "
                    "pid=P-9001 name=KIM^MINJUN=김^민준 dob=19840512 study=2.25.97001.1 charset=ISO_IR 192",
                    "match sps=SPS-1002 acc=ACC-2026-002 mod=CT aet=CT_SCANNER_01 date=20261212 "
                    "pid=P-9002 name=KIM^MINJUN=김^민준 dob=19950820 study=2.25.97001.2 charset=ISO_IR 192",
                ),
                0,
            ),
            (
                "mr_korean_prefix",
                (
                    "SpecificCharacterSet=\\ISO 2022 IR 149",
                    "Modality=MR",
                    "ScheduledProcedureStepStartDate=20261211",
                    "PatientName=PARK^*",
                ),
                (
                    "match sps=SPS-1003 acc=ACC-2026-003 mod=MR aet=MR_SCANNER_02 date=20261211 "
                    "pid=P-9003 name=PARK^JIYUN=박^지윤 dob=19651102 study=2.25.97001.3 charset=\\ISO 2022 IR 149",
                ),
                0,
            ),
            (
                "exact_accession",
                ("SpecificCharacterSet=ISO_IR 192", "AccessionNumber=ACC-2026-004"),
                (
                    "match sps=SPS-1004 acc=ACC-2026-004 mod=CR aet=CR_ER_01 date=20261215 "
                    "pid=P-9004 name=CHOI^DOYUN=최^도윤 dob=20010209 study=2.25.97001.4 charset=ISO_IR 192",
                ),
                0,
            ),
            ("wildcard_guard", ("SpecificCharacterSet=ISO_IR 192", "Modality=CT", "PatientID=*"), (), 49153),
            (
                "unsupported_charset",
                ("SpecificCharacterSet=ISO_IR 100", "Modality=CT", "ScheduledProcedureStepStartDate=20261211"),
                (),
                49153,
            ),
            (
                "inverted_dates",
                ("SpecificCharacterSet=ISO_IR 192", "Modality=CT", "ScheduledProcedureStepStartDate=20261215-20261211"),
                (),
                49153,
            ),
            ("empty_scope", ("SpecificCharacterSet=ISO_IR 192",), (), 49153),
        )
        for engine in ENGINES:
            for syntax in ("explicit", "implicit"):
                for label, query_lines, expected_matches, expected_status in cases:
                    with self.subTest(engine=engine, syntax=syntax, case=label):
                        with self.running_scp(engine, "released") as port:
                            res = self.run_scu(engine, port, "SALUS", syntax, *query_lines)
                            self.assertEqual((res.returncode, res.stderr), (0, b""), res)
                            lines = res.stdout.decode("utf-8").splitlines()
                            self.assertEqual(
                                lines,
                                [*expected_matches, f"status {expected_status} syntax {syntax} released"],
                            )

    def test_raw_wire_undefined_sq_iso2022_multi_query_and_fail_closed(self):
        # 1. Raw SCU -> Salus MWL SCP across AST/MIR/native:
        #    - Undefined-length SQ + Undefined-length Item in Explicit & Implicit VR LE
        #    - Multi-query association: valid Korean ISO 2022 IR 149 -> 0xFF01 opt key -> 0xC001 -> 0xA900 -> release
        e3_expected_pn = (
            b"PARK^JIYUN=\x1b$)C"
            + "박".encode("euc_kr")
            + b"^\x1b$)C"
            + "지윤".encode("euc_kr")
        )
        for engine in ENGINES:
            with self.subTest(engine=engine, phase="multi_query_explicit_undef"):
                with self.running_scp(engine, "released") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, MWL_UID, [EXPLICIT_TS, IMPLICIT_TS])]))
                        kind, body = recv_pdu(peer)
                        self.assertEqual(kind, 2)
                        self.assertEqual(parse_associate_ac(body), {1: (0, EXPLICIT_TS)})

                        # Query 1: Explicit + Undefined-length SQ/Item, \ISO 2022 IR 149 + optional 0-len key (0010,0040)
                        q1 = (
                            elem(0x0008, 0x0005, b"CS", b"\\ISO 2022 IR 149", explicit=True)
                            + elem(0x0010, 0x0010, b"PN", b"PARK^*", explicit=True)
                            + elem(0x0010, 0x0040, b"CS", b"", explicit=True)
                            + sq_undef(
                                0x0040,
                                0x0100,
                                [item_undef(elem(0x0008, 0x0060, b"CS", b"MR", explicit=True))],
                                explicit=True,
                            )
                        )
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(101)) + pdv(1, 2, q1)))
                        r1 = recv_cfind_exchange(peer)
                        self.assertEqual([st for st, _ in r1], [0xFF01, 0])
                        self.assertIn(e3_expected_pn, r1[0][1])

                        # Query 2: Wildcard guard -> 0xC001 on same association
                        q2 = (
                            elem(0x0010, 0x0010, b"PN", b"*", explicit=True)
                            + sq_undef(0x0040, 0x0100, [item_undef(b"")], explicit=True)
                        )
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(102)) + pdv(1, 2, q2)))
                        self.assertEqual([(st, ds is None) for st, ds in recv_cfind_exchange(peer)], [(0xC001, True)])

                        # Query 3: Malformed non-SQ VR on (0040,0100) -> 0xA900, association stays alive
                        q3 = elem(0x0040, 0x0100, b"LO", b"BAD!", explicit=True)
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(103)) + pdv(1, 2, q3)))
                        self.assertEqual([(st, ds is None) for st, ds in recv_cfind_exchange(peer)], [(0xA900, True)])

                        # Query 4: Valid follow-up after errors -> SPS-1004
                        q4 = elem(0x0008, 0x0050, b"SH", b"ACC-2026-004", explicit=True)
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(104)) + pdv(1, 2, q4)))
                        r4 = recv_cfind_exchange(peer)
                        self.assertEqual([st for st, _ in r4], [0xFF00, 0])
                        self.assertIn(b"SPS-1004", r4[0][1])

                        clean_release(peer)

            with self.subTest(engine=engine, phase="implicit_undef_sq"):
                with self.running_scp(engine, "released") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, MWL_UID, [IMPLICIT_TS])]))
                        kind, body = recv_pdu(peer)
                        self.assertEqual((kind, parse_associate_ac(body)), (2, {1: (0, IMPLICIT_TS)}))
                        q = sq_undef(
                            0x0040,
                            0x0100,
                            [
                                item_undef(
                                    elem(0x0008, 0x0060, b"CS", b"CT", explicit=False)
                                    + elem(0x0040, 0x0002, b"DA", b"20261211-20261212", explicit=False)
                                )
                            ],
                            explicit=False,
                        )
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(201))))
                        peer.sendall(pdu(4, pdv(1, 2, q)))
                        rsp = recv_cfind_exchange(peer)
                        self.assertEqual([st for st, _ in rsp], [0xFF00, 0xFF00, 0])
                        self.assertIn(b"SPS-1001", rsp[0][1])
                        self.assertIn(b"SPS-1002", rsp[1][1])
                        clean_release(peer)

            with self.subTest(engine=engine, phase="called_ae_rejected"):
                with self.running_scp(engine, "rejected") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, MWL_UID, [IMPLICIT_TS])], called=b"UNKNOWN"))
                        self.assertEqual(recv_pdu(peer), (3, b"\x00\x01\x01\x07"))

            malformed_cases = (
                ("unterminated_sq", struct.pack("<HH", 0x0040, 0x0100) + b"SQ\x00\x00\xff\xff\xff\xff"),
                (
                    "out_of_order_tags",
                    elem(0x0010, 0x0010, b"PN", b"KIM^MIN*", explicit=True)
                    + elem(0x0008, 0x0050, b"SH", b"ACC-2026-001", explicit=True),
                ),
                (
                    "invalid_jis_escape",
                    elem(0x0008, 0x0005, b"CS", b"\\ISO 2022 IR 149", explicit=True)
                    + elem(0x0010, 0x0010, b"PN", b"PARK=\x1b$Bbad", explicit=True),
                ),
                (
                    "invalid_utf8_bytes",
                    elem(0x0008, 0x0005, b"CS", b"ISO_IR 192", explicit=True)
                    + elem(0x0010, 0x0010, b"PN", b"\xff\xfe", explicit=True),
                ),
                (
                    "invalid_da_date",
                    sq_undef(
                        0x0040,
                        0x0100,
                        [item_undef(elem(0x0040, 0x0002, b"DA", b"20261399", explicit=True))],
                        explicit=True,
                    ),
                ),
                (
                    "unknown_nonempty_key",
                    elem(0x0008, 0x0052, b"CS", b"STUDY", explicit=True),
                ),
            )
            for label, bad_id in malformed_cases:
                with self.subTest(engine=engine, malformed=label), self.running_scp(engine, "released") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, MWL_UID, [EXPLICIT_TS])]))
                        self.assertEqual(recv_pdu(peer)[0], 2)
                        peer.sendall(pdu(4, pdv(1, 3, cfind_rq_cmd(301)) + pdv(1, 2, bad_id)))
                        self.assertEqual([(st, ds is None) for st, ds in recv_cfind_exchange(peer)], [(0xA900, True)])
                        clean_release(peer)

    def test_raw_scp_pydicom_style_iso2022_undef_sq_decoded_by_salus_scu(self):
        # Raw SCP sends pydicom-style single ESC $)C across '^' inside Undefined-length SQ/Item.
        pn_pydicom_style = (
            b"PARK^JIYUN=\x1b$)C"
            + "박".encode("euc_kr")
            + b"^"
            + "지윤".encode("euc_kr")
        )
        rsp_dataset = (
            elem(0x0008, 0x0005, b"CS", b"\\ISO 2022 IR 149", explicit=True)
            + elem(0x0008, 0x0050, b"SH", b"ACC-2026-003", explicit=True)
            + elem(0x0010, 0x0010, b"PN", pn_pydicom_style, explicit=True)
            + elem(0x0010, 0x0020, b"LO", b"P-9003", explicit=True)
            + elem(0x0010, 0x0030, b"DA", b"19651102", explicit=True)
            + elem(0x0020, 0x000D, b"UI", b"2.25.97001.3", explicit=True)
            + sq_undef(
                0x0040,
                0x0100,
                [
                    item_undef(
                        elem(0x0008, 0x0060, b"CS", b"MR", explicit=True)
                        + elem(0x0040, 0x0001, b"AE", b"MR_SCANNER_02", explicit=True)
                        + elem(0x0040, 0x0002, b"DA", b"20261211", explicit=True)
                        + elem(0x0040, 0x0009, b"SH", b"SPS-1003", explicit=True)
                    )
                ],
                explicit=True,
            )
        )

        for engine in ENGINES:
            with self.subTest(engine=engine), socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as pool:
                listener.bind(("127.0.0.1", 0))
                listener.listen(1)
                listener.settimeout(8)

                def serve():
                    conn, _ = listener.accept()
                    with conn:
                        conn.settimeout(5)
                        kind, rq_body = recv_pdu(conn)
                        self.assertEqual(kind, 1)
                        ac_body = (
                            rq_body[:68]
                            + ul_item(16, APP_CONTEXT)
                            + ul_item(33, b"\x01\x00\x00\x00" + ul_item(64, EXPLICIT_TS))
                            + ul_item(80, ul_item(81, struct.pack(">I", 16384)) + ul_item(82, IMPLEMENTATION_UID))
                        )
                        conn.sendall(pdu(2, ac_body))
                        # Read command + dataset PDVs
                        for _ in range(2):
                            pk, _ = recv_pdu(conn)
                            self.assertEqual(pk, 4)
                        conn.sendall(pdu(4, pdv(1, 3, cfind_rsp_cmd(51966, 0xFF00, True))))
                        conn.sendall(pdu(4, pdv(1, 2, rsp_dataset)))
                        conn.sendall(pdu(4, pdv(1, 3, cfind_rsp_cmd(51966, 0x0000, False))))
                        rk, rb = recv_pdu(conn)
                        self.assertEqual((rk, rb), (5, bytes(4)))
                        conn.sendall(pdu(6, bytes(4)))

                fut = pool.submit(serve)
                res = self.run_scu(
                    engine,
                    listener.getsockname()[1],
                    "RAW_SCP",
                    "explicit",
                    "SpecificCharacterSet=\\ISO 2022 IR 149",
                    "Modality=MR",
                )
                fut.result(timeout=8)
                self.assertEqual((res.returncode, res.stderr), (0, b""), res)
                self.assertEqual(
                    res.stdout.decode("utf-8").splitlines(),
                    [
                        "match sps=SPS-1003 acc=ACC-2026-003 mod=MR aet=MR_SCANNER_02 date=20261211 "
                        "pid=P-9003 name=PARK^JIYUN=박^지윤 dob=19651102 study=2.25.97001.3 charset=\\ISO 2022 IR 149",
                        "status 0 syntax explicit released",
                    ],
                )


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class DicomMwlPynetdicomInteropTest(MwlProgramHarness):
    @staticmethod
    def _dataset_for_entry(entry: OracleEntry) -> "Dataset":
        ds = Dataset()
        if entry.charset == "ISO 2022 IR 149":
            ds.SpecificCharacterSet = ["", "ISO 2022 IR 149"]
        else:
            ds.SpecificCharacterSet = entry.charset
        ds.AccessionNumber = entry.accession_no
        ds.PatientName = entry.patient_name
        ds.PatientID = entry.patient_id
        ds.PatientBirthDate = str(entry.birth_date)
        ds.StudyInstanceUID = entry.study_uid
        sps = Dataset()
        sps.Modality = entry.modality
        sps.ScheduledStationAETitle = entry.station_aet
        sps.ScheduledProcedureStepStartDate = str(entry.start_date)
        sps.ScheduledProcedureStepID = entry.sps_id
        ds.ScheduledProcedureStepSequence = Sequence([sps])
        return ds

    @staticmethod
    def _mwl_query_ds(
        *,
        charset=None,
        modality: str = "",
        station_aet: str = "",
        start_date: str = "",
        accession: str = "",
        patient_id: str = "",
        patient_name: str = "",
    ) -> "Dataset":
        ds = Dataset()
        if charset is not None:
            ds.SpecificCharacterSet = charset
        ds.AccessionNumber = accession
        ds.PatientName = patient_name
        ds.PatientID = patient_id
        ds.PatientBirthDate = ""
        ds.StudyInstanceUID = ""
        sps = Dataset()
        sps.Modality = modality
        sps.ScheduledStationAETitle = station_aet
        sps.ScheduledProcedureStepStartDate = start_date
        sps.ScheduledProcedureStepID = ""
        ds.ScheduledProcedureStepSequence = Sequence([sps])
        return ds

    def test_pynetdicom_scu_against_salus_mwl_scp(self):
        for engine in ENGINES:
            for ts in (ExplicitVRLittleEndian, ImplicitVRLittleEndian):
                with self.subTest(engine=engine, ts=ts.name), self.running_scp(engine, "released") as port:
                    ae = AE(ae_title="PY_MWL_SCU")
                    ae.acse_timeout = 4
                    ae.dimse_timeout = 4
                    ae.network_timeout = 4
                    ae.add_requested_context(MWL_FIND, [ts])
                    assoc = ae.associate("127.0.0.1", port, ae_title="SALUS")
                    try:
                        self.assertTrue(assoc.is_established)

                        # 1. CT date range in ISO_IR 192 -> 2 Korean UTF-8 entries
                        q1 = self._mwl_query_ds(
                            charset="ISO_IR 192",
                            modality="CT",
                            station_aet="CT_SCANNER_01",
                            start_date="20261211-20261212",
                        )
                        r1 = list(assoc.send_c_find(q1, MWL_FIND, msg_id=1))
                        self.assertEqual([s.Status for s, _ in r1], [0xFF00, 0xFF00, 0])
                        self.assertEqual(
                            [ds.ScheduledProcedureStepSequence[0].ScheduledProcedureStepID for _, ds in r1[:-1]],
                            ["SPS-1001", "SPS-1002"],
                        )
                        self.assertEqual([str(ds.PatientName) for _, ds in r1[:-1]], ["KIM^MINJUN=김^민준"] * 2)

                        # 2. MR Korean prefix in ISO 2022 IR 149 -> 1 entry
                        q2 = self._mwl_query_ds(
                            charset="ISO 2022 IR 149",
                            modality="MR",
                            start_date="20261211",
                            patient_name="PARK^*",
                        )
                        r2 = list(assoc.send_c_find(q2, MWL_FIND, msg_id=2))
                        self.assertEqual([s.Status for s, _ in r2], [0xFF00, 0])
                        self.assertEqual(str(r2[0][1].PatientName), "PARK^JIYUN=박^지윤")
                        self.assertEqual(list(r2[0][1].SpecificCharacterSet), ["", "ISO 2022 IR 149"])

                        # 3. MR exact Korean PatientName encoded natively by pydicom (['', 'ISO 2022 IR 149'])
                        q3 = self._mwl_query_ds(
                            charset=["", "ISO 2022 IR 149"],
                            modality="MR",
                            patient_name="PARK^JIYUN=박^지윤",
                        )
                        r3 = list(assoc.send_c_find(q3, MWL_FIND, msg_id=3))
                        self.assertEqual([s.Status for s, _ in r3], [0xFF00, 0])
                        self.assertEqual(r3[0][1].AccessionNumber, "ACC-2026-003")

                        # 4. Exact accession match -> SPS-1004
                        q4 = self._mwl_query_ds(charset="ISO_IR 192", accession="ACC-2026-004")
                        r4 = list(assoc.send_c_find(q4, MWL_FIND, msg_id=4))
                        self.assertEqual([s.Status for s, _ in r4], [0xFF00, 0])
                        self.assertEqual(str(r4[0][1].PatientName), "CHOI^DOYUN=최^도윤")

                        # 5. Fail-closed policy guards -> 0xC001
                        for bad_idx, bad_q in enumerate((
                            self._mwl_query_ds(charset="ISO_IR 192", modality="CT", patient_id="*"),
                            self._mwl_query_ds(charset="ISO_IR 100", modality="CT", start_date="20261211"),
                            self._mwl_query_ds(charset="ISO_IR 192", modality="CT", start_date="20261215-20261211"),
                            self._mwl_query_ds(charset="ISO_IR 192"),
                        ), start=5):
                            bad_r = list(assoc.send_c_find(bad_q, MWL_FIND, msg_id=bad_idx))
                            self.assertEqual([(s.Status, d) for s, d in bad_r], [(0xC001, None)])

                        assoc.release()
                        self.assertTrue(assoc.is_released)
                    finally:
                        if assoc.is_established:
                            assoc.abort()

    def test_salus_mwl_scu_against_pynetdicom_scp(self):
        for engine in ENGINES:
            for syntax_label, ts in (("explicit", ExplicitVRLittleEndian), ("implicit", ImplicitVRLittleEndian)):
                with self.subTest(engine=engine, ts=ts.name):
                    seen_requests = []
                    released = threading.Event()
                    ae = AE(ae_title="PY_MWL_SCP")
                    ae.acse_timeout = 4
                    ae.dimse_timeout = 4
                    ae.network_timeout = 4
                    ae.add_supported_context(MWL_FIND, [ts])

                    def on_find(event):
                        req = event.identifier
                        sps0 = req.ScheduledProcedureStepSequence[0]
                        mod = str(sps0.get("Modality", ""))
                        cs = req.get("SpecificCharacterSet", "")
                        if isinstance(cs, (list, tuple)):
                            cs = "\\".join(cs)
                        seen_requests.append((str(cs), mod, str(req.get("PatientName", ""))))
                        if mod == "CT":
                            yield 0xFF00, self._dataset_for_entry(ORACLE_ENTRIES[0])
                            yield 0xFF00, self._dataset_for_entry(ORACLE_ENTRIES[1])
                        elif mod == "MR":
                            yield 0xFF00, self._dataset_for_entry(ORACLE_ENTRIES[2])

                    server = ae.start_server(
                        ("127.0.0.1", 0),
                        block=False,
                        evt_handlers=[(evt.EVT_C_FIND, on_find), (evt.EVT_RELEASED, lambda _: released.set())],
                    )
                    try:
                        port = server.server_address[1]
                        r1 = self.run_scu(
                            engine,
                            port,
                            "PY_MWL_SCP",
                            syntax_label,
                            "SpecificCharacterSet=ISO_IR 192",
                            "Modality=CT",
                            "ScheduledProcedureStepStartDate=20261211-20261212",
                        )
                        self.assertEqual((r1.returncode, r1.stderr), (0, b""), r1)
                        self.assertEqual(
                            r1.stdout.decode("utf-8").splitlines(),
                            [
                                "match sps=SPS-1001 acc=ACC-2026-001 mod=CT aet=CT_SCANNER_01 date=20261211 "
                                "pid=P-9001 name=KIM^MINJUN=김^민준 dob=19840512 study=2.25.97001.1 charset=ISO_IR 192",
                                "match sps=SPS-1002 acc=ACC-2026-002 mod=CT aet=CT_SCANNER_01 date=20261212 "
                                "pid=P-9002 name=KIM^MINJUN=김^민준 dob=19950820 study=2.25.97001.2 charset=ISO_IR 192",
                                f"status 0 syntax {syntax_label} released",
                            ],
                        )
                        self.assertTrue(released.wait(2))
                        released.clear()

                        r2 = self.run_scu(
                            engine,
                            port,
                            "PY_MWL_SCP",
                            syntax_label,
                            "SpecificCharacterSet=\\ISO 2022 IR 149",
                            "Modality=MR",
                            "PatientName=PARK^JIYUN=박^지윤",
                        )
                        self.assertEqual((r2.returncode, r2.stderr), (0, b""), r2)
                        self.assertEqual(
                            r2.stdout.decode("utf-8").splitlines(),
                            [
                                "match sps=SPS-1003 acc=ACC-2026-003 mod=MR aet=MR_SCANNER_02 date=20261211 "
                                "pid=P-9003 name=PARK^JIYUN=박^지윤 dob=19651102 study=2.25.97001.3 charset=\\ISO 2022 IR 149",
                                f"status 0 syntax {syntax_label} released",
                            ],
                        )
                        self.assertTrue(released.wait(2))
                        self.assertEqual(
                            seen_requests,
                            [
                                ("ISO_IR 192", "CT", ""),
                                ("\\ISO 2022 IR 149", "MR", "PARK^JIYUN=박^지윤"),
                            ],
                        )
                    finally:
                        server.shutdown()
                        server.server_close()


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
