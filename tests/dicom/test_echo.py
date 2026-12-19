"""세 Salus 엔진과 별도 DICOM 구현의 루프백 Verification 시험."""

import contextlib
import os
from pathlib import Path
import selectors
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

try:
    from pynetdicom import AE, evt
    import pynetdicom
    from pynetdicom.sop_class import Verification
    from pydicom.uid import ExplicitVRLittleEndian, ImplicitVRLittleEndian
    HAS_PYNETDICOM = True
except ImportError:
    AE = evt = pynetdicom = Verification = None
    ExplicitVRLittleEndian = ImplicitVRLittleEndian = None
    HAS_PYNETDICOM = False

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(
    os.environ.get("SALUS_DICOM_COMPILER")
    or os.environ.get("SALUS_BIN")
    or ROOT / "compiler/prototype/build/salus"
).resolve()
EXAMPLE = Path("examples/dicom")
ENGINES = ("ast", "mir", "native")
APP_CONTEXT = b"1.2.840.10008.3.1.1.1"
VERIFICATION = b"1.2.840.10008.1.1"
IMPLICIT = b"1.2.840.10008.1.2"
EXPLICIT = b"1.2.840.10008.1.2.1"
CT_STORAGE = b"1.2.840.10008.5.1.4.1.1.2"
IMPLEMENTATION = b"1.2.826.0.1.3680043.10.987.1"


def pdu(kind, body):
    return struct.pack(">BBI", kind, 0, len(body)) + body


def item(kind, body):
    return struct.pack(">BBH", kind, 0, len(body)) + body


def command(fields):
    data = b"".join(struct.pack("<HHI", 0, tag, len(value)) + value for tag, value in fields)
    return struct.pack("<HHII", 0, 0, 4, len(data)) + data


def us(value):
    return struct.pack("<H", value)


def echo_request(message_id):
    return command(((2, VERIFICATION + b"\0"), (0x100, us(0x0030)),
                    (0x110, us(message_id)), (0x800, us(0x0101))))


def pdv(context, flags, fragment):
    return struct.pack(">IBB", len(fragment) + 2, context, flags) + fragment


def parse_pdu(response):
    kind, body = response
    if kind != 2:
        raise AssertionError(f"Association was not accepted: {response!r}")
    contexts = {}
    pos = 68
    while pos < len(body):
        item_type, _, length = struct.unpack_from(">BBH", body, pos)
        if item_type == 33:
            identifier, _, result = struct.unpack_from(">BBB", body, pos + 4)
            contexts[identifier] = result
        pos += 4 + length
    return contexts


def association_request(contexts=None, *, called=b"SALUS", peer_maximum=16384):
    if contexts is None:
        contexts = [(1, VERIFICATION, IMPLICIT)]
    fixed = struct.pack(">H2x16s16s32x", 1, called.ljust(16), b"RAW_TEST".ljust(16))
    transfers = b"".join(item(32, bytes((identifier, 0, 0, 0)) + item(48, sop) + item(64, syntax))
                         for identifier, sop, syntax in contexts)
    user = item(81, struct.pack(">I", peer_maximum)) + item(82, IMPLEMENTATION)
    return pdu(1, fixed + item(16, APP_CONTEXT) + transfers + item(80, user))


def read_exact(peer, count):
    output = bytearray()
    while len(output) < count:
        part = peer.recv(count - len(output))
        if not part:
            raise EOFError(f"Expected {count} bytes, received {len(output)}")
        output.extend(part)
    return bytes(output)


def receive_pdu(peer):
    kind, _, count = struct.unpack(">BBI", read_exact(peer, 6))
    if count > 16384:
        raise AssertionError(f"Unexpected PDU size {count}")
    return kind, read_exact(peer, count)


def successful_release(peer):
    peer.sendall(pdu(5, bytes(4)))
    if receive_pdu(peer) != (6, bytes(4)):
        raise AssertionError("Release was not acknowledged")
    peer.shutdown(socket.SHUT_WR)


def send_split(peer, frame):
    peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    for chunk in (frame[:1], frame[1:4], frame[4:11], frame[11:]):
        peer.sendall(chunk)
        time.sleep(0.015)


def fields_in(data):
    fields = {}
    pos = 0
    while pos < len(data):
        group, element, length = struct.unpack_from("<HHI", data, pos)
        if group != 0 or length > len(data) - pos - 8:
            raise AssertionError(f"Invalid command field at {pos}")
        fields[element] = data[pos + 8:pos + 8 + length]
        pos += 8 + length
    if fields.pop(0) != struct.pack("<I", len(data) - 12):
        raise AssertionError("Incorrect Command Group Length")
    return fields


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class NetworkPrograms(unittest.TestCase):
    apps = ()
    scp = "echo_scp"

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus dicom ")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.native = {}
        flags = ["--sanitize-native"] if os.environ.get("SALUS_DICOM_SANITIZE_NATIVE") == "1" else []
        for app in cls.apps:
            target = Path(cls.scratch.name) / app
            subprocess.run([SALUS, "build", *flags, "-o", target, EXAMPLE / f"{app}.sal"],
                           check=True, cwd=ROOT, timeout=60)
            cls.native[app] = [target]

    def entry(self, engine, app):
        if engine == "native":
            return self.native[app]
        return [SALUS, "run", "--engine", engine, EXAMPLE / f"{app}.sal"]

    @contextlib.contextmanager
    def running_scp(self, engine, outcome, server_input=None):
        argv = self.entry(engine, self.scp)
        with subprocess.Popen(argv, cwd=ROOT, stdin=subprocess.PIPE if server_input else subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as server:
            try:
                if server_input:
                    server.stdin.write(server_input)
                    server.stdin.close()
                    server.stdin = None
                with selectors.DefaultSelector() as monitor:
                    monitor.register(server.stdout, selectors.EVENT_READ)
                    self.assertTrue(monitor.select(8), "SCP did not announce the TCP port")
                line = server.stdout.readline().decode()
                self.assertRegex(line, r"^ready [1-9][0-9]*\n$")
                yield int(line.split()[1])
                out, err = server.communicate(timeout=8)
                self.assertEqual((server.returncode, out, err), (0, f"{outcome}\n".encode(), b""))
            finally:
                if server.poll() is None:
                    server.kill()
                    server.communicate()

    def raw_peer(self, port):
        peer = socket.create_connection(("127.0.0.1", port), timeout=4)
        self.addCleanup(peer.close)
        return peer

    def ae(self, title):
        ae = AE(ae_title=title)
        ae.acse_timeout = 4
        ae.dimse_timeout = 4
        ae.network_timeout = 4
        return ae


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class EchoInterop(NetworkPrograms):
    apps = ("echo_scp", "echo_scu")

    def test_pynetdicom_as_scu(self):
        for engine in ENGINES:
            with self.subTest(engine=engine), self.running_scp(engine, "released") as port:
                returned = []

                def dimse_response(event):
                    data = event.message.command_set
                    returned.append((data.MessageIDBeingRespondedTo, data.CommandDataSetType, data.Status))

                ae = self.ae("IND_TEST_SCU")
                ae.add_requested_context(Verification, [ImplicitVRLittleEndian, ExplicitVRLittleEndian])
                association = ae.associate("127.0.0.1", port, ae_title="SALUS",
                                           evt_handlers=[(evt.EVT_DIMSE_RECV, dimse_response)])
                try:
                    self.assertTrue(association.is_established)
                    for identifier in (51966, 300):
                        self.assertEqual(association.send_c_echo(msg_id=identifier).Status, 0)
                    self.assertEqual(returned, [(51966, 0x0101, 0), (300, 0x0101, 0)])
                    association.release()
                    self.assertTrue(association.is_released)
                finally:
                    if association.is_established:
                        association.abort()

    def test_pynetdicom_as_scp(self):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                request_ids = []
                released = threading.Event()
                ae = self.ae("INDEPENDENT")

                def echo(event):
                    request_ids.append(event.request.MessageID)
                    return 0

                ae.add_supported_context(Verification, ImplicitVRLittleEndian)
                server = ae.start_server(("127.0.0.1", 0), block=False,
                                         evt_handlers=[(evt.EVT_C_ECHO, echo),
                                                       (evt.EVT_RELEASED, lambda _: released.set())])
                try:
                    port = server.server_address[1]
                    result = subprocess.run(self.entry(engine, "echo_scu"), cwd=ROOT,
                                            input=f"{port}\nINDEPENDENT\n".encode(), capture_output=True, timeout=8)
                    self.assertEqual((result.returncode, result.stdout, result.stderr),
                                     (0, b"status 0 id 51966 released\n", b""))
                    self.assertEqual(request_ids, [51966])
                    self.assertTrue(released.wait(2))
                finally:
                    server.shutdown()
                    server.server_close()

    def test_fragmented_tcp_multiple_pdv_and_peer_receive_limit(self):
        for engine in ENGINES:
            with self.subTest(engine=engine), self.running_scp(engine, "released") as port:
                with self.raw_peer(port) as peer:
                    send_split(peer, association_request([(7, VERIFICATION, IMPLICIT)], peer_maximum=16))
                    self.assertEqual(parse_pdu(receive_pdu(peer)), {7: 0})
                    raw = echo_request(0xBEEF)
                    send_split(peer, pdu(4, pdv(7, 1, raw[:4]) + pdv(7, 1, raw[4:12])))
                    send_split(peer, pdu(4, pdv(7, 3, raw[12:])))
                    fragments = []
                    for _ in range(16):
                        kind, body = receive_pdu(peer)
                        self.assertEqual(kind, 4)
                        self.assertLessEqual(len(body), 16)
                        length, context, flags = struct.unpack_from(">IBB", body)
                        self.assertEqual((length, context), (len(body) - 4, 7))
                        fragments.append(body[6:])
                        if flags == 3:
                            break
                        self.assertEqual(flags, 1)
                    else:
                        self.fail("No final response PDV")
                    self.assertGreater(len(fragments), 1)
                    self.assertEqual(fields_in(b"".join(fragments)), {
                        2: VERIFICATION + b"\0", 0x100: us(0x8030), 0x120: us(0xBEEF),
                        0x800: us(0x0101), 0x900: us(0),
                    })
                    successful_release(peer)

    def test_unsupported_contexts_and_context_id_rejected(self):
        contexts = [(1, CT_STORAGE, IMPLICIT), (3, VERIFICATION, EXPLICIT), (5, VERIFICATION, IMPLICIT)]
        for engine in ENGINES:
            with self.subTest(engine=engine), self.running_scp(engine, "protocol-error") as port:
                with self.raw_peer(port) as peer:
                    peer.sendall(association_request(contexts))
                    self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 3, 3: 4, 5: 0})
                    peer.sendall(pdu(4, pdv(3, 3, echo_request(17))))
                    self.assertEqual(receive_pdu(peer), (7, bytes((0, 0, 2, 6))))

    def test_bad_lengths_clean_eof_and_peer_abort(self):
        cases = (
            ("unsigned PDU length", struct.pack(">BBI", 1, 0, 0xFFFFFFFF), "protocol-error", (7, bytes((0, 0, 2, 6)))),
            ("partial header", b"\x01\0", "truncated-pdu", None),
            ("partial body", struct.pack(">BBI", 1, 0, 68), "truncated-pdu", None),
            ("clean EOF", b"", "peer-eof", None),
            ("peer abort", pdu(7, bytes(4)), "peer-abort", None),
            ("unknown called title", association_request(called=b"WRONG"), "rejected", (3, bytes((0, 1, 1, 7)))),
        )
        for engine in ENGINES:
            for event, packet, outcome, response in cases:
                with self.subTest(engine=engine, event=event), self.running_scp(engine, outcome) as port:
                    with self.raw_peer(port) as peer:
                        peer.sendall(packet)
                        if response is None:
                            peer.shutdown(socket.SHUT_WR)
                        else:
                            self.assertEqual(receive_pdu(peer), response)
                        self.assertEqual(peer.recv(1), b"")

    def test_oversize_and_non_command_fragments(self):
        cases = (
            pdv(1, 3, bytes(1026)),
            pdv(1, 3, b"\0"),
            pdv(1, 2, bytes(2)),
            pdv(1, 3, echo_request(1)) + pdv(1, 3, echo_request(2)),
        )
        for engine in ENGINES:
            for index, packet in enumerate(cases):
                with self.subTest(engine=engine, case=index), self.running_scp(engine, "protocol-error") as port:
                    with self.raw_peer(port) as peer:
                        peer.sendall(association_request())
                        self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 0})
                        peer.sendall(pdu(4, packet))
                        self.assertEqual(receive_pdu(peer), (7, bytes((0, 0, 2, 6))))


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-") and Path(sys.argv[1]).is_file():
        SALUS = Path(sys.argv.pop(1)).resolve()
    if HAS_PYNETDICOM:
        print(f"pynetdicom {pynetdicom.__version__}", flush=True)
    unittest.main(verbosity=2)
