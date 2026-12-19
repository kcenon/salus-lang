"""세 실행기에서 Study Root 질의와 CT 하위 작업을 독립 피어와 대조한다."""

from concurrent.futures import ThreadPoolExecutor
import contextlib
from pathlib import Path
import socket
import struct
import subprocess
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))

try:
    from pydicom import dcmread
    from pydicom.dataset import Dataset
    from pydicom.uid import ExplicitVRLittleEndian, ImplicitVRLittleEndian
    from pynetdicom import StoragePresentationContexts, build_role, evt
    from pynetdicom.sop_class import (
        CTImageStorage,
        StudyRootQueryRetrieveInformationModelFind as FIND,
        StudyRootQueryRetrieveInformationModelGet as GET,
        StudyRootQueryRetrieveInformationModelMove as MOVE,
    )
except ImportError:
    dcmread = Dataset = ExplicitVRLittleEndian = ImplicitVRLittleEndian = None
    StoragePresentationContexts = build_role = evt = None
    CTImageStorage = FIND = GET = MOVE = None

from test_echo import (
    APP_CONTEXT, ENGINES, HAS_PYNETDICOM, IMPLICIT, NetworkPrograms, ROOT, association_request, command,
    fields_in, item, parse_pdu, pdu, pdv, receive_pdu, successful_release, us,
)
from test_store import fixture

STUDY, OTHER_STUDY = "2.25.902.1", "2.25.902.2"
SERIES = "2.25.903.1"
INSTANCES = [f"2.25.901.{i}" for i in range(1, 5)]
SYNTAXES = [ImplicitVRLittleEndian, ExplicitVRLittleEndian]
SYNTHETIC_PN = "SYNTHETIC^QUERY"
SUCCESS_2 = "status 0 completed 2 failed 0 warning 0 released\n"
ALL_FAILED = 0xC001
CAPTURES = Path(__file__).with_name("captures")


def association_items(body):
    offset = 0
    while offset < len(body):
        kind, _, length = struct.unpack_from(">BBH", body, offset)
        offset += 4
        end = offset + length
        if end > len(body):
            raise AssertionError(f"Invalid association item length {length}")
        yield kind, body[offset:end]
        offset = end


def identifier(level, *, study=None, series=None, instance=None, **keys):
    query = Dataset()
    query.QueryRetrieveLevel = level
    for keyword, value in (
        ("StudyInstanceUID", study), ("SeriesInstanceUID", series), ("SOPInstanceUID", instance),
        *keys.items(),
    ):
        if value is not None:
            setattr(query, keyword, value)
    return query


@unittest.skipUnless(HAS_PYNETDICOM, "pynetdicom and pydicom required (tests/dicom/requirements.txt)")
class QueryRetrieveInterop(NetworkPrograms):
    apps = ("qr_scp", "find_scu", "move_scu", "get_scu")
    scp = "qr_scp"

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.sources = []
        for i, uid in enumerate(INSTANCES):
            path = Path(cls.scratch.name) / f"source-{i}.dcm"
            data = fixture(path, SYNTAXES[i % 2], instance=uid, pixels=struct.pack("<4H", i, 127, 128, 65535))
            data.StudyInstanceUID = STUDY if i < 3 else OTHER_STUDY
            data.SeriesInstanceUID = SERIES if i < 2 else f"2.25.903.{i}"
            data.PatientName = f"{SYNTHETIC_PN}{data.StudyInstanceUID[-1]}"
            data.PatientID = f"QR-{data.StudyInstanceUID[-1]}"
            data.StudyDate = "20260101" if i < 3 else "20260102"
            data.AccessionNumber = f"QR{data.StudyInstanceUID[-1]}"
            data.SeriesNumber = 2 if i == 2 else 1
            data.InstanceNumber = 2 if i == 1 else 1
            data.save_as(path, enforce_file_format=True)
            cls.sources.append(path)

    def scp_input(self, destinations=(), *, sources=None):
        sources = self.sources if sources is None else sources
        lines = [len(sources), *sources, len(destinations)]
        for title, port in destinations:
            lines.extend((title, port))
        return self.input_lines(*lines)

    @staticmethod
    def input_lines(*lines):
        return ("\n".join(map(str, lines)) + "\n").encode()

    def run_scu(self, engine, app, *lines):
        result = subprocess.run(self.entry(engine, app), cwd=ROOT, input=self.input_lines(*lines),
                                capture_output=True, timeout=15)
        self.assertNotIn(SYNTHETIC_PN.encode(), result.stderr)
        self.assertEqual((result.returncode, result.stderr), (0, b""))
        return result.stdout.decode()

    @contextlib.contextmanager
    def server(self, ae, *handlers):
        server = ae.start_server(("127.0.0.1", 0), block=False, evt_handlers=list(handlers))
        try:
            yield server.server_address[1]
        finally:
            server.shutdown()
            server.server_close()

    @contextlib.contextmanager
    def raw_server(self, handler, *, get=False, captured_association=None):
        with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            listener.settimeout(8)

            def serve():
                peer, _ = listener.accept()
                with peer:
                    peer.settimeout(5)
                    kind, body = receive_pdu(peer)
                    self.assertEqual(kind, 1)
                    if captured_association is not None:
                        request, accept = captured_association
                        self.assertEqual(pdu(kind, body), request)
                        peer.sendall(accept)
                    else:
                        accept = body[:68] + item(16, APP_CONTEXT)
                        accept += item(33, bytes((1, 0, 0, 0)) + item(64, IMPLICIT))
                        if get:
                            for context in (3, 5):
                                accept += item(33, bytes((context, 0, 4, 0)) + item(64, IMPLICIT))
                        accept += item(80, item(81, struct.pack(">I", 16384)))
                        peer.sendall(pdu(2, accept))
                    handler(peer, self.receive_raw_request(peer))

            result = executor.submit(serve)
            yield listener.getsockname()[1]
            result.result(timeout=8)

    def receive_raw_request(self, peer):
        # 명령과 식별자 또는 영상의 마지막 PDV까지 받는다.
        encoded = bytearray()
        while True:
            kind, body = receive_pdu(peer)
            self.assertEqual(kind, 4)
            offset = 0
            while offset < len(body):
                length, context, flags = struct.unpack_from(">IBB", body, offset)
                self.assertEqual(context, 1)
                self.assertGreaterEqual(length, 2)
                end = offset + length + 4
                self.assertLessEqual(end, len(body))
                if flags & 1:
                    encoded.extend(body[offset + 6:end])
                elif flags & 2:
                    return fields_in(encoded)
                offset = end

    @contextlib.contextmanager
    def association(self, port, *services, storage_role=False, store=None, storage_syntaxes=SYNTAXES):
        ae = self.ae("QUERY_PEER")
        for service in services:
            ae.add_requested_context(service, ImplicitVRLittleEndian)
        roles = []
        if GET in services:
            ae.add_requested_context(CTImageStorage, storage_syntaxes)
            if storage_role:
                roles.append(build_role(CTImageStorage, scu_role=False, scp_role=True))
        handlers = [(evt.EVT_C_STORE, store)] if store else []
        assoc = ae.associate("127.0.0.1", port, ae_title="SALUS", ext_neg=roles, evt_handlers=handlers)
        try:
            self.assertTrue(assoc.is_established)
            yield assoc
            assoc.release()
            self.assertTrue(assoc.is_released)
        finally:
            if assoc.is_established:
                assoc.abort()

    def storage_peer(self, directory, status=0):
        calls = []

        def store(event):
            data = event.dataset
            data.file_meta = event.file_meta
            data.save_as(directory / f"{data.SOPInstanceUID}.dcm", enforce_file_format=True)
            calls.append((event.assoc, event.request.MoveOriginatorApplicationEntityTitle,
                          event.request.MoveOriginatorMessageID, str(data.SOPInstanceUID), event.request.Priority))
            return status

        return store, calls

    def compare_files(self, directory, indices, *, preserve_syntax=False, negotiated_syntax=None):
        expected = {f"{INSTANCES[i]}.dcm" for i in indices}
        self.assertEqual({path.name for path in directory.iterdir()}, expected)
        for i in indices:
            original = dcmread(self.sources[i])
            received = dcmread(directory / f"{INSTANCES[i]}.dcm")
            self.assertEqual(received.SOPInstanceUID, original.SOPInstanceUID)
            self.assertEqual(received.file_meta.MediaStorageSOPInstanceUID, original.SOPInstanceUID)
            self.assertEqual(received.PixelData, original.PixelData)
            if preserve_syntax:
                self.assertEqual(received.file_meta.TransferSyntaxUID, original.file_meta.TransferSyntaxUID)
            if negotiated_syntax is not None:
                self.assertEqual(received.file_meta.TransferSyntaxUID, negotiated_syntax)

    def final_counts(self, replies, status, completed, failed=0, warning=0):
        final, dataset = replies[-1]
        self.assertEqual((final.Status, final.NumberOfCompletedSuboperations,
                          final.NumberOfFailedSuboperations, final.NumberOfWarningSuboperations),
                         (status, completed, failed, warning))
        self.assertNotIn("NumberOfRemainingSuboperations", final)
        return dataset

    def test_salus_find_three_levels(self):
        # STUDY는 여러 인스턴스를 한 건으로 합치고 SERIES는 키로 한 건을 고르며 IMAGE의 불일치는 Pending을 내지 않는다.
        cases = (
            (("STUDY", "PatientName=SYNTHETIC^QU?RY*", ""), [STUDY, OTHER_STUDY], "StudyInstanceUID"),
            (("SERIES", f"StudyInstanceUID={STUDY}", "SeriesNumber=2", ""), ["2.25.903.2"], "SeriesInstanceUID"),
            (("IMAGE", f"StudyInstanceUID={STUDY}", f"SeriesInstanceUID={SERIES}", "InstanceNumber=9", ""),
             [], "SOPInstanceUID"),
        )
        for engine in ENGINES:
            for lines, expected, key in cases:
                with self.subTest(engine=engine, level=lines[0]), self.running_scp(
                    engine, "released", self.scp_input()
                ) as port:
                    output = self.run_scu(engine, "find_scu", port, "SALUS", *lines).splitlines()
                    self.assertEqual(output[-1], "status 0 released")
                    self.assertEqual(len(output[:-1]), len(expected))
                    for match, uid in zip(output[:-1], expected):
                        self.assertTrue(match.startswith("match "))
                        self.assertIn(f"{key}={uid}", match.split())

    def test_salus_move_new_association_for_each_instance(self):
        # 같은 MOVE에서 CT 두 건을 수신할 때 연결 객체는 다르고 원 요청의 AE와 Message ID는 같다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                received = Path(self.scratch.name) / f"move-{engine}"
                received.mkdir()
                store, calls = self.storage_peer(received)
                target = self.ae("ARCHIVE")
                target.add_supported_context(CTImageStorage, SYNTAXES)
                with self.server(target, (evt.EVT_C_STORE, store)) as destination:
                    with self.running_scp(engine, "released", self.scp_input([("ARCHIVE", destination)])) as port:
                        output = self.run_scu(engine, "move_scu", port, "SALUS", "ARCHIVE", "SERIES", STUDY, SERIES)
                        self.assertEqual(output, SUCCESS_2)
                self.assertEqual(len(calls), 2)
                self.assertIsNot(calls[0][0], calls[1][0])
                self.assertEqual([(title, msg) for _, title, msg, _, _ in calls], [("SALUS_SCU", 51966)] * 2)
                self.compare_files(received, (0, 1), preserve_syntax=True)

    def test_salus_get_same_association_both_transfer_syntaxes(self):
        # 같은 GET 연결에서 두 CT 전송 구문을 받아 각 파일의 전송 구문과 픽셀을 보존한다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                received = Path(self.scratch.name) / f"get-{engine}"
                received.mkdir()
                with self.running_scp(engine, "released", self.scp_input()) as port:
                    output = self.run_scu(engine, "get_scu", port, "SALUS", received, "SERIES", STUDY, SERIES)
                    self.assertEqual(output, SUCCESS_2)
                self.compare_files(received, (0, 1), preserve_syntax=True)

    def test_salus_scp_accepts_captured_dcmtk_get_request(self):
        # DCMTK의 17,429바이트 요청에서 문맥 121개에 결과를 내고 CT 역할에만 응답한다.
        request = (CAPTURES / "dcmtk-getscu-associate-rq.bin").read_bytes()
        expected = {}
        supported = {str(GET).encode(), str(CTImageStorage).encode()}
        for kind, value in association_items(request[6 + 68:]):
            if kind == 32:
                sop, = (uid for subtype, uid in association_items(value[4:]) if subtype == 48)
                expected[value[0]] = 0 if sop in supported else 3
        self.assertEqual((len(expected), list(expected.values()).count(0)), (121, 2))
        ct = str(CTImageStorage).encode()
        ct_role = struct.pack(">H", len(ct)) + ct + bytes((0, 1))
        for engine in ENGINES:
            with self.subTest(engine=engine), self.running_scp(
                engine, "released", self.scp_input()
            ) as port, self.raw_peer(port) as peer:
                peer.sendall(request)
                kind, body = receive_pdu(peer)
                self.assertEqual(kind, 2)
                results = []
                roles = []
                for item_type, value in association_items(body[68:]):
                    if item_type == 33:
                        results.append((value[0], value[2]))
                    if item_type == 80:
                        roles.extend(role for subtype, role in association_items(value) if subtype == 84)
                self.assertCountEqual(results, expected.items())
                self.assertEqual(roles, [ct_role])
                successful_release(peer)

    def test_salus_get_accepts_captured_dcmqrscp_response(self):
        # 중복 CT 역할 항목이 담긴 DCMTK 응답 뒤에 Salus가 C-GET을 보내고 정상 해제하는지 확인한다.
        request = (CAPTURES / "salus-get-associate-rq.bin").read_bytes()
        accept = (CAPTURES / "dcmqrscp-get-associate-ac.bin").read_bytes()
        get_uid = str(GET).encode()
        get_uid += b"\0" * (len(get_uid) % 2)

        def get(peer, request_fields):
            self.assertEqual(request_fields[0x0002], get_uid)
            self.assertEqual(request_fields[0x0100], us(0x0010))
            reply = command(((0x0002, get_uid), (0x0100, us(0x8010)), (0x0120, request_fields[0x0110]),
                             (0x0800, us(0x0101)), (0x0900, us(0)),
                             (0x1021, us(0)), (0x1022, us(0)), (0x1023, us(0))))
            peer.sendall(pdu(4, pdv(1, 3, reply)))
            self.assertEqual(receive_pdu(peer), (5, bytes(4)))
            peer.sendall(pdu(6, bytes(4)))

        for engine in ENGINES:
            with self.subTest(engine=engine), self.raw_server(get, captured_association=(request, accept)) as port:
                output = self.run_scu(engine, "get_scu", port, "DCMTK_PACS", self.scratch.name, "STUDY", STUDY)
                self.assertEqual(output, "status 0 completed 0 failed 0 warning 0 released\n")

    def test_pynetdicom_get_with_all_storage_contexts(self):
        # 많은 Storage 문맥과 역할을 함께 제안해도 GET과 두 CT 하위 작업이 완료되어야 한다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                received = Path(self.scratch.name) / f"peer-large-get-{engine}"
                received.mkdir()
                store, calls = self.storage_peer(received)
                ae = self.ae("QUERY_PEER")
                ae.requested_contexts = StoragePresentationContexts
                ae.add_requested_context(GET, ImplicitVRLittleEndian)
                roles = [build_role(context.abstract_syntax, scu_role=False, scp_role=True)
                         for context in StoragePresentationContexts]
                with self.running_scp(engine, "released", self.scp_input()) as port:
                    assoc = ae.associate("127.0.0.1", port, ae_title="SALUS", ext_neg=roles,
                                         evt_handlers=[(evt.EVT_C_STORE, store)])
                    try:
                        self.assertTrue(assoc.is_established)
                        query = identifier("SERIES", study=STUDY, series=SERIES)
                        self.assertFalse(self.final_counts(list(assoc.send_c_get(query, GET)), 0, 2))
                        assoc.release()
                        self.assertTrue(assoc.is_released)
                    finally:
                        if assoc.is_established:
                            assoc.abort()
                self.assertCountEqual([call[3] for call in calls], INSTANCES[:2])
                self.compare_files(received, (0, 1), negotiated_syntax=ImplicitVRLittleEndian)

    def test_pynetdicom_invokes_three_services_on_one_association(self):
        # 다른 문맥의 FIND·MOVE·GET을 같은 연결에 순서대로 보내도 문맥과 Message ID가 섞이지 않는다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                move_dir = Path(self.scratch.name) / f"peer-move-{engine}"
                get_dir = Path(self.scratch.name) / f"peer-get-{engine}"
                move_dir.mkdir()
                get_dir.mkdir()
                move_store, move_calls = self.storage_peer(move_dir)
                get_store, get_calls = self.storage_peer(get_dir)
                target = self.ae("ARCHIVE")
                target.add_supported_context(CTImageStorage, SYNTAXES)
                with self.server(target, (evt.EVT_C_STORE, move_store)) as destination:
                    with self.running_scp(engine, "released", self.scp_input([("ARCHIVE", destination)])) as port:
                        with self.association(port, FIND, MOVE, GET, storage_role=True, store=get_store) as assoc:
                            query = identifier("IMAGE", study=STUDY, series=SERIES, instance="", InstanceNumber="")
                            found = list(assoc.send_c_find(query, FIND, msg_id=511))
                            self.assertEqual([status.Status for status, _ in found], [0xFF00, 0xFF00, 0])
                            self.assertEqual([str(ds.SOPInstanceUID) for _, ds in found[:-1]], INSTANCES[:2])
                            self.assertEqual([ds.InstanceNumber for _, ds in found[:-1]], [1, 2])
                            self.assertEqual([ds.RetrieveAETitle for _, ds in found[:-1]], ["SALUS"] * 2)
                            self.assertIsNone(found[-1][1])
                            query = identifier("IMAGE", study=STUDY, series=SERIES, instance=INSTANCES[1])
                            self.assertFalse(self.final_counts(
                                list(assoc.send_c_move(query, "ARCHIVE", MOVE, msg_id=512, priority=1)), 0, 1))
                            query = identifier("SERIES", study=STUDY, series=SERIES)
                            self.assertFalse(self.final_counts(list(assoc.send_c_get(query, GET, msg_id=513, priority=1)), 0, 2))
                self.assertEqual(len(get_calls), 2)
                self.assertIs(get_calls[0][0], get_calls[1][0])
                self.assertEqual([call[-1] for call in move_calls], [1])
                self.assertEqual([call[-1] for call in get_calls], [1, 1])
                self.compare_files(move_dir, (1,), preserve_syntax=True)
                self.compare_files(get_dir, (0, 1), negotiated_syntax=ImplicitVRLittleEndian)

    def test_get_reports_only_the_instance_incompatible_with_the_proposed_syntax(self):
        # Explicit만 제안하면 Implicit 보관본이 실패하고, Implicit만 제안하면 SQ가 있는 Explicit 보관본이 실패한다.
        with_sequence = Path(self.scratch.name) / "source-with-sequence.dcm"
        data = dcmread(self.sources[1])
        data.ReferencedStudySequence = []
        data.save_as(with_sequence, enforce_file_format=True)
        for engine in ENGINES:
            for syntax, successful, rejected, sources in (
                (ExplicitVRLittleEndian, 1, 0, self.sources),
                (ImplicitVRLittleEndian, 0, 1, (self.sources[0], with_sequence)),
            ):
                with self.subTest(engine=engine, syntax=syntax):
                    received = Path(self.scratch.name) / f"get-{engine}-{syntax}"
                    received.mkdir()
                    store, calls = self.storage_peer(received)
                    with self.running_scp(engine, "released", self.scp_input(sources=sources)) as port:
                        with self.association(port, GET, storage_role=True, store=store,
                                              storage_syntaxes=[syntax]) as assoc:
                            query = identifier("SERIES", study=STUDY, series=SERIES)
                            replies = list(assoc.send_c_get(query, GET))
                            failed = self.final_counts(replies, 0xB000, 1, failed=1)
                            self.assertEqual(str(failed.FailedSOPInstanceUIDList), INSTANCES[rejected])
                    self.assertEqual([uid for _, _, _, uid, _ in calls], [INSTANCES[successful]])
                    self.compare_files(received, (successful,), negotiated_syntax=syntax)

    def test_salus_scus_against_pynetdicom(self):
        # 독립 SCP의 FIND 식별자와 retrieve Pending, STORE, 최종 응답을 각 Salus SCU가 구분한다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                move_dir = Path(self.scratch.name) / f"from-peer-move-{engine}"
                get_dir = Path(self.scratch.name) / f"from-peer-get-{engine}"
                move_dir.mkdir()
                get_dir.mkdir()
                store, _ = self.storage_peer(move_dir)
                target = self.ae("ARCHIVE")
                target.add_supported_context(CTImageStorage, SYNTAXES)
                ae = self.ae("QUERY_PEER")
                for service in (FIND, MOVE, GET):
                    ae.add_supported_context(service, ImplicitVRLittleEndian)
                ae.add_supported_context(CTImageStorage, SYNTAXES, scu_role=False, scp_role=True)
                ae.add_requested_context(CTImageStorage, SYNTAXES)
                requests = []

                def find(event):
                    request = event.identifier
                    requests.append(("find", request.QueryRetrieveLevel, request.PatientID,
                                     request.get("StudyInstanceUID", "missing")))
                    response = identifier("STUDY", study=STUDY, PatientID="QR-1",
                                          RetrieveAETitle="SALUS", InstanceAvailability="ONLINE",
                                          SpecificCharacterSet="ISO_IR 6", StorageMediaFileSetID="ARCHIVE",
                                          StorageMediaFileSetUID="1.2.3")
                    yield 0xFF00, response

                def move(event):
                    requests.append(("move", event.identifier.QueryRetrieveLevel, str(event.identifier.SeriesInstanceUID)))
                    if event.move_destination != "ARCHIVE":
                        yield None, None
                        return
                    yield "127.0.0.1", destination
                    yield 2
                    for source in self.sources[:2]:
                        yield 0xFF00, dcmread(source)

                def get(event):
                    requests.append(("get", event.identifier.QueryRetrieveLevel, str(event.identifier.SeriesInstanceUID)))
                    yield 2
                    for source in self.sources[:2]:
                        yield 0xFF00, dcmread(source)

                with self.server(target, (evt.EVT_C_STORE, store)) as destination:
                    with self.server(ae, (evt.EVT_C_FIND, find), (evt.EVT_C_MOVE, move), (evt.EVT_C_GET, get)) as port:
                        found = self.run_scu(engine, "find_scu", port, "QUERY_PEER", "STUDY", "PatientID=", "")
                        self.assertEqual(found, "match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS "
                                                f"PatientID=QR-1 StudyInstanceUID={STUDY}\nstatus 0 released\n")
                        self.assertEqual(self.run_scu(engine, "find_scu", port, "QUERY_PEER", "STUDY",
                                                      "Modality=CT", ""), "invalid endpoint or query\n")
                        self.assertEqual(self.run_scu(engine, "move_scu", port, "QUERY_PEER", "ARCHIVE",
                                                      "SERIES", STUDY, SERIES), SUCCESS_2)
                        self.assertEqual(self.run_scu(engine, "get_scu", port, "QUERY_PEER", get_dir,
                                                      "SERIES", STUDY, SERIES), SUCCESS_2)
                self.assertEqual(requests, [("find", "STUDY", "", ""), ("move", "SERIES", SERIES),
                                            ("get", "SERIES", SERIES)])
                self.compare_files(move_dir, (0, 1))
                self.compare_files(get_dir, (0, 1))

    def test_unknown_destination_hierarchy_and_get_without_role(self):
        # 미등록 AE와 상위 UID 누락은 하위 전송 전에 거절하고 역할 없는 CT에는 STORE를 보내지 않는다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                calls = []
                target = self.ae("KNOWN")
                target.add_supported_context(CTImageStorage, SYNTAXES)

                def unexpected_store(event):
                    calls.append(event)
                    return 0

                with self.server(target, (evt.EVT_C_STORE, unexpected_store)) as destination:
                    with self.running_scp(engine, "released", self.scp_input([("KNOWN", destination)])) as port:
                        with self.association(port, FIND, MOVE, GET, store=unexpected_store) as assoc:
                            result = list(assoc.send_c_find(identifier("SERIES", series=""), FIND))
                            self.assertEqual([(s.Status, ds) for s, ds in result], [(0xA900, None)])
                            invalid = identifier("STUDY", study="", series=SERIES)
                            result = list(assoc.send_c_find(invalid, FIND))
                            self.assertEqual([(s.Status, ds) for s, ds in result], [(0xA900, None)])
                            query = identifier("IMAGE", study=STUDY, series=SERIES, instance=INSTANCES[0])
                            replies = list(assoc.send_c_move(query, "UNKNOWN", MOVE))
                            self.final_counts(replies, 0xA801, 0)
                            invalid = identifier("SERIES", series=SERIES)
                            replies = list(assoc.send_c_move(invalid, "KNOWN", MOVE))
                            self.assertEqual(len(replies), 1)
                            self.assertFalse(self.final_counts(replies, 0xA900, 0))  # 식별자 없음: None 또는 빈 Dataset
                            replies = list(assoc.send_c_get(invalid, GET))
                            self.assertEqual(len(replies), 1)
                            self.assertFalse(self.final_counts(replies, 0xA900, 0))  # 식별자 없음: None 또는 빈 Dataset
                            replies = list(assoc.send_c_get(query, GET))
                            failed = self.final_counts(replies, ALL_FAILED, 0, failed=1)
                            self.assertEqual(str(failed.FailedSOPInstanceUIDList), INSTANCES[0])
                            no_match = identifier("STUDY", study="2.25.902.999")
                            replies = list(assoc.send_c_get(no_match, GET))
                            self.assertFalse(self.final_counts(replies, 0, 0))
                self.assertEqual(calls, [])

    def test_move_reports_unknown_destination_from_salus_scp(self):
        for engine in ENGINES:
            with self.subTest(engine=engine), self.running_scp(engine, "released", self.scp_input()) as port:
                output = self.run_scu(engine, "move_scu", port, "SALUS", "UNKNOWN", "STUDY", STUDY)
                self.assertEqual(output, "status 43009 completed 0 failed 0 warning 0 released\n")

    def test_move_reports_storage_rejection_and_failed_uid(self):
        # 정상 TCP·Association에서 받은 STORE 거절을 실패로 세고 성공한 다른 인스턴스와 구분한다.
        for engine in ENGINES:
            with self.subTest(engine=engine):
                target = self.ae("ARCHIVE")
                target.add_supported_context(CTImageStorage, SYNTAXES)

                def store(event):
                    if event.dataset.SOPInstanceUID == INSTANCES[2]:
                        return 0xB000
                    return 0xA700 if event.dataset.SOPInstanceUID == INSTANCES[1] else 0

                with self.server(target, (evt.EVT_C_STORE, store)) as destination:
                    with self.running_scp(engine, "released", self.scp_input([("ARCHIVE", destination)])) as port:
                        output = self.run_scu(engine, "move_scu", port, "SALUS", "ARCHIVE", "SERIES", STUDY, SERIES)
                        self.assertEqual(output, f"failed-uids {INSTANCES[1]}\n"
                                                 "status 45056 completed 1 failed 1 warning 0 released\n")
                    with self.running_scp(engine, "released", self.scp_input([("ARCHIVE", destination)])) as port:
                        with self.association(port, MOVE) as assoc:
                            query = identifier("SERIES", study=STUDY, series=SERIES)
                            failed = self.final_counts(list(assoc.send_c_move(query, "ARCHIVE", MOVE)),
                                                       0xB000, 1, failed=1)
                            self.assertEqual(str(failed.FailedSOPInstanceUIDList), INSTANCES[1])
                            query = identifier("IMAGE", study=STUDY, series="2.25.903.2", instance=INSTANCES[2])
                            received_commands = []
                            assoc.bind(evt.EVT_DIMSE_RECV, lambda event: received_commands.append(event.message.command_set))
                            warning = list(assoc.send_c_move(query, "ARCHIVE", MOVE))
                            self.assertFalse(self.final_counts(warning, 0xB000, 0, warning=1))
                            final = received_commands[-1]
                            self.assertEqual((final.CommandField, final.Status, final.CommandDataSetType),
                                             (0x8021, 0xB000, 0x0101))

    def test_move_reports_unreachable_destination_and_keeps_association(self):
        # 리슨하지 않는 목적지의 모든 인스턴스를 실패로 세고 같은 연결에서 다음 요청을 처리한다.
        for engine in ENGINES:
            with self.subTest(engine=engine), socket.socket() as closed_port:
                closed_port.bind(("127.0.0.1", 0))
                destination = closed_port.getsockname()[1]
                with self.running_scp(engine, "released", self.scp_input([("CLOSED", destination)])) as port:
                    with self.association(port, MOVE, FIND) as assoc:
                        assoc.dimse_timeout = 10
                        assoc.network_timeout = 10
                        query = identifier("SERIES", study=STUDY, series=SERIES)
                        replies = list(assoc.send_c_move(query, "CLOSED", MOVE))
                        failed = self.final_counts(replies, ALL_FAILED, 0, failed=2)
                        self.assertEqual(list(failed.FailedSOPInstanceUIDList), INSTANCES[:2])
                        query = identifier("IMAGE", study=STUDY, series=SERIES, instance=INSTANCES[0])
                        found = list(assoc.send_c_find(query, FIND))
                        self.assertEqual([status.Status for status, _ in found], [0xFF00, 0])
                        self.assertEqual(str(found[0][1].SOPInstanceUID), INSTANCES[0])
                        self.assertIsNone(found[-1][1])

    def test_move_uses_store_response_when_destination_closes(self):
        # 응답 전 EOF는 실패이며, 성공 응답 뒤 release의 EOF는 완료 집계를 바꾸지 않는다.
        for engine in ENGINES:
            for responded in (True, False):
                with self.subTest(engine=engine, responded=responded):
                    def store(peer, request):
                        self.assertEqual(request[0x0100], us(1))
                        self.assertEqual(request[0x1000].rstrip(b"\0").decode(), INSTANCES[0])
                        if responded:
                            response = command(((0x0100, us(0x8001)), (0x0120, request[0x0110]),
                                                (0x0800, us(0x0101)), (0x0900, us(0))))
                            peer.sendall(pdu(4, pdv(1, 3, response)))
                            self.assertEqual(receive_pdu(peer), (5, bytes(4)))

                    with self.raw_server(store) as destination:
                        with self.running_scp(engine, "released", self.scp_input([("ARCHIVE", destination)])) as port:
                            output = self.run_scu(engine, "move_scu", port, "SALUS", "ARCHIVE",
                                                  "IMAGE", STUDY, SERIES, INSTANCES[0])
                    if responded:
                        self.assertEqual(output, "status 0 completed 1 failed 0 warning 0 released\n")
                    else:
                        self.assertEqual(output, f"failed-uids {INSTANCES[0]}\n"
                                                 "status 49153 completed 0 failed 1 warning 0 released\n")

    def test_retrieve_scu_checks_raw_response_counts_and_identifier(self):
        # SCU 샘플은 계층 오류를 송신 전에 거르므로 A900H 수신은 원시 바이트로 확인한다.
        absent = (None, None, None, None)
        success = (None, 1, 0, 0)
        pending = (1, 0, 0, 0)
        failed = (None, 0, 1, 0)
        uid = INSTANCES[0].encode()
        uid += b"\0" * (len(uid) % 2)
        uid_list = struct.pack("<HHI", 8, 0x0058, len(uid)) + uid
        complete = [(0xFF00, pending, b""), (0, (0, 1, 0, 0), b"")]
        valid = [
            (complete, "status 0 completed 1 failed 0 warning 0 released\n"),
            ([(0xA801, absent, b"")], "status 43009 released\n"),
            ([(0xA900, (None, 0, 0, 0), b"")], "status 43264 completed 0 failed 0 warning 0 released\n"),
            ([(ALL_FAILED, failed, b"")], "status 49153 completed 0 failed 1 warning 0 released\n"),
            ([(ALL_FAILED, absent, uid_list)], f"failed-uids {INSTANCES[0]}\nstatus 49153 released\n"),
        ]
        invalid = [
            (0xB000, failed, b""),
            (0, success, uid_list),
            (0xFF00, pending, uid_list),
            (0xA801, (None, 0, None, None), b""),
            (0xA900, absent, struct.pack("<HHI", 8, 0x0052, 6) + b"STUDY "),
        ]
        for status, counts, data in ((0xFF00, pending, b""), (0, success, b""),
                                     (0xB000, failed, uid_list), (ALL_FAILED, failed, uid_list)):
            for index, count in enumerate(counts):
                if count is not None:
                    invalid.append((status, counts[:index] + (None,) + counts[index + 1:], data))

        cases = valid + [([reply] + (complete[1:] if reply[0] == 0xFF00 else []), None) for reply in invalid]
        for engine in ENGINES:
            for service, app, argument in ((MOVE, "move_scu", "ARCHIVE"),
                                           (GET, "get_scu", self.scratch.name)):
                for replies, expected in cases:
                    with self.subTest(engine=engine, app=app, responses=replies):
                        def retrieve(peer, request):
                            frames = bytearray()
                            for status, counts, data in replies:
                                field, = struct.unpack("<H", request[0x0100])
                                fields = [(0x0100, us(field | 0x8000)), (0x0120, request[0x0110]),
                                          (0x0800, us(0 if data else 0x0101)), (0x0900, us(status))]
                                fields.extend((tag, us(count)) for tag, count in enumerate(counts, 0x1020)
                                              if count is not None)
                                message = pdv(1, 3, command(fields))
                                if data:
                                    message += pdv(1, 2, data)
                                frames.extend(pdu(4, message))
                            peer.sendall(frames)
                            if expected is not None:
                                self.assertEqual(receive_pdu(peer), (5, bytes(4)))
                                peer.sendall(pdu(6, bytes(4)))
                            else:
                                self.assertEqual(receive_pdu(peer), (7, bytes((0, 0, 2, 6))))

                        with self.raw_server(retrieve, get=service == GET) as port:
                            output = self.run_scu(engine, app, port, "SALUS", argument, "STUDY", STUDY)
                        self.assertEqual(output, expected if expected is not None else f"{app.split('_')[0]} failed\n")

    def test_wrong_context_and_truncated_pdu_abort_without_response(self):
        # 협상되지 않은 QR 문맥과 TCP에서 끊긴 프레임은 DIMSE 성공 응답으로 이어지지 않는다.
        for engine in ENGINES:
            for truncated in (False, True):
                outcome = "truncated-pdu" if truncated else "protocol-error"
                with self.subTest(engine=engine, outcome=outcome), self.running_scp(
                    engine, outcome, self.scp_input()
                ) as port, self.raw_peer(port) as peer:
                    peer.sendall(association_request([(1, str(FIND).encode(), IMPLICIT)]))
                    self.assertEqual(parse_pdu(receive_pdu(peer)), {1: 0})
                    if truncated:
                        peer.sendall(struct.pack(">BBI", 4, 0, 32) + bytes(8))
                        peer.shutdown(socket.SHUT_WR)
                    else:
                        peer.sendall(pdu(4, pdv(3, 3, bytes(12))))
                        self.assertEqual(receive_pdu(peer), (7, bytes((0, 0, 2, 6))))
                    self.assertEqual(peer.recv(1), b"")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-") and Path(sys.argv[1]).is_file():
        import test_echo
        test_echo.SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
