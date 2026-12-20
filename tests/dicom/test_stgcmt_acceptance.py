"""Issue #102 DICOM Storage Commitment Push Model acceptance, durability, wire, and interop tests.

Covers:
1. 3-engine (AST/MIR/LLVM native) scenario harness parity in examples/dicom_stgcmt/main.sal.
2. Real POSIX fsync durability & Adler-32 checksum verification, same-association & reverse-association
   delayed N-ACTION / N-EVENT-REPORT flows across SCP/SCU process restarts, and fail-closed wire guards.
3. Bidirectional live interoperability with pynetdicom when installed.
"""
import contextlib
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import os
from pathlib import Path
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
    from pydicom.uid import UID, ExplicitVRLittleEndian, ImplicitVRLittleEndian
    from pynetdicom import AE, build_role, evt
    HAS_PYNETDICOM = True
except ImportError:
    Dataset = Sequence = UID = None
    ExplicitVRLittleEndian = ImplicitVRLittleEndian = None
    AE = build_role = evt = None
    HAS_PYNETDICOM = False

ROOT = Path(__file__).resolve().parents[2]
BINARY = Path(
    os.environ.get("SALUS_DICOM_COMPILER")
    or os.environ.get("SALUS_BIN")
    or ROOT / "compiler/prototype/build/salus"
).resolve()
ENTRY = ROOT / "examples/dicom_stgcmt/main.sal"
PROJECT = ROOT / "examples/dicom_stgcmt/dicom_stgcmt.salproj"
SCP_SOURCE = Path("examples/dicom_stgcmt/stgcmt_scp.sal")
SCU_SOURCE = Path("examples/dicom_stgcmt/stgcmt_scu.sal")
ENGINES = ("ast", "mir", "native")

APP_CONTEXT = b"1.2.840.10008.3.1.1.1"
STGCMT_CLASS_B = b"1.2.840.10008.1.20.1"
STGCMT_INST_B = b"1.2.840.10008.1.20.1.1"
STGCMT_CLASS_S = "1.2.840.10008.1.20.1"
STGCMT_INST_S = "1.2.840.10008.1.20.1.1"
CT_CLASS = "1.2.840.10008.5.1.4.1.1.2"
MR_CLASS = "1.2.840.10008.5.1.4.1.1.4"
CR_CLASS = "1.2.840.10008.5.1.4.1.1.1"
SC_CLASS = "1.2.840.10008.5.1.4.1.1.7"
UNSUPPORTED_CLASS = "1.2.840.10008.5.1.4.1.1.999"
IMPLICIT_TS = b"1.2.840.10008.1.2"
EXPLICIT_TS = b"1.2.840.10008.1.2.1"
IMPLEMENTATION_UID = b"1.2.826.0.1.3680043.10.987.2"


@dataclass(frozen=True)
class OracleInstance:
    uid: str
    supported: bool
    present: bool
    fsynced: bool
    checksum_ok: bool


@dataclass(frozen=True)
class OracleJournal:
    tx_uid: str
    created_tick: int
    max_delay_ticks: int
    already_resolved: bool
    restarted_before_reply: bool


def oracle_eval_instance(inst: OracleInstance) -> str:
    if not inst.supported:
        return "FAIL_0122_UNSUPPORTED_CLASS"
    if not inst.present:
        return "FAIL_0112_NO_SUCH_OBJECT"
    if not (inst.fsynced and inst.checksum_ok):
        return "FAIL_0110_PROCESSING_FAILURE"
    return "COMMITTED"


def oracle_build_report(tx_uid: str, instances):
    statuses = [oracle_eval_instance(i) for i in instances]
    committed = sum(1 for s in statuses if s == "COMMITTED")
    failed = len(statuses) - committed
    event_type = 1 if failed == 0 else 2
    return {
        "tx_uid": tx_uid,
        "event_type": event_type,
        "committed": committed,
        "failed": failed,
        "statuses": statuses,
    }


def oracle_reconcile(journal: OracleJournal, report: dict, reply_tick: int):
    if journal.already_resolved:
        return ("DUPLICATE_IGNORED", report["event_type"], report["committed"], report["failed"], False)
    elapsed = reply_tick - journal.created_tick
    if elapsed > journal.max_delay_ticks and not journal.restarted_before_reply:
        return ("EXPIRED_RETRY_NEEDED", 2, 0, 3, False)
    all_committed = (
        journal.tx_uid == report["tx_uid"]
        and report["event_type"] == 1
        and report["failed"] == 0
    )
    if journal.restarted_before_reply:
        return ("RECOVERED_AFTER_BOOT", report["event_type"], report["committed"], report["failed"], all_committed)
    if not all_committed:
        return ("PARTIAL_RESOLVED", report["event_type"], report["committed"], report["failed"], False)
    return ("DELAYED_RESOLVED", report["event_type"], report["committed"], report["failed"], True)


def expected_oracle_lines():
    d1 = OracleInstance("2.25.102.1", True, True, True, True)
    d2 = OracleInstance("2.25.102.2", True, True, True, True)
    d3 = OracleInstance("2.25.102.3", True, True, True, True)
    unflushed_2 = OracleInstance("2.25.102.2", True, True, False, True)
    missing_3 = OracleInstance("2.25.102.3", True, False, False, False)

    rep_full = oracle_build_report("2.25.901.1", [d1, d2, d3])
    rep_partial = oracle_build_report("2.25.902.1", [d1, unflushed_2, missing_3])

    lines = ["STGCMT SOP=1.2.840.10008.1.20.1 INST=1.2.840.10008.1.20.1.1"]

    def fmt_line(label, res):
        phase, ev, c, f, allow = res
        return f"SCENARIO {label}: phase={phase} event={ev} committed={c} failed={f} delete={'ALLOW_ALL' if allow else 'HOLD'}"

    lines.append(fmt_line(
        "delayed_full_commit",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, False), rep_full, 240),
    ))
    lines.append(fmt_line(
        "partial_failure",
        oracle_reconcile(OracleJournal("2.25.902.1", 100, 300, False, False), rep_partial, 120),
    ))
    gates = [s == "COMMITTED" for s in rep_partial["statuses"]]
    lines.append(
        f"PARTIAL_DELETE_GATE: i1={str(gates[0]).lower()} i2={str(gates[1]).lower()} i3={str(gates[2]).lower()}"
    )
    lines.append(fmt_line(
        "expired_delay",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, False), rep_full, 450),
    ))
    lines.append(fmt_line(
        "restart_full_recovery",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, True), rep_full, 520),
    ))
    lines.append(fmt_line(
        "restart_partial_recovery",
        oracle_reconcile(OracleJournal("2.25.902.1", 100, 300, False, True), rep_partial, 530),
    ))
    lines.append(fmt_line(
        "duplicate_reply",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, True, False), rep_full, 600),
    ))
    return lines


def pdu(kind: int, body: bytes) -> bytes:
    return struct.pack(">BBI", kind, 0, len(body)) + body


def ul_item(kind: int, body: bytes) -> bytes:
    return struct.pack(">BBH", kind, 0, len(body)) + body


def pdv(context: int, flags: int, fragment: bytes) -> bytes:
    return struct.pack(">IBB", len(fragment) + 2, context, flags) + fragment


def role_item(sop_class: bytes, scu: int, scp: int) -> bytes:
    return ul_item(84, struct.pack(">H", len(sop_class)) + sop_class + bytes((scu, scp)))


def associate_rq(
    contexts,
    *,
    called: bytes = b"SALUS",
    calling: bytes = b"STGCMT_RAW",
    max_pdu: int = 16384,
    extra_user: bytes = b"",
) -> bytes:
    fixed = struct.pack(">H2x16s16s32x", 1, called.ljust(16), calling.ljust(16))
    pres = b"".join(
        ul_item(32, bytes((cid, 0, 0, 0)) + ul_item(48, sop) + b"".join(ul_item(64, ts) for ts in syntaxes))
        for cid, sop, syntaxes in contexts
    )
    user = ul_item(81, struct.pack(">I", max_pdu)) + ul_item(82, IMPLEMENTATION_UID) + extra_user
    return pdu(1, fixed + ul_item(16, APP_CONTEXT) + pres + ul_item(80, user))


def us(value: int) -> bytes:
    return struct.pack("<H", value)


def command_bytes(fields) -> bytes:
    encoded = b"".join(struct.pack("<HHI", 0, tag, len(val)) + val for tag, val in fields)
    return struct.pack("<HHII", 0, 0, 4, len(encoded)) + encoded


def pad_uid(uid: bytes) -> bytes:
    return uid + (b"\0" if len(uid) % 2 else b"")


def n_action_rq_cmd(
    msg_id: int,
    *,
    sop_class: bytes = STGCMT_CLASS_B,
    sop_inst: bytes = STGCMT_INST_B,
    action_type: int = 1,
    dataset_type: int = 0x0000,
) -> bytes:
    return command_bytes((
        (0x0003, pad_uid(sop_class)),
        (0x0100, us(0x0130)),
        (0x0110, us(msg_id)),
        (0x0800, us(dataset_type)),
        (0x1001, pad_uid(sop_inst)),
        (0x1008, us(action_type)),
    ))


def n_event_report_rq_cmd(
    msg_id: int,
    event_type: int,
    *,
    sop_class: bytes = STGCMT_CLASS_B,
    sop_inst: bytes = STGCMT_INST_B,
) -> bytes:
    return command_bytes((
        (0x0002, pad_uid(sop_class)),
        (0x0100, us(0x0100)),
        (0x0110, us(msg_id)),
        (0x0800, us(0x0000)),
        (0x1000, pad_uid(sop_inst)),
        (0x1002, us(event_type)),
    ))


def n_event_report_rsp_cmd(msg_id: int, event_type: int, status: int = 0) -> bytes:
    return command_bytes((
        (0x0002, pad_uid(STGCMT_CLASS_B)),
        (0x0100, us(0x8100)),
        (0x0120, us(msg_id)),
        (0x0800, us(0x0101)),
        (0x0900, us(status)),
        (0x1000, pad_uid(STGCMT_INST_B)),
        (0x1002, us(event_type)),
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


def parse_top_level_tags(data: bytes, *, explicit: bool) -> list[tuple[int, int, bytes]]:
    tags = []
    pos = 0
    while pos < len(data):
        group, number = struct.unpack_from("<HH", data, pos)
        if not explicit:
            length = struct.unpack_from("<I", data, pos + 4)[0]
            start = pos + 8
        else:
            vr = data[pos + 4:pos + 6]
            if vr in (b"OB", b"OW", b"SQ", b"UN", b"UC", b"UR", b"UT"):
                length = struct.unpack_from("<I", data, pos + 8)[0]
                start = pos + 12
            else:
                length = struct.unpack_from("<H", data, pos + 6)[0]
                start = pos + 8
        tags.append((group, number, data[start:start + length]))
        pos = start + length
    return tags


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


def recv_dimse_message(sock: socket.socket):
    cmd_buf = bytearray()
    data_buf = bytearray()
    cmd_done = False
    while True:
        kind, body = recv_pdu(sock)
        if kind != 4:
            raise AssertionError(f"expected P-DATA-TF, got PDU kind={kind}")
        pos = 0
        while pos < len(body):
            length, ctx, flags = struct.unpack_from(">IBB", body, pos)
            frag = body[pos + 6:pos + 4 + length]
            pos += 4 + length
            if flags & 1:
                cmd_buf.extend(frag)
                if flags & 2:
                    fields = fields_in(bytes(cmd_buf))
                    dtype = struct.unpack("<H", fields[0x0800])[0]
                    cmd_buf.clear()
                    if dtype == 0x0101:
                        return ctx, fields, None
                    cmd_done = True
                    saved_fields = fields
                    saved_ctx = ctx
            else:
                if not cmd_done:
                    raise AssertionError("data fragment before command finished")
                data_buf.extend(frag)
                if flags & 2:
                    return saved_ctx, saved_fields, bytes(data_buf)


def clean_release(sock: socket.socket):
    sock.sendall(pdu(5, bytes(4)))
    if recv_pdu(sock) != (6, bytes(4)):
        raise AssertionError("release not acknowledged")
    sock.shutdown(socket.SHUT_WR)


class DicomStgcmtAcceptanceTest(unittest.TestCase):
    def _run_salus(self, *args):
        return subprocess.run(
            [str(BINARY), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def test_three_engines_match_independent_oracle(self):
        expected = expected_oracle_lines()

        ast_res = self._run_salus("run", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
        self.assertEqual(ast_res.stdout.splitlines(), expected)

        mir_res = self._run_salus("run", "--engine", "mir", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
        self.assertEqual(mir_res.stdout, ast_res.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "dicom_stgcmt"
            build_res = self._run_salus("build", "-o", str(exe), str(ENTRY.relative_to(ROOT)))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

    def test_salproj_verify_and_tests_pass(self):
        verify_res = self._run_salus("verify", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(verify_res.returncode, 0, verify_res.stderr)
        self.assertIn("9 IDs, 0 issues", verify_res.stdout)

        test_res = self._run_salus("test", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(test_res.returncode, 0, test_res.stderr)
        self.assertIn("8 passed, 0 failed, 0 errors", test_res.stdout)


class StgcmtProgramHarness(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus-stgcmt-wire-")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.native = {}
        flags = ["--sanitize-native"] if os.environ.get("SALUS_DICOM_SANITIZE_NATIVE") == "1" else []
        for name, src in (("stgcmt_scp", SCP_SOURCE), ("stgcmt_scu", SCU_SOURCE)):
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
        src = SCP_SOURCE if app == "stgcmt_scp" else SCU_SOURCE
        return [BINARY, "run", "--engine", engine, src]

    def _start_ready_process(self, argv, stdin_payload: str):
        proc = subprocess.Popen(
            argv,
            cwd=ROOT,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            proc.stdin.write(stdin_payload.encode("utf-8"))
            proc.stdin.close()
            proc.stdin = None
            with selectors.DefaultSelector() as monitor:
                monitor.register(proc.stdout, selectors.EVENT_READ)
                if not monitor.select(10):
                    proc.kill()
                    out, err = proc.communicate()
                    self.fail(f"process did not announce ready port: out={out!r} err={err!r}")
            line = proc.stdout.readline().decode("utf-8")
            self.assertRegex(line, r"^ready [1-9][0-9]*\n$", line)
            return proc, int(line.split()[1])
        except Exception:
            if proc.poll() is None:
                proc.kill()
            proc.communicate()
            raise

    @contextlib.contextmanager
    def running_scp(self, engine: str, mode: str, archive_dir: Path, journal_arg: str, expected_outcome: str = "released"):
        payload = "\n".join((mode, str(archive_dir), journal_arg)) + "\n"
        proc, port = self._start_ready_process(self.entry(engine, "stgcmt_scp"), payload)
        with proc:
            try:
                yield port
                out, err = proc.communicate(timeout=10)
                self.assertEqual((proc.returncode, out.decode("utf-8"), err), (0, f"{expected_outcome}\n", b""))
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.communicate()

    @contextlib.contextmanager
    def running_scu_listener(self, engine: str, scu_journal: Path, reply_tick: int, restarted: int, require_scp_role: int):
        payload = "\n".join(("listen", str(scu_journal), str(reply_tick), str(restarted), str(require_scp_role))) + "\n"
        proc, port = self._start_ready_process(self.entry(engine, "stgcmt_scu"), payload)
        captured = {}
        with proc:
            try:
                yield port, captured
                out, err = proc.communicate(timeout=10)
                captured["returncode"] = proc.returncode
                captured["lines"] = out.decode("utf-8").splitlines()
                captured["stderr"] = err
                self.assertEqual((proc.returncode, err), (0, b""), (out, err))
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.communicate()

    def run_publish(self, engine: str, archive_dir: Path, uid: str, body_text: str, write_receipt: bool):
        payload = "\n".join(("publish", str(archive_dir), uid, body_text, "1" if write_receipt else "0")) + "\n"
        res = subprocess.run(self.entry(engine, "stgcmt_scp"), cwd=ROOT, input=payload.encode("utf-8"), capture_output=True, timeout=15)
        self.assertEqual((res.returncode, res.stderr), (0, b""), res)
        return res.stdout.decode("utf-8").strip()

    def run_notify(self, engine: str, scp_journal: Path, port: int, called_ae: str, syntax: str, role_mode: str):
        payload = "\n".join(("notify", str(scp_journal), str(port), called_ae, syntax, role_mode)) + "\n"
        return subprocess.run(self.entry(engine, "stgcmt_scp"), cwd=ROOT, input=payload.encode("utf-8"), capture_output=True, timeout=15)

    def run_scu_same(self, engine: str, port: int, called_ae: str, syntax: str, role_mode: str, tx_uid: str, items):
        lines = ["same", str(port), called_ae, syntax, role_mode, tx_uid]
        for cls, inst in items:
            lines.append(f"{cls}|{inst}")
        lines.append("")
        payload = "\n".join(lines) + "\n"
        return subprocess.run(self.entry(engine, "stgcmt_scu"), cwd=ROOT, input=payload.encode("utf-8"), capture_output=True, timeout=15)

    def run_scu_request(self, engine: str, port: int, called_ae: str, syntax: str, scu_journal: Path, tx_uid: str, created_tick: int, max_delay: int, items):
        lines = ["request", str(port), called_ae, syntax, str(scu_journal), tx_uid, str(created_tick), str(max_delay)]
        for cls, inst in items:
            lines.append(f"{cls}|{inst}")
        lines.append("")
        payload = "\n".join(lines) + "\n"
        return subprocess.run(self.entry(engine, "stgcmt_scu"), cwd=ROOT, input=payload.encode("utf-8"), capture_output=True, timeout=15)


class DicomStgcmtWireE2ETest(StgcmtProgramHarness):
    def test_fsync_durability_and_partial_failure_same_association(self):
        for engine in ENGINES:
            for syntax in ("explicit", "implicit"):
                with self.subTest(engine=engine, syntax=syntax):
                    work = Path(tempfile.mkdtemp(dir=self.scratch.name, prefix=f"same-{engine}-{syntax}-"))
                    archive = work / "archive"
                    archive.mkdir()

                    # 1. Durable instances -> COMMITTED + EventTypeID=1 + ALLOW_ALL
                    u1, u2 = "2.25.1020.1", "2.25.1020.2"
                    pub1 = self.run_publish(engine, archive, u1, "CT_PIXEL_DATA_1", True)
                    self.assertIn("fsync=1", pub1)
                    self.run_publish(engine, archive, u2, "MR_PIXEL_DATA_2", True)

                    with self.running_scp(engine, "serve_same", archive, "-") as port:
                        res_ok = self.run_scu_same(
                            engine, port, "SALUS", syntax, "both", "2.25.9010.1",
                            ((CT_CLASS, u1), (MR_CLASS, u2)),
                        )
                    self.assertEqual((res_ok.returncode, res_ok.stderr), (0, b""), res_ok)
                    self.assertEqual(
                        res_ok.stdout.decode("utf-8").splitlines(),
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=true",
                            f"report tx=2.25.9010.1 event=1 committed=2 failed=0 gate=ALLOW_ALL syntax={syntax} released",
                        ],
                    )

                    # 2. Mixed durable, unflushed (0x0110), bit-flipped checksum (0x0110), missing (0x0112), unsupported (0x0122)
                    u_unflushed = "2.25.1020.3"
                    u_tampered = "2.25.1020.4"
                    u_missing = "2.25.1020.5"
                    u_unsupp = "2.25.1020.6"
                    self.run_publish(engine, archive, u_unflushed, "VOLATILE_PAGE_CACHE", False)
                    self.run_publish(engine, archive, u_tampered, "GOOD_PAYLOAD_AAA", True)
                    dcm_tamper = archive / f"{u_tampered}.dcm"
                    raw = bytearray(dcm_tamper.read_bytes())
                    raw[-1] ^= 0x01
                    dcm_tamper.write_bytes(bytes(raw))
                    self.run_publish(engine, archive, u_unsupp, "UNSUPPORTED_BODY", True)

                    with self.running_scp(engine, "serve_same", archive, "-") as port:
                        res_part = self.run_scu_same(
                            engine, port, "SALUS", syntax, "both", "2.25.9010.2",
                            (
                                (CT_CLASS, u1),
                                (MR_CLASS, u_unflushed),
                                (CR_CLASS, u_tampered),
                                (SC_CLASS, u_missing),
                                (UNSUPPORTED_CLASS, u_unsupp),
                            ),
                        )
                    self.assertEqual((res_part.returncode, res_part.stderr), (0, b""), res_part)
                    self.assertEqual(
                        res_part.stdout.decode("utf-8").splitlines(),
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=FAIL_0110_PROCESSING_FAILURE class={MR_CLASS} inst={u_unflushed} reason=272 delete=false",
                            f"item state=FAIL_0110_PROCESSING_FAILURE class={CR_CLASS} inst={u_tampered} reason=272 delete=false",
                            f"item state=FAIL_0112_NO_SUCH_OBJECT class={SC_CLASS} inst={u_missing} reason=274 delete=false",
                            f"item state=FAIL_0122_UNSUPPORTED_CLASS class={UNSUPPORTED_CLASS} inst={u_unsupp} reason=290 delete=false",
                            f"report tx=2.25.9010.2 event=2 committed=1 failed=4 gate=HOLD syntax={syntax} released",
                        ],
                    )

    def test_reverse_association_restart_recovery_expiry_and_duplicate(self):
        for engine in ENGINES:
            for syntax in ("explicit", "implicit"):
                with self.subTest(engine=engine, syntax=syntax):
                    work = Path(tempfile.mkdtemp(dir=self.scratch.name, prefix=f"async-{engine}-{syntax}-"))
                    archive = work / "archive"
                    archive.mkdir()
                    u1, u2, u3 = "2.25.1030.1", "2.25.1030.2", "2.25.1030.3"
                    for u in (u1, u2, u3):
                        self.run_publish(engine, archive, u, f"DURABLE_{u}", True)
                    items_all = ((CT_CLASS, u1), (MR_CLASS, u2), (CR_CLASS, u3))

                    # A. Full commit across SCU exit + restart (RECOVERED_AFTER_BOOT, strict PS3.4 role_mode=scp)
                    scp_j1 = work / "scp1.j"
                    scu_j1 = work / "scu1.j"
                    with self.running_scp(engine, "serve_async", archive, str(scp_j1)) as scp_port:
                        req_res = self.run_scu_request(engine, scp_port, "SALUS", syntax, scu_j1, "2.25.9100.1", 100, 300, items_all)
                        self.assertEqual((req_res.returncode, req_res.stderr), (0, b""), req_res)
                        self.assertEqual(req_res.stdout.decode("utf-8").splitlines(), [f"requested tx=2.25.9100.1 status=0 syntax={syntax} released"])

                    with self.running_scu_listener(engine, scu_j1, 520, 1, 1) as (cb_port, cap1):
                        not_res = self.run_notify(engine, scp_j1, cb_port, "SALUS_SCU", syntax, "scp")
                        self.assertEqual((not_res.returncode, not_res.stderr), (0, b""), not_res)
                        self.assertEqual(not_res.stdout.decode("utf-8").splitlines(), [f"notified tx=2.25.9100.1 event=1 committed=3 failed=0 status=0 syntax={syntax} released"])
                    self.assertEqual(
                        cap1["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=true",
                            f"item state=COMMITTED class={CR_CLASS} inst={u3} reason=0 delete=true",
                            "reconciled tx=2.25.9100.1 phase=RECOVERED_AFTER_BOOT event=1 committed=3 failed=0 gate=ALLOW_ALL role_scp=1 released",
                        ],
                    )

                    # B. Duplicate N-EVENT-REPORT replay on resolved SCU journal -> DUPLICATE_IGNORED + HOLD + delete=false
                    with self.running_scu_listener(engine, scu_j1, 600, 0, 1) as (cb_port, cap_dup):
                        not_dup = self.run_notify(engine, scp_j1, cb_port, "SALUS_SCU", syntax, "scp")
                        self.assertEqual((not_dup.returncode, not_dup.stderr), (0, b""), not_dup)
                    self.assertEqual(
                        cap_dup["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=false",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=false",
                            f"item state=COMMITTED class={CR_CLASS} inst={u3} reason=0 delete=false",
                            "reconciled tx=2.25.9100.1 phase=DUPLICATE_IGNORED event=1 committed=3 failed=0 gate=HOLD role_scp=1 released",
                        ],
                    )

                    # C. Partial failure after restart -> RECOVERED_AFTER_BOOT + event=2 + HOLD (1 committed delete=true)
                    u_unflushed = "2.25.1030.4"
                    u_missing = "2.25.1030.5"
                    self.run_publish(engine, archive, u_unflushed, "NO_FSYNC", False)
                    scp_j2 = work / "scp2.j"
                    scu_j2 = work / "scu2.j"
                    part_items = ((CT_CLASS, u1), (MR_CLASS, u_unflushed), (SC_CLASS, u_missing))
                    with self.running_scp(engine, "serve_async", archive, str(scp_j2)) as scp_port:
                        r2 = self.run_scu_request(engine, scp_port, "SALUS", syntax, scu_j2, "2.25.9100.2", 100, 300, part_items)
                        self.assertEqual(r2.returncode, 0, r2)
                    with self.running_scu_listener(engine, scu_j2, 530, 1, 1) as (cb_port, cap2):
                        n2 = self.run_notify(engine, scp_j2, cb_port, "SALUS_SCU", syntax, "scp")
                        self.assertEqual(n2.returncode, 0, n2)
                    self.assertEqual(
                        cap2["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=FAIL_0110_PROCESSING_FAILURE class={MR_CLASS} inst={u_unflushed} reason=272 delete=false",
                            f"item state=FAIL_0112_NO_SUCH_OBJECT class={SC_CLASS} inst={u_missing} reason=274 delete=false",
                            "reconciled tx=2.25.9100.2 phase=RECOVERED_AFTER_BOOT event=2 committed=1 failed=2 gate=HOLD role_scp=1 released",
                        ],
                    )

                    # D. Within-window DELAYED_RESOLVED vs EXPIRED_RETRY_NEEDED
                    scp_j3 = work / "scp3.j"
                    scu_j3 = work / "scu3.j"
                    with self.running_scp(engine, "serve_async", archive, str(scp_j3)) as scp_port:
                        r3 = self.run_scu_request(engine, scp_port, "SALUS", syntax, scu_j3, "2.25.9100.3", 100, 300, items_all)
                        self.assertEqual(r3.returncode, 0, r3)
                    scu_j3_exp = work / "scu3_exp.j"
                    scu_j3_exp.write_text(scu_j3.read_text(encoding="utf-8"), encoding="utf-8")

                    with self.running_scu_listener(engine, scu_j3, 240, 0, 1) as (cb_port, cap3):
                        n3 = self.run_notify(engine, scp_j3, cb_port, "SALUS_SCU", syntax, "scp")
                        self.assertEqual(n3.returncode, 0, n3)
                    self.assertEqual(
                        cap3["lines"][-1],
                        "reconciled tx=2.25.9100.3 phase=DELAYED_RESOLVED event=1 committed=3 failed=0 gate=ALLOW_ALL role_scp=1 released",
                    )

                    with self.running_scu_listener(engine, scu_j3_exp, 450, 0, 1) as (cb_port, cap_exp):
                        n_exp = self.run_notify(engine, scp_j3, cb_port, "SALUS_SCU", syntax, "scp")
                        self.assertEqual(n_exp.returncode, 0, n_exp)
                    self.assertEqual(
                        cap_exp["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=false",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=false",
                            f"item state=COMMITTED class={CR_CLASS} inst={u3} reason=0 delete=false",
                            "reconciled tx=2.25.9100.3 phase=EXPIRED_RETRY_NEEDED event=2 committed=0 failed=3 gate=HOLD role_scp=1 released",
                        ],
                    )

    def test_raw_wire_protocol_undef_sq_tag_order_and_fail_closed(self):
        for engine in ENGINES:
            work = Path(tempfile.mkdtemp(dir=self.scratch.name, prefix=f"raw-{engine}-"))
            archive = work / "archive"
            archive.mkdir()
            u_ok = "2.25.1040.1"
            u_miss = "2.25.1040.2"
            u_unflushed = "2.25.1040.3"
            self.run_publish(engine, archive, u_ok, "RAW_WIRE_OK", True)
            self.run_publish(engine, archive, u_unflushed, "RAW_NO_FSYNC", False)

            # 1. Multi-request association: all DIMSE-N error codes + undef SQ + tag-order verification + final success
            with self.subTest(engine=engine, phase="multi_request_explicit"):
                with self.running_scp(engine, "serve_same", archive, "-") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, STGCMT_CLASS_B, [EXPLICIT_TS, IMPLICIT_TS])]))
                        kind, _ = recv_pdu(peer)
                        self.assertEqual(kind, 2)

                        valid_item = item_undef(
                            elem(0x0008, 0x1150, b"UI", CT_CLASS.encode("ascii"), explicit=True)
                            + elem(0x0008, 0x1155, b"UI", u_ok.encode("ascii"), explicit=True)
                        )
                        valid_ds = (
                            elem(0x0008, 0x1195, b"UI", b"2.25.9200.1", explicit=True)
                            + sq_undef(0x0008, 0x1199, [valid_item], explicit=True)
                        )

                        bad_cases = (
                            ("0x0123_action_type", n_action_rq_cmd(1, action_type=2), valid_ds, 0x0123),
                            ("0x0112_inst_uid", n_action_rq_cmd(2, sop_inst=b"1.2.3.4"), valid_ds, 0x0112),
                            ("0x0118_class_uid", n_action_rq_cmd(3, sop_class=b"1.2.840.10008.1.1"), valid_ds, 0x0118),
                            ("0x0120_no_dataset", n_action_rq_cmd(4, dataset_type=0x0101), None, 0x0120),
                            (
                                "0x0120_missing_tx",
                                n_action_rq_cmd(5),
                                sq_undef(0x0008, 0x1199, [valid_item], explicit=True),
                                0x0120,
                            ),
                            (
                                "0x0115_empty_sq",
                                n_action_rq_cmd(6),
                                elem(0x0008, 0x1195, b"UI", b"2.25.9200.6", explicit=True)
                                + sq_undef(0x0008, 0x1199, [], explicit=True),
                                0x0115,
                            ),
                            (
                                "0x0115_path_traversal",
                                n_action_rq_cmd(7),
                                elem(0x0008, 0x1195, b"UI", b"2.25.9200.7", explicit=True)
                                + sq_undef(
                                    0x0008,
                                    0x1199,
                                    [item_undef(
                                        elem(0x0008, 0x1150, b"UI", CT_CLASS.encode("ascii"), explicit=True)
                                        + elem(0x0008, 0x1155, b"UI", b"2.25/../escape", explicit=True)
                                    )],
                                    explicit=True,
                                ),
                                0x0115,
                            ),
                            (
                                "0x0115_out_of_order_tags",
                                n_action_rq_cmd(8),
                                sq_undef(0x0008, 0x1199, [valid_item], explicit=True)
                                + elem(0x0008, 0x1195, b"UI", b"2.25.9200.8", explicit=True),
                                0x0115,
                            ),
                            (
                                "0x0115_unterminated_sq",
                                n_action_rq_cmd(9),
                                elem(0x0008, 0x1195, b"UI", b"2.25.9200.9", explicit=True)
                                + struct.pack("<HH", 0x0008, 0x1199) + b"SQ\x00\x00\xff\xff\xff\xff",
                                0x0115,
                            ),
                        )
                        for _lbl, cmd_b, ds_b, expected_st in bad_cases:
                            if ds_b is None:
                                peer.sendall(pdu(4, pdv(1, 3, cmd_b)))
                            else:
                                peer.sendall(pdu(4, pdv(1, 3, cmd_b) + pdv(1, 2, ds_b)))
                            _ctx, flds, rds = recv_dimse_message(peer)
                            self.assertEqual(struct.unpack("<H", flds[0x0900])[0], expected_st)
                            self.assertIsNone(rds)

                        # Valid follow-up EventTypeID=2 (mixed commit+fail): verify (0008,1195) < (0008,1198) < (0008,1199)
                        item_miss = item_undef(
                            elem(0x0008, 0x1150, b"UI", MR_CLASS.encode("ascii"), explicit=True)
                            + elem(0x0008, 0x1155, b"UI", u_miss.encode("ascii"), explicit=True)
                        )
                        req_part = (
                            elem(0x0008, 0x1195, b"UI", b"2.25.9200.10", explicit=True)
                            + sq_undef(0x0008, 0x1199, [valid_item, item_miss], explicit=True)
                        )
                        peer.sendall(pdu(4, pdv(1, 3, n_action_rq_cmd(10))))
                        peer.sendall(pdu(4, pdv(1, 2, req_part)))
                        _ctx, rsp_flds, rsp_ds = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", rsp_flds[0x0900])[0], 0)
                        self.assertIsNone(rsp_ds)

                        ev_ctx, ev_flds, ev_ds = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", ev_flds[0x1002])[0], 2)
                        top_tags = parse_top_level_tags(ev_ds, explicit=True)
                        self.assertEqual([(g, n) for g, n, _ in top_tags], [(8, 0x1195), (8, 0x1198), (8, 0x1199)])
                        ev_id = struct.unpack("<H", ev_flds[0x0110])[0]
                        peer.sendall(pdu(4, pdv(ev_ctx, 3, n_event_report_rsp_cmd(ev_id, 2, 0))))

                        # EventTypeID=1: verify (0008,1198) FailedSOPSequence is ABSENT
                        peer.sendall(pdu(4, pdv(1, 3, n_action_rq_cmd(11)) + pdv(1, 2, valid_ds)))
                        _c2, rf2, _ = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", rf2[0x0900])[0], 0)
                        ev2_ctx, ev2_flds, ev2_ds = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", ev2_flds[0x1002])[0], 1)
                        self.assertEqual([(g, n) for g, n, _ in parse_top_level_tags(ev2_ds, explicit=True)], [(8, 0x1195), (8, 0x1199)])
                        ev2_id = struct.unpack("<H", ev2_flds[0x0110])[0]
                        peer.sendall(pdu(4, pdv(ev2_ctx, 3, n_event_report_rsp_cmd(ev2_id, 1, 0))))

                        # All-failed EventTypeID=2: verify (0008,1199) ReferencedSOPSequence is OMITTED
                        all_fail_ds = (
                            elem(0x0008, 0x1195, b"UI", b"2.25.9200.12", explicit=True)
                            + sq_undef(0x0008, 0x1199, [item_miss], explicit=True)
                        )
                        peer.sendall(pdu(4, pdv(1, 3, n_action_rq_cmd(12)) + pdv(1, 2, all_fail_ds)))
                        _c3, rf3, _ = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", rf3[0x0900])[0], 0)
                        ev3_ctx, ev3_flds, ev3_ds = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", ev3_flds[0x1002])[0], 2)
                        self.assertEqual([(g, n) for g, n, _ in parse_top_level_tags(ev3_ds, explicit=True)], [(8, 0x1195), (8, 0x1198)])
                        ev3_id = struct.unpack("<H", ev3_flds[0x0110])[0]
                        peer.sendall(pdu(4, pdv(ev3_ctx, 3, n_event_report_rsp_cmd(ev3_id, 2, 0))))

                        clean_release(peer)

            # 2. Implicit VR LE undefined-length SQ + Item
            with self.subTest(engine=engine, phase="implicit_undef_sq"):
                with self.running_scp(engine, "serve_same", archive, "-") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, STGCMT_CLASS_B, [IMPLICIT_TS])]))
                        self.assertEqual(recv_pdu(peer)[0], 2)
                        ds_imp = (
                            elem(0x0008, 0x1195, b"UI", b"2.25.9201.1", explicit=False)
                            + sq_undef(
                                0x0008,
                                0x1199,
                                [item_undef(
                                    elem(0x0008, 0x1150, b"UI", CT_CLASS.encode("ascii"), explicit=False)
                                    + elem(0x0008, 0x1155, b"UI", u_ok.encode("ascii"), explicit=False)
                                )],
                                explicit=False,
                            )
                        )
                        peer.sendall(pdu(4, pdv(1, 3, n_action_rq_cmd(1)) + pdv(1, 2, ds_imp)))
                        _c, rf, _ = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", rf[0x0900])[0], 0)
                        evc, evf, evd = recv_dimse_message(peer)
                        self.assertEqual([(g, n) for g, n, _ in parse_top_level_tags(evd, explicit=False)], [(8, 0x1195), (8, 0x1199)])
                        peer.sendall(pdu(4, pdv(evc, 3, n_event_report_rsp_cmd(struct.unpack("<H", evf[0x0110])[0], 1, 0))))
                        clean_release(peer)

            # 3. Wrong Called AE (A-ASSOCIATE-RJ) and conflicting duplicate 0x54 (A-ABORT)
            with self.subTest(engine=engine, phase="ul_reject_and_conflicting_role"):
                with self.running_scp(engine, "serve_same", archive, "-", expected_outcome="rejected") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, STGCMT_CLASS_B, [IMPLICIT_TS])], called=b"UNKNOWN_AE"))
                        self.assertEqual(recv_pdu(peer), (3, b"\x00\x01\x01\x07"))

                bad_dup_roles = role_item(STGCMT_CLASS_B, 1, 0) + role_item(STGCMT_CLASS_B, 0, 1)
                with self.running_scp(engine, "serve_same", archive, "-", expected_outcome="protocol-error") as port:
                    with socket.create_connection(("127.0.0.1", port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, STGCMT_CLASS_B, [EXPLICIT_TS])], extra_user=bad_dup_roles))
                        self.assertEqual(recv_pdu(peer), (7, b"\x00\x00\x02\x06"))

            # 4. Reverse listener: missing 0x54 SCP role -> role_rejected; tx mismatch -> 0x0115 + HOLD
            with self.subTest(engine=engine, phase="listener_role_and_tx_mismatch"):
                scu_j = work / "raw_scu.j"
                scu_j.write_text(
                    f"STGCMT_SCU_V1\ntx=2.25.9300.1\ncreated=100\nmax_delay=300\nstate=PENDING\ncount=1\n{CT_CLASS}|{u_ok}\n",
                    encoding="utf-8",
                )
                with self.running_scu_listener(engine, scu_j, 200, 0, 1) as (cb_port, cap_role):
                    with socket.create_connection(("127.0.0.1", cb_port), timeout=5) as peer:
                        peer.sendall(associate_rq([(1, STGCMT_CLASS_B, [EXPLICIT_TS])], called=b"SALUS_SCU"))
                        self.assertEqual(recv_pdu(peer), (3, b"\x00\x01\x01\x01"))
                self.assertEqual(cap_role["lines"], ["role_rejected"])

                with self.running_scu_listener(engine, scu_j, 200, 0, 1) as (cb_port, cap_mm):
                    with socket.create_connection(("127.0.0.1", cb_port), timeout=5) as peer:
                        peer.sendall(associate_rq(
                            [(1, STGCMT_CLASS_B, [EXPLICIT_TS])],
                            called=b"SALUS_SCU",
                            extra_user=role_item(STGCMT_CLASS_B, 0, 1),
                        ))
                        self.assertEqual(recv_pdu(peer)[0], 2)
                        bad_tx_ds = (
                            elem(0x0008, 0x1195, b"UI", b"2.25.9999.99", explicit=True)
                            + sq_undef(
                                0x0008,
                                0x1199,
                                [item_undef(
                                    elem(0x0008, 0x1150, b"UI", CT_CLASS.encode("ascii"), explicit=True)
                                    + elem(0x0008, 0x1155, b"UI", u_ok.encode("ascii"), explicit=True)
                                )],
                                explicit=True,
                            )
                        )
                        peer.sendall(pdu(4, pdv(1, 3, n_event_report_rq_cmd(55, 1)) + pdv(1, 2, bad_tx_ds)))
                        _ctx, flds, rds = recv_dimse_message(peer)
                        self.assertEqual(struct.unpack("<H", flds[0x0900])[0], 0x0115)
                        self.assertIsNone(rds)
                        clean_release(peer)
                self.assertEqual(
                    cap_mm["lines"],
                    [
                        f"item state=COMMITTED class={CT_CLASS} inst={u_ok} reason=0 delete=false",
                        "reconciled tx=2.25.9999.99 phase=TX_MISMATCH event=1 committed=1 failed=0 gate=HOLD role_scp=1 released",
                    ],
                )


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class DicomStgcmtPynetdicomInteropTest(StgcmtProgramHarness):
    @staticmethod
    def _stgcmt_uids():
        return UID(STGCMT_CLASS_S), UID(STGCMT_INST_S)

    @staticmethod
    def _build_action_ds(tx_uid: str, pairs) -> "Dataset":
        ds = Dataset()
        ds.TransactionUID = tx_uid
        items = []
        for cls_uid, inst_uid in pairs:
            it = Dataset()
            it.ReferencedSOPClassUID = cls_uid
            it.ReferencedSOPInstanceUID = inst_uid
            items.append(it)
        ds.ReferencedSOPSequence = Sequence(items)
        return ds

    @staticmethod
    def _build_event_ds(tx_uid: str, committed_pairs, failed_triples) -> "Dataset":
        ds = Dataset()
        ds.TransactionUID = tx_uid
        if failed_triples:
            f_items = []
            for cls_uid, inst_uid, reason in failed_triples:
                it = Dataset()
                it.ReferencedSOPClassUID = cls_uid
                it.ReferencedSOPInstanceUID = inst_uid
                it.FailureReason = reason
                f_items.append(it)
            ds.FailedSOPSequence = Sequence(f_items)
        if committed_pairs:
            c_items = []
            for cls_uid, inst_uid in committed_pairs:
                it = Dataset()
                it.ReferencedSOPClassUID = cls_uid
                it.ReferencedSOPInstanceUID = inst_uid
                c_items.append(it)
            ds.ReferencedSOPSequence = Sequence(c_items)
        return ds

    def test_pynetdicom_scu_against_salus_scp_same_and_reverse_async(self):
        sop_cls, sop_inst = self._stgcmt_uids()
        for engine in ENGINES:
            for syntax_label, ts in (("explicit", ExplicitVRLittleEndian), ("implicit", ImplicitVRLittleEndian)):
                with self.subTest(engine=engine, ts=ts.name):
                    work = Path(tempfile.mkdtemp(dir=self.scratch.name, prefix=f"pyscu-{engine}-{syntax_label}-"))
                    archive = work / "archive"
                    archive.mkdir()
                    u1, u_unflushed, u_missing, u_unsupp = "2.25.2001.1", "2.25.2001.2", "2.25.2001.3", "2.25.2001.4"
                    self.run_publish(engine, archive, u1, "PYNET_DURABLE", True)
                    self.run_publish(engine, archive, u_unflushed, "PYNET_NO_FSYNC", False)
                    self.run_publish(engine, archive, u_unsupp, "PYNET_UNSUPP", True)

                    # 1. Same-association N-ACTION + N-EVENT-REPORT (partial + full)
                    events_same = []
                    got_same = threading.Event()

                    def on_same_event(event):
                        events_same.append((event.event_type, event.event_information))
                        got_same.set()
                        return 0x0000, None

                    with self.running_scp(engine, "serve_same", archive, "-") as port:
                        ae = AE(ae_title="PY_STGCMT_SCU")
                        ae.acse_timeout = 4
                        ae.dimse_timeout = 4
                        ae.network_timeout = 4
                        ae.add_requested_context(sop_cls, [ts])
                        roles = [build_role(sop_cls, scu_role=True, scp_role=True)]
                        assoc = ae.associate(
                            "127.0.0.1", port, ae_title="SALUS", ext_neg=roles,
                            evt_handlers=[(evt.EVT_N_EVENT_REPORT, on_same_event)],
                        )
                        try:
                            self.assertTrue(assoc.is_established)
                            st1, _ = assoc.send_n_action(
                                self._build_action_ds("2.25.9501.1", [(CT_CLASS, u1)]),
                                1, sop_cls, sop_inst, msg_id=1,
                            )
                            self.assertEqual(st1.Status, 0x0000)
                            self.assertTrue(got_same.wait(5))
                            got_same.clear()

                            st2, _ = assoc.send_n_action(
                                self._build_action_ds(
                                    "2.25.9501.2",
                                    [
                                        (CT_CLASS, u1),
                                        (MR_CLASS, u_unflushed),
                                        (CR_CLASS, u_missing),
                                        (UNSUPPORTED_CLASS, u_unsupp),
                                    ],
                                ),
                                1, sop_cls, sop_inst, msg_id=2,
                            )
                            self.assertEqual(st2.Status, 0x0000)
                            self.assertTrue(got_same.wait(5))
                            assoc.release()
                            self.assertTrue(assoc.is_released)
                        finally:
                            if assoc.is_established:
                                assoc.abort()

                    self.assertEqual(len(events_same), 2)
                    self.assertEqual(events_same[0][0], 1)
                    self.assertEqual(events_same[0][1].TransactionUID, "2.25.9501.1")
                    self.assertFalse(hasattr(events_same[0][1], "FailedSOPSequence"))
                    self.assertEqual([str(i.ReferencedSOPInstanceUID) for i in events_same[0][1].ReferencedSOPSequence], [u1])

                    ev2_type, ev2_ds = events_same[1]
                    self.assertEqual((ev2_type, ev2_ds.TransactionUID), (2, "2.25.9501.2"))
                    self.assertEqual([str(i.ReferencedSOPInstanceUID) for i in ev2_ds.ReferencedSOPSequence], [u1])
                    self.assertEqual(
                        [(str(i.ReferencedSOPInstanceUID), int(i.FailureReason)) for i in ev2_ds.FailedSOPSequence],
                        [(u_unflushed, 0x0110), (u_missing, 0x0112), (u_unsupp, 0x0122)],
                    )

                    # 2. Reverse-association async flow: pynetdicom SCU -> Salus serve_async, then Salus notify -> pynetdicom callback SCP
                    scp_journal = work / "async_scp.j"
                    cb_events = []
                    cb_released = threading.Event()

                    def on_cb_event(event):
                        cb_events.append((event.event_type, event.event_information))
                        return 0x0000, None

                    ae_cb = AE(ae_title="PY_CB_SCU")
                    ae_cb.acse_timeout = 4
                    ae_cb.dimse_timeout = 4
                    ae_cb.network_timeout = 4
                    ae_cb.add_supported_context(sop_cls, [ts], scu_role=True, scp_role=True)
                    cb_server = ae_cb.start_server(
                        ("127.0.0.1", 0),
                        block=False,
                        evt_handlers=[(evt.EVT_N_EVENT_REPORT, on_cb_event), (evt.EVT_RELEASED, lambda _: cb_released.set())],
                    )
                    try:
                        with self.running_scp(engine, "serve_async", archive, str(scp_journal)) as scp_port:
                            ae_req = AE(ae_title="PY_CB_SCU")
                            ae_req.acse_timeout = 4
                            ae_req.dimse_timeout = 4
                            ae_req.network_timeout = 4
                            ae_req.add_requested_context(sop_cls, [ts])
                            assoc = ae_req.associate("127.0.0.1", scp_port, ae_title="SALUS")
                            try:
                                self.assertTrue(assoc.is_established)
                                st, _ = assoc.send_n_action(
                                    self._build_action_ds("2.25.9502.1", [(CT_CLASS, u1), (MR_CLASS, u_unflushed)]),
                                    1, sop_cls, sop_inst, msg_id=10,
                                )
                                self.assertEqual(st.Status, 0x0000)
                                assoc.release()
                            finally:
                                if assoc.is_established:
                                    assoc.abort()

                        n_res = self.run_notify(engine, scp_journal, cb_server.server_address[1], "PY_CB_SCU", syntax_label, "both")
                        self.assertEqual((n_res.returncode, n_res.stderr), (0, b""), n_res)
                        self.assertEqual(
                            n_res.stdout.decode("utf-8").splitlines(),
                            [f"notified tx=2.25.9502.1 event=2 committed=1 failed=1 status=0 syntax={syntax_label} released"],
                        )
                        self.assertTrue(cb_released.wait(3))
                        self.assertEqual(len(cb_events), 1)
                        self.assertEqual(cb_events[0][0], 2)
                        self.assertEqual(str(cb_events[0][1].TransactionUID), "2.25.9502.1")
                        self.assertEqual([(str(i.ReferencedSOPInstanceUID), int(i.FailureReason)) for i in cb_events[0][1].FailedSOPSequence], [(u_unflushed, 0x0110)])
                    finally:
                        cb_server.shutdown()
                        cb_server.server_close()

    def test_salus_scu_request_and_restart_listen_against_pynetdicom_scp(self):
        sop_cls, sop_inst = self._stgcmt_uids()
        for engine in ENGINES:
            for syntax_label, ts in (("explicit", ExplicitVRLittleEndian), ("implicit", ImplicitVRLittleEndian)):
                with self.subTest(engine=engine, ts=ts.name):
                    work = Path(tempfile.mkdtemp(dir=self.scratch.name, prefix=f"pyscp-{engine}-{syntax_label}-"))
                    seen_actions = []
                    scp_released = threading.Event()

                    def on_action(event):
                        ds = event.action_information
                        seen_actions.append((str(ds.TransactionUID), [(str(i.ReferencedSOPClassUID), str(i.ReferencedSOPInstanceUID)) for i in ds.ReferencedSOPSequence]))
                        return 0x0000, None

                    ae = AE(ae_title="PY_STGCMT_SCP")
                    ae.acse_timeout = 4
                    ae.dimse_timeout = 4
                    ae.network_timeout = 4
                    ae.add_supported_context(sop_cls, [ts], scu_role=True, scp_role=True)
                    server = ae.start_server(
                        ("127.0.0.1", 0),
                        block=False,
                        evt_handlers=[(evt.EVT_N_ACTION, on_action), (evt.EVT_RELEASED, lambda _: scp_released.set())],
                    )
                    try:
                        scp_port = server.server_address[1]
                        u1, u2 = "2.25.3001.1", "2.25.3001.2"
                        scu_j1 = work / "scu1.j"
                        req1 = self.run_scu_request(
                            engine, scp_port, "PY_STGCMT_SCP", syntax_label, scu_j1, "2.25.9601.1", 100, 300,
                            ((CT_CLASS, u1), (MR_CLASS, u2)),
                        )
                        self.assertEqual((req1.returncode, req1.stderr), (0, b""), req1)
                        self.assertEqual(req1.stdout.decode("utf-8").splitlines(), [f"requested tx=2.25.9601.1 status=0 syntax={syntax_label} released"])
                        self.assertTrue(scp_released.wait(2))
                        scp_released.clear()

                        scu_j2 = work / "scu2.j"
                        req2 = self.run_scu_request(
                            engine, scp_port, "PY_STGCMT_SCP", syntax_label, scu_j2, "2.25.9601.2", 100, 300,
                            ((CT_CLASS, u1), (MR_CLASS, u2)),
                        )
                        self.assertEqual((req2.returncode, req2.stderr), (0, b""), req2)
                        self.assertTrue(scp_released.wait(2))
                    finally:
                        server.shutdown()
                        server.server_close()

                    self.assertEqual(
                        seen_actions,
                        [
                            ("2.25.9601.1", [(CT_CLASS, u1), (MR_CLASS, u2)]),
                            ("2.25.9601.2", [(CT_CLASS, u1), (MR_CLASS, u2)]),
                        ],
                    )

                    def send_py_event(cb_port: int, ev_ds: "Dataset", ev_type: int) -> int:
                        ae_rev = AE(ae_title="PY_STGCMT_SCP")
                        ae_rev.acse_timeout = 4
                        ae_rev.dimse_timeout = 4
                        ae_rev.network_timeout = 4
                        ae_rev.add_requested_context(sop_cls, [ts])
                        roles = [build_role(sop_cls, scu_role=True, scp_role=True)]
                        assoc = ae_rev.associate("127.0.0.1", cb_port, ae_title="SALUS_SCU", ext_neg=roles)
                        try:
                            self.assertTrue(assoc.is_established)
                            res = assoc.send_n_event_report(ev_ds, ev_type, sop_cls, sop_inst, msg_id=1)
                            st = res[0] if isinstance(res, tuple) else res
                            assoc.release()
                            return int(st.Status)
                        finally:
                            if assoc.is_established:
                                assoc.abort()

                    # A. Restarted listener full commit -> RECOVERED_AFTER_BOOT + ALLOW_ALL
                    ev_full = self._build_event_ds("2.25.9601.1", [(CT_CLASS, u1), (MR_CLASS, u2)], [])
                    with self.running_scu_listener(engine, scu_j1, 520, 1, 1) as (cb_port, cap1):
                        self.assertEqual(send_py_event(cb_port, ev_full, 1), 0x0000)
                    self.assertEqual(
                        cap1["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=true",
                            "reconciled tx=2.25.9601.1 phase=RECOVERED_AFTER_BOOT event=1 committed=2 failed=0 gate=ALLOW_ALL role_scp=1 released",
                        ],
                    )

                    # B. Duplicate replay on resolved scu_j1 -> DUPLICATE_IGNORED + HOLD
                    with self.running_scu_listener(engine, scu_j1, 600, 0, 1) as (cb_port, cap_dup):
                        self.assertEqual(send_py_event(cb_port, ev_full, 1), 0x0000)
                    self.assertEqual(
                        cap_dup["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=false",
                            f"item state=COMMITTED class={MR_CLASS} inst={u2} reason=0 delete=false",
                            "reconciled tx=2.25.9601.1 phase=DUPLICATE_IGNORED event=1 committed=2 failed=0 gate=HOLD role_scp=1 released",
                        ],
                    )

                    # C. Restarted listener partial failure -> RECOVERED_AFTER_BOOT + HOLD (i1 delete=true, i2 delete=false)
                    ev_part = self._build_event_ds("2.25.9601.2", [(CT_CLASS, u1)], [(MR_CLASS, u2, 0x0110)])
                    with self.running_scu_listener(engine, scu_j2, 530, 1, 1) as (cb_port, cap2):
                        self.assertEqual(send_py_event(cb_port, ev_part, 2), 0x0000)
                    self.assertEqual(
                        cap2["lines"],
                        [
                            f"item state=COMMITTED class={CT_CLASS} inst={u1} reason=0 delete=true",
                            f"item state=FAIL_0110_PROCESSING_FAILURE class={MR_CLASS} inst={u2} reason=272 delete=false",
                            "reconciled tx=2.25.9601.2 phase=RECOVERED_AFTER_BOOT event=2 committed=1 failed=1 gate=HOLD role_scp=1 released",
                        ],
                    )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
