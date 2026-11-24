"""합성 HL7 바이트의 구조와 연관 필드를 고정한 기대값과 대조한다."""

from hashlib import sha256
import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "review/m1-hl7/corpus"
# 메시지 장의 구조와 테스트 시나리오에서 미리 고른 필드다.
# 필드 번호는 HL7 번호다. MSH-1은 구분자이므로 특별히 취급한다.
REQUESTS = {
    "a01-original": ("ADT^A01^ADT_A01", "IN-A01-01", "2.5.1", "", "", "", "MSH EVN PID PV1"),
    "a01-missing-id": ("ADT^A01^ADT_A01", "MISSING", "2.5.1", "", "", "", "MSH EVN PID PV1"),
    "a08-enhanced-utf8": ("ADT^A08^ADT_A01", "M1-A08", "2.5.1", "AL", "AL",
                          "UNICODE UTF-8", "MSH EVN PID PV1"),
    "a40-euc-kr": ("ADT^A40^ADT_A39", "M1-A40", "2.5.1", "", "",
                   "KS X 1001", "MSH EVN PID MRG"),
    "orm-o01-ascii": ("ORM^O01^ORM_O01", "M1-ORM", "2.3.1", "", "", "ASCII", "MSH PID ORC OBR"),
    "omi-o23-ascii": ("OMI^O23^OMI_O23", "M1-OMI", "2.5.1", "AL", "NE",
                      "ASCII", "MSH PID ORC OBR IPC"),
}
# 응답 자체의 MSH-10, 상관할 요청, 단계와 코드.
ACKS = {
    "ack-a01-original-aa": ("M1-ACK-A01", "a01-original", "original", "AA"),
    "ack-a01-original-ae": ("M1-ACK-AE", "a01-missing-id", "original", "AE"),
    "ack-a08-commit-ca": ("M1-A08-COMMIT", "a08-enhanced-utf8", "accept", "CA"),
    "ack-a08-app-aa": ("M1-A08-APP", "a08-enhanced-utf8", "application", "AA"),
    "ack-omi-commit-ca": ("M1-OMI-COMMIT", "omi-o23-ascii", "accept", "CA"),
}
ENCODINGS = {"": "ascii", "ASCII": "ascii", "UNICODE UTF-8": "utf-8", "KS X 1001": "euc_kr"}


def raw(name):
    return (CORPUS / f"{name}.hl7").read_bytes()


def segments(data, encoding):
    return [part.decode(encoding).split("|") for part in data[:-1].split(b"\r")]


def field(segment, number):
    if segment[0] == "MSH":
        if number == 1:
            return "|"
        number -= 1
    return segment[number] if number < len(segment) else ""


def request(name):
    declared = REQUESTS[name][5]
    return segments(raw(name), ENCODINGS[declared])


class Corpus(unittest.TestCase):
    def test_raw_byte_hashes(self):
        manifest = (CORPUS / "SHA256SUMS").read_text(encoding="ascii").splitlines()
        pinned = [line.split("  ") for line in manifest]
        self.assertCountEqual([name for _, name in pinned],
                              [f"{name}.hl7" for name in REQUESTS.keys() | ACKS.keys()])
        for expected, name in pinned:
            with self.subTest(name=name):
                self.assertEqual(sha256((CORPUS / name).read_bytes()).hexdigest(), expected)

    def test_inventory_cr_boundaries_and_unframed_bytes(self):
        self.assertEqual({path.stem for path in CORPUS.glob("*.hl7")}, REQUESTS.keys() | ACKS.keys())
        for name in REQUESTS.keys() | ACKS.keys():
            with self.subTest(name=name):
                data = raw(name)
                self.assertTrue(data.startswith(b"MSH|^~\\&|"))
                self.assertTrue(data.endswith(b"\r"))
                self.assertTrue(all(data[:-1].split(b"\r")))
                for byte in (b"\n", b"\x00", b"\x0b", b"\x1c"):
                    self.assertNotIn(byte, data)

    def test_message_types_versions_conditions_and_segments(self):
        for name, expected in REQUESTS.items():
            with self.subTest(name=name):
                header, *body = request(name)
                self.assertEqual(tuple(field(header, i) for i in (9, 10, 12, 15, 16, 18)),
                                 expected[:-1])
                self.assertEqual(" ".join(row[0] for row in (header, *body)), expected[-1])
                if body[0][0] == "EVN":
                    self.assertEqual(field(body[0], 1), expected[0].split("^")[1])

    def test_name_encodings_and_patient_merge_direction(self):
        utf = request("a08-enhanced-utf8")
        self.assertEqual(field(utf[2], 5), "\ud7a3^\u6f22\u5b57")
        self.assertIn(bytes.fromhex("ed9ea35ee6bca2e5ad97"), raw("a08-enhanced-utf8"))
        # CPython은 KS X 1001의 단일 2바이트 매핑 밖에서도 조합을 제공한다.
        self.assertEqual("\ud7a3".encode("euc_kr"), bytes.fromhex("a4d4a4bea4d3a4be"))
        kr = request("a40-euc-kr")
        self.assertEqual(field(kr[2], 5), "\ud55c^\u6f22\u5b57")
        self.assertIn(bytes.fromhex("c7d15ef9d3edae"), raw("a40-euc-kr"))
        self.assertEqual(field(kr[2], 3), "P-A40-KEEP^^^SYNTH^MR")
        self.assertEqual(field(kr[3], 1), "P-A40-PRIOR^^^SYNTH^MR")

    def test_order_fields_keep_accession_and_study_roles(self):
        for name, order in (("orm-o01-ascii", "ORDER-M1-ORM"), ("omi-o23-ascii", "ORDER-M1-OMI")):
            with self.subTest(name=name):
                msg = request(name)
                self.assertEqual((field(msg[2], 1), field(msg[2], 2)), ("NW", f"{order}^SALUS"))
                self.assertEqual(field(msg[3], 2), f"{order}^SALUS")
                self.assertEqual(field(msg[3], 4), "CT-TEST^Synthetic CT^99SALUS")
        self.assertEqual(field(request("orm-o01-ascii")[3], 18), "ACC-ORM")
        ipc = request("omi-o23-ascii")[4]
        self.assertEqual(tuple(field(ipc, i) for i in range(1, 6)),
                         ("ACC-OMI^SALUS", "PROC-OMI^SALUS", "2.25.321001",
                          "STEP-OMI^SALUS", "CT^^DCM"))

    def test_ack_phases_codes_correlation_and_error(self):
        ids = {row[1] for row in REQUESTS.values()}
        self.assertEqual(len(ids), len(REQUESTS))
        for name, (control, related, phase, code) in ACKS.items():
            with self.subTest(name=name):
                header, msa, *errors = segments(raw(name), "ascii")
                original = request(related)[0]
                kind = field(original, 9).split("^")[1]
                self.assertEqual((header[0], field(header, 9), field(header, 10), field(header, 12)),
                                 ("MSH", f"ACK^{kind}^ACK", control, "2.5.1"))
                self.assertEqual(tuple(field(header, i) for i in (3, 4, 5, 6)),
                                 tuple(field(original, i) for i in (5, 6, 3, 4)))
                self.assertEqual(tuple(field(msa, i) for i in (0, 1, 2)),
                                 ("MSA", code, field(original, 10)))
                self.assertNotIn(control, ids)
                ids.add(control)
                self.assertEqual(field(header, 11), field(original, 11))
                self.assertEqual(field(header, 16), "")
                if phase == "original":
                    self.assertEqual((field(original, 15), field(original, 16)), ("", ""))
                    self.assertEqual(field(header, 15), "")
                elif phase == "accept":
                    self.assertEqual((field(original, 15), code, field(header, 15)), ("AL", "CA", ""))
                else:
                    self.assertEqual((field(original, 16), code, field(header, 15)), ("AL", "AA", "NE"))
                if code == "AE":
                    error, = errors
                    self.assertEqual((error[0], field(error, 3), field(error, 4)),
                                     ("ERR", "101^Required field missing^HL70357", "E"))
                    self.assertEqual(field(request(related)[2], 3), "")
                else:
                    self.assertEqual(errors, [])

    def test_enhanced_commit_and_application_are_separate_observations(self):
        header = request("a08-enhanced-utf8")[0]
        self.assertEqual((field(header, 4), field(header, 6)), ("REG-SITE", "ADT-SINK"))
        commit = segments(raw("ack-a08-commit-ca"), "ascii")[0]
        application = segments(raw("ack-a08-app-aa"), "ascii")[0]
        self.assertEqual((field(commit, 7), field(application, 7)),
                         ("20261124090001+0000", "20261124090002+0000"))

    def test_existing_m2_original_inputs_are_identical(self):
        examples = ROOT / "review/m2-equivalence/examples"
        original = json.loads((examples / "reference.json").read_bytes())
        retry = json.loads((examples / "retry-and-rejection.json").read_bytes())
        self.assertEqual(raw("a01-original"), original["inputs"][0].encode("ascii"))
        self.assertEqual(raw("a01-missing-id"), retry["inputs"][4].encode("ascii"))


if __name__ == "__main__":
    unittest.main()
