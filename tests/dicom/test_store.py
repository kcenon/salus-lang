"""CT C-STORE, PS3.10 보관, 실패 및 독립 피어 대조."""

from pathlib import Path
import socket
import struct
import subprocess
import sys
import threading
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))

try:
    from pydicom import dcmread
    from pydicom.dataset import Dataset, FileDataset, FileMetaDataset
    from pydicom.uid import ExplicitVRLittleEndian, ImplicitVRLittleEndian
    from pynetdicom import evt
    from pynetdicom.dsutils import encode
    from pynetdicom.sop_class import CTImageStorage
except ImportError:
    dcmread = Dataset = FileDataset = FileMetaDataset = None
    ExplicitVRLittleEndian = ImplicitVRLittleEndian = None
    evt = encode = CTImageStorage = None

from test_echo import (
    CT_STORAGE,
    ENGINES,
    EXPLICIT,
    HAS_PYNETDICOM,
    IMPLICIT,
    NetworkPrograms,
    ROOT,
    association_request,
    command,
    fields_in,
    parse_pdu,
    pdu,
    pdv,
    read_exact,
    receive_pdu,
    send_split,
    successful_release,
    us,
)

INSTANCE = "2.25.251823734814795433188356063467571808540"
EXTERNAL_INSTANCE = "2.25.290715981047035212133572028252615996778"
PIXELS = bytes.fromhex("00007f008000ffff")
POSITION = [10, 20, 30]
ORIENTATION = [1, 0, 0, 0, 1, 0]


def fixture(path, syntax, instance=EXTERNAL_INSTANCE, dimensions=2, pixels=PIXELS):
    meta = FileMetaDataset()
    meta.MediaStorageSOPClassUID = CTImageStorage
    meta.MediaStorageSOPInstanceUID = instance
    meta.TransferSyntaxUID = syntax
    ds = FileDataset(path, {}, file_meta=meta, preamble=bytes(128))
    ds.SOPClassUID = CTImageStorage
    ds.SOPInstanceUID = instance
    ds.Modality = "CT"
    ds.StudyInstanceUID = "2.25.290715981047035212133572028252615996779"
    ds.SeriesInstanceUID = "2.25.290715981047035212133572028252615996780"
    ds.ImagePositionPatient = POSITION
    ds.ImageOrientationPatient = ORIENTATION
    ds.PixelSpacing = [0.5, 0.5]
    ds.Rows = ds.Columns = dimensions
    ds.SamplesPerPixel = 1
    ds.PhotometricInterpretation = "MONOCHROME2"
    ds.BitsAllocated = ds.BitsStored = 16
    ds.HighBit = 15
    ds.PixelRepresentation = 0
    ds.PixelData = pixels
    ds.save_as(path, enforce_file_format=True)
    return ds


def store_request(message_id, instance):
    uid = instance.encode("ascii")
    padded_class = CT_STORAGE + bytes(len(CT_STORAGE) % 2)
    return command(((2, padded_class), (0x100, us(1)), (0x110, us(message_id)),
                    (0x700, us(0)), (0x800, us(0)), (0x1000, uid + bytes(len(uid) % 2))))


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class StoreInterop(NetworkPrograms):
    apps = ("ct_fixture", "store_scp", "store_scu")
    scp = "store_scp"

    def directory(self, name):
        path = Path(self.scratch.name) / name
        path.mkdir()
        return path

    def assert_image(self, path, syntax, instance):
        with path.open("rb") as source:
            self.assertEqual(source.read(132), bytes(128) + b"DICM")
        data = dcmread(path)
        self.assertEqual(data.file_meta.TransferSyntaxUID, syntax)
        self.assertEqual(data.file_meta.MediaStorageSOPClassUID, CTImageStorage)
        self.assertEqual(data.file_meta.MediaStorageSOPInstanceUID, instance)
        self.assert_dataset(data, instance)

    def assert_dataset(self, data, instance):
        self.assertEqual(data.SOPClassUID, CTImageStorage)
        self.assertEqual(data.SOPInstanceUID, instance)
        self.assertEqual(list(data.ImagePositionPatient), POSITION)
        self.assertEqual(list(data.ImageOrientationPatient), ORIENTATION)
        self.assertEqual(list(data.PixelSpacing), [0.5, 0.5])
        self.assertEqual(data.PixelData, PIXELS)

    def run_scu(self, engine, port, aet, input_file, status=0):
        args = f"{port}\n{aet}\n{input_file}\n".encode()
        result = subprocess.run(self.entry(engine, "store_scu"), cwd=ROOT,
                                input=args, capture_output=True, timeout=20)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, f"status {status} id 51966 released\n".encode(), b""))

    def receive_from_salus_scu(self, engine, path, peer_syntax):
        accepted = []
        released = threading.Event()

        def store(event):
            command = event.request
            accepted.append((command.MessageID, command.AffectedSOPClassUID, command.AffectedSOPInstanceUID,
                             event.context.transfer_syntax, event.dataset))
            return 0

        ae = self.ae("CSTORE_TARGET")
        ae.add_supported_context(CTImageStorage, peer_syntax)
        server = ae.start_server(("127.0.0.1", 0), block=False,
                                 evt_handlers=[(evt.EVT_C_STORE, store),
                                               (evt.EVT_RELEASED, lambda _: released.set())])
        try:
            self.run_scu(engine, server.server_address[1], "CSTORE_TARGET", path)
            self.assertTrue(released.wait(2))
            self.assertEqual(len(accepted), 1)
            message_id, sop_class, instance, transfer, dataset = accepted[0]
            self.assertEqual((message_id, sop_class, instance, transfer),
                             (51966, CTImageStorage, dataset.SOPInstanceUID, peer_syntax))
            return dataset
        finally:
            server.shutdown()
            server.server_close()

    def test_salus_round_trip_and_independent_file_decode(self):
        for engine in ENGINES:
            for name, syntax in (("implicit", ImplicitVRLittleEndian), ("explicit", ExplicitVRLittleEndian)):
                with self.subTest(engine=engine, syntax=name):
                    directory = self.directory(f"salus-{engine}-{name}")
                    input_file = directory / "input.dcm"
                    output = directory / "received"
                    output.mkdir()
                    result = subprocess.run(self.entry(engine, "ct_fixture"), cwd=ROOT,
                                            input=f"{input_file}\n{name}\n".encode(), capture_output=True, timeout=8)
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"fixture written\n", b""))
                    self.assert_image(input_file, syntax, INSTANCE)
                    with self.running_scp(engine, "released", f"{output}\n".encode()) as port:
                        self.run_scu(engine, port, "SALUS", input_file)
                    self.assert_image(output / f"{INSTANCE}.dcm", syntax, INSTANCE)

    def test_pynetdicom_as_scu_and_retries(self):
        for engine in ENGINES:
            for syntax in (ImplicitVRLittleEndian, ExplicitVRLittleEndian):
                with self.subTest(engine=engine, syntax=syntax):
                    working = self.directory(f"in-{engine}-{syntax}")
                    dataset = fixture(working / "external.dcm", syntax)
                    returned = []

                    def response(event):
                        fields = event.message.command_set
                        returned.append((fields.MessageIDBeingRespondedTo, fields.Status, fields.CommandDataSetType))

                    output = working / "received"
                    output.mkdir()
                    with self.running_scp(engine, "released", f"{output}\n".encode()) as port:
                        ae = self.ae("IND_TEST_SCU")
                        offered = [syntax] if syntax == ImplicitVRLittleEndian else [syntax, ImplicitVRLittleEndian]
                        ae.add_requested_context(CTImageStorage, offered)
                        association = ae.associate("127.0.0.1", port, ae_title="SALUS",
                                                   evt_handlers=[(evt.EVT_DIMSE_RECV, response)])
                        try:
                            self.assertTrue(association.is_established)
                            self.assertEqual(association.accepted_contexts[0].transfer_syntax, [syntax])
                            self.assertEqual(association.send_c_store(dataset, msg_id=43981).Status, 0)
                            stored = output / f"{EXTERNAL_INSTANCE}.dcm"
                            self.assert_image(stored, syntax, EXTERNAL_INSTANCE)
                            original = stored.read_bytes()
                            self.assertEqual(association.send_c_store(dataset, msg_id=43982).Status, 0)
                            dataset.PixelData = bytes(8)
                            self.assertEqual(association.send_c_store(dataset, msg_id=43983).Status, 0xC211)
                            self.assertEqual(stored.read_bytes(), original)
                            self.assertEqual(list(output.iterdir()), [stored])
                            self.assertEqual(returned, [(43981, 0, 0x0101), (43982, 0, 0x0101), (43983, 0xC211, 0x0101)])
                            association.release()
                            self.assertTrue(association.is_released)
                        finally:
                            if association.is_established:
                                association.abort()

    def test_512_by_512_ct_round_trip(self):
        pixels = PIXELS * 65536
        for engine in ENGINES:
            with self.subTest(engine=engine):
                output = self.directory(f"large-{engine}")
                source = output / "larger-instance.dcm"
                fixture(source, ExplicitVRLittleEndian, dimensions=512, pixels=pixels)
                with self.running_scp(engine, "released", f"{output}\n".encode()) as port:
                    self.run_scu(engine, port, "SALUS", source)
                stored = dcmread(output / f"{EXTERNAL_INSTANCE}.dcm")
                self.assertEqual((stored.Rows, stored.Columns, stored.BitsAllocated), (512, 512, 16))
                self.assertEqual(stored.PixelData, pixels)
                self.assertEqual(stored.file_meta.TransferSyntaxUID, ExplicitVRLittleEndian)

    def test_pynetdicom_as_scp_with_user_file(self):
        combinations = ((ExplicitVRLittleEndian, ExplicitVRLittleEndian),
                        (ImplicitVRLittleEndian, ImplicitVRLittleEndian),
                        (ExplicitVRLittleEndian, ImplicitVRLittleEndian))
        for engine in ENGINES:
            for source_syntax, peer_syntax in combinations:
                with self.subTest(engine=engine, source=source_syntax, peer=peer_syntax):
                    path = self.directory(f"out-{engine}-{source_syntax}-{peer_syntax}") / "user-input.dcm"
                    fixture(path, source_syntax)
                    dataset = self.receive_from_salus_scu(engine, path, peer_syntax)
                    self.assert_dataset(dataset, EXTERNAL_INSTANCE)

    def test_modality_scu_sends_the_committed_m1_ct_corpus(self):
        corpus = ROOT / "review/m1-dicom/corpus"
        transfer_syntaxes = {"explicit": ExplicitVRLittleEndian, "implicit": ImplicitVRLittleEndian}
        for engine in ENGINES:
            for charset in ("utf8", "iso2022"):
                for name, syntax in transfer_syntaxes.items():
                    path = corpus / f"ct-{charset}-{name}.dcm"
                    with self.subTest(engine=engine, seed=path.name):
                        source = dcmread(path)
                        self.assertEqual(source.file_meta.TransferSyntaxUID, syntax)
                        received = self.receive_from_salus_scu(engine, path, syntax)
                        self.assert_dataset(received, source.SOPInstanceUID)
                        self.assertEqual(received.SpecificCharacterSet, source.SpecificCharacterSet)
                        self.assertEqual(received.PatientName.components, source.PatientName.components)
                        self.assertEqual((received.StudyInstanceUID, received.SeriesInstanceUID),
                                         (source.StudyInstanceUID, source.SeriesInstanceUID))
                        self.assertEqual((received.Rows, received.Columns, received.SamplesPerPixel,
                                          received.PhotometricInterpretation, received.BitsAllocated, received.BitsStored,
                                          received.HighBit, received.PixelRepresentation),
                                         (2, 2, 1, "MONOCHROME2", 16, 16, 15, 0))

    def test_split_command_and_dataset_in_same_pdu(self):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                working = self.directory(f"mixed-{engine}")
                data = fixture(working / "external.dcm", ExplicitVRLittleEndian)
                image = encode(data, False, True)
                request = store_request(43981, EXTERNAL_INSTANCE)
                with self.running_scp(engine, "released", f"{working}\n".encode()) as port:
                    with self.raw_peer(port) as peer:
                        peer.sendall(association_request([(9, CT_STORAGE, EXPLICIT)]))
                        self.assertEqual(parse_pdu(receive_pdu(peer)), {9: 0})
                        send_split(peer, pdu(4, pdv(9, 1, request[:2])))
                        send_split(peer, pdu(4, pdv(9, 3, request[2:]) + pdv(9, 0, image[:10])))
                        send_split(peer, pdu(4, pdv(9, 0, image[10:20]) + pdv(9, 2, image[20:])))
                        kind, body = receive_pdu(peer)
                        self.assertEqual((kind, body[4], body[5]), (4, 9, 3))
                        fields = fields_in(body[6:])
                        self.assertEqual((fields[0x100], fields[0x120], fields[0x900]),
                                         (us(0x8001), us(43981), us(0)))
                        self.assert_image(working / f"{EXTERNAL_INSTANCE}.dcm", ExplicitVRLittleEndian, EXTERNAL_INSTANCE)
                        successful_release(peer)

    def test_unconvertible_input_releases_without_dimse_request(self):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                path = self.directory(f"no-conversion-{engine}") / "sequence.dcm"
                data = fixture(path, ExplicitVRLittleEndian)
                element = Dataset()
                element.ReferencedSOPClassUID = CTImageStorage
                element.ReferencedSOPInstanceUID = EXTERNAL_INSTANCE
                data.ReferencedImageSequence = [element]
                data.save_as(path, enforce_file_format=True)
                self.assertFalse(dcmread(path)["ReferencedImageSequence"].is_undefined_length)
                commands = []
                released = threading.Event()
                ae = self.ae("IMPLICIT_ONLY")
                ae.add_supported_context(CTImageStorage, ImplicitVRLittleEndian)
                server = ae.start_server(("127.0.0.1", 0), block=False,
                                         evt_handlers=[(evt.EVT_DIMSE_RECV, commands.append),
                                                       (evt.EVT_RELEASED, lambda _: released.set())])
                try:
                    port = server.server_address[1]
                    result = subprocess.run(self.entry(engine, "store_scu"), cwd=ROOT,
                                            input=f"{port}\nIMPLICIT_ONLY\n{path}\n".encode(),
                                            capture_output=True, timeout=8)
                    self.assertEqual((result.returncode, result.stdout, result.stderr),
                                     (0, b"store failed -5\n", b""))
                    self.assertTrue(released.wait(2))
                    self.assertEqual(commands, [])
                finally:
                    server.shutdown()
                    server.server_close()

    def test_mismatched_uid_and_failed_publish_return_nonzero_status(self):
        for engine in ENGINES:
            for case in ("instance", "write"):
                with self.subTest(engine=engine, case=case):
                    working = self.directory(f"fail-{engine}-{case}")
                    data = fixture(working / "external.dcm", ImplicitVRLittleEndian)
                    image = encode(data, True, True)
                    output = working / "received"
                    if case == "instance":
                        output.mkdir()
                        request = store_request(43981, "1.2.3")
                        expected = 0xA900
                    else:
                        request = store_request(43981, EXTERNAL_INSTANCE)
                        expected = 0xA700
                    with self.running_scp(engine, "released", f"{output}\n".encode()) as port:
                        with self.raw_peer(port) as peer:
                            peer.sendall(association_request([(1, CT_STORAGE, IMPLICIT)]))
                            self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 0})
                            peer.sendall(pdu(4, pdv(1, 3, request) + pdv(1, 2, image)))
                            kind, body = receive_pdu(peer)
                            self.assertEqual((kind, body[4], body[5]), (4, 1, 3))
                            self.assertEqual(fields_in(body[6:])[0x900], us(expected))
                            successful_release(peer)
                    self.assertEqual(list(output.glob("*")), [])

    def test_retry_in_a_new_association_after_discarding_response(self):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                working = self.directory(f"lost-response-{engine}")
                source = working / "source.dcm"
                dataset = fixture(source, ImplicitVRLittleEndian)
                image = encode(dataset, True, True)
                with self.running_scp(engine, "peer-eof", f"{working}\n".encode()) as port:
                    with self.raw_peer(port) as peer:
                        peer.sendall(association_request([(1, CT_STORAGE, IMPLICIT)]))
                        self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 0})
                        request = store_request(43981, EXTERNAL_INSTANCE)
                        peer.sendall(pdu(4, pdv(1, 3, request) + pdv(1, 2, image)))
                        kind, _, _ = struct.unpack(">BBI", read_exact(peer, 6))
                        self.assertEqual(kind, 4)
                        # 전송 복구 시험에서는 발신자 애플리케이션에 응답 내용을 전달하지 않는다.
                        peer.shutdown(socket.SHUT_WR)
                        while peer.recv(1024):
                            pass
                stored = working / f"{EXTERNAL_INSTANCE}.dcm"
                original = stored.read_bytes()
                inode = stored.stat().st_ino
                with self.running_scp(engine, "released", f"{working}\n".encode()) as port:
                    self.run_scu(engine, port, "SALUS", source)
                self.assertEqual((stored.read_bytes(), stored.stat().st_ino), (original, inode))
                self.assertEqual(set(working.iterdir()), {source, stored})

    def test_partial_or_oversized_dataset_leaves_no_file(self):
        for engine in ENGINES:
            for case in ("broken", "oversized"):
                outcome = "truncated-pdu" if case == "broken" else "protocol-error"
                with self.subTest(engine=engine, case=case):
                    directory = self.directory(f"{case}-{engine}")
                    with self.running_scp(engine, outcome, f"{directory}\n".encode()) as port:
                        with self.raw_peer(port) as peer:
                            peer.sendall(association_request([(1, CT_STORAGE, IMPLICIT)]))
                            self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 0})
                            peer.sendall(pdu(4, pdv(1, 3, store_request(1, EXTERNAL_INSTANCE))))
                            if case == "broken":
                                peer.sendall(struct.pack(">BBI", 4, 0, 32) + bytes(8))
                                peer.shutdown(socket.SHUT_WR)
                                self.assertEqual(peer.recv(1), b"")
                            else:
                                for _ in range(66):
                                    peer.sendall(pdu(4, pdv(1, 0, bytes(16000))))
                                self.assertEqual(receive_pdu(peer), (7, bytes((0, 0, 2, 6))))
                    self.assertEqual(list(directory.iterdir()), [])


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-") and Path(sys.argv[1]).is_file():
        import test_echo
        test_echo.SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
