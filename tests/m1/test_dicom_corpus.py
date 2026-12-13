"""합성 Part 10 파일을 고정 바이트 및 별도 판독기로 대조한다."""

from hashlib import sha256
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "review/m1-dicom/corpus"
GENERATOR = ROOT / "review/m1-dicom/make_corpus.py"
SALUS = ROOT / "compiler/prototype/build/salus"
CT_STORAGE = "1.2.840.10008.5.1.4.1.1.2"
STUDY = "2.25.251823734814795433188356063467571808541"
SERIES = "2.25.251823734814795433188356063467571808542"
SYNTAX = {"implicit": "1.2.840.10008.1.2", "explicit": "1.2.840.10008.1.2.1"}
CHARSETS = {
    "utf8": ("ISO_IR 192", "2.25.251823734814795433188356063467571808560"),
    "iso2022": (r"\ISO 2022 IR 149", "2.25.251823734814795433188356063467571808550"),
}
PERSON_NAMES = {"utf8": "Han^CaseU=韓^漢字=한^힣", "iso2022": "Han^CaseA=韓^漢字=한^가람"}
# 구분자의 ASCII 바이트 및 G1 재지정과 끝 패딩까지 기대값을 따로 적는다.
PN_BYTES = {
    "utf8": bytes.fromhex("48616e 5e 4361736555 3d e99f93 5e e6bca2 e5ad97 3d ed959c 5e ed9ea3"),
    "iso2022": bytes.fromhex("48616e 5e 4361736541 3d 1b242943 f9db 5e 1b242943 f9d3 edae"
                            " 3d 1b242943 c7d1 5e 1b242943 b0a1 b6f7 20"),
}
PIXELS = bytes.fromhex("0000 7f00 8000 ffff")
FILES = tuple((f"ct-{character_set}-{syntax}.dcm", character_set, syntax)
              for character_set in CHARSETS for syntax in SYNTAX)


def element(group, number, vr, value, *, explicit=True):
    tag = struct.pack("<HH", group, number)
    if not explicit:
        return tag + struct.pack("<I", len(value)) + value
    if vr == "OW":
        return tag + b"OW\0\0" + struct.pack("<I", len(value)) + value
    return tag + vr.encode("ascii") + struct.pack("<H", len(value)) + value


def ui(text):
    raw = text.encode("ascii")
    return raw + (b"\0" if len(raw) % 2 else b"")


def cs(text):
    raw = text.encode("ascii")
    return raw + (b" " if len(raw) % 2 else b"")


class Part10Corpus(unittest.TestCase):
    def test_inventory_and_file_hashes(self):
        names = [name for name, _, _ in FILES]
        self.assertCountEqual([path.name for path in CORPUS.glob("*.dcm")], names)
        lines = (CORPUS / "SHA256SUMS").read_text(encoding="ascii").splitlines()
        pinned = [line.split("  ") for line in lines]
        self.assertCountEqual([name for _, name in pinned], names)
        for digest, name in pinned:
            with self.subTest(name=name):
                self.assertEqual(sha256((CORPUS / name).read_bytes()).hexdigest(), digest)

    def test_meta_transfer_syntax_charset_pn_and_pixels_exact_bytes(self):
        for name, charset, syntax in FILES:
            with self.subTest(name=name):
                raw = (CORPUS / name).read_bytes()
                declared, instance = CHARSETS[charset]
                self.assertEqual(raw[:132], bytes(128) + b"DICM")
                self.assertEqual(raw[132:140], bytes.fromhex("0200 0000 554c 0400"))
                meta_length, = struct.unpack_from("<I", raw, 140)
                data_start = 144 + meta_length
                meta, dataset = raw[144:data_start], raw[data_start:]
                explicit = syntax == "explicit"
                for number, value in ((2, CT_STORAGE), (3, instance), (16, SYNTAX[syntax])):
                    self.assertEqual(meta.count(element(2, number, "UI", ui(value))), 1)
                self.assertTrue(dataset.startswith(element(8, 5, "CS", cs(declared), explicit=explicit)))
                for group, number, vr, value in (
                    (8, 22, "UI", ui(CT_STORAGE)), (8, 24, "UI", ui(instance)),
                    (16, 16, "PN", PN_BYTES[charset]),
                    (32, 13, "UI", ui(STUDY)), (32, 14, "UI", ui(SERIES)),
                    (32, 50, "DS", b"10\\20\\30"), (32, 55, "DS", b"1\\0\\0\\0\\1\\0 "),
                    (40, 16, "US", b"\x02\x00"), (40, 17, "US", b"\x02\x00"),
                    (40, 48, "DS", b"0.5\\0.5 "), (32736, 16, "OW", PIXELS),
                ):
                    self.assertEqual(dataset.count(element(group, number, vr, value, explicit=explicit)), 1,
                                     (group, number))
                self.assertTrue(dataset.endswith(PIXELS))
                self.assertEqual(struct.unpack("<4H", PIXELS), (0, 127, 128, 65535))

    def test_generates_same_files_from_existing_salus_fixture(self):
        with tempfile.TemporaryDirectory() as scratch:
            generated = Path(scratch) / "corpus"
            subprocess.run([sys.executable, "-IB", GENERATOR, "--salus", SALUS, generated],
                           cwd=ROOT, check=True, timeout=60, capture_output=True)
            for name, _, _ in FILES:
                with self.subTest(name=name):
                    self.assertEqual((generated / name).read_bytes(), (CORPUS / name).read_bytes())


@unittest.skipUnless(os.environ.get("SALUS_DICOM_CORPUS_DECODE"), "pydicom decoder not requested")
class IndependentPart10(unittest.TestCase):
    def test_offline_pydicom_decodes_two_charsets_and_two_transfer_syntaxes(self):
        from pydicom import dcmread
        from pydicom import config

        with config.strict_reading():
            for name, charset, syntax in FILES:
                with self.subTest(name=name):
                    declared, instance = CHARSETS[charset]
                    dataset = dcmread(CORPUS / name)
                    self.assertEqual(dataset.file_meta.TransferSyntaxUID, SYNTAX[syntax])
                    self.assertEqual(dataset.file_meta.MediaStorageSOPClassUID, CT_STORAGE)
                    self.assertEqual(dataset.file_meta.MediaStorageSOPInstanceUID, instance)
                    self.assertEqual(dataset.SOPClassUID, CT_STORAGE)
                    self.assertEqual(dataset.SOPInstanceUID, instance)
                    self.assertEqual((dataset.StudyInstanceUID, dataset.SeriesInstanceUID), (STUDY, SERIES))
                    encodings = dataset.SpecificCharacterSet
                    self.assertEqual(encodings if isinstance(encodings, str) else "\\".join(encodings), declared)
                    self.assertEqual(str(dataset.PatientName), PERSON_NAMES[charset])
                    self.assertEqual(tuple(dataset.PatientName.components), tuple(PERSON_NAMES[charset].split("=")))
                    self.assertEqual(list(dataset.ImagePositionPatient), [10, 20, 30])
                    self.assertEqual(list(dataset.ImageOrientationPatient), [1, 0, 0, 0, 1, 0])
                    self.assertEqual(list(dataset.PixelSpacing), [0.5, 0.5])
                    self.assertEqual((dataset.Rows, dataset.Columns, dataset.BitsAllocated, dataset.BitsStored,
                                      dataset.HighBit, dataset.PixelRepresentation), (2, 2, 16, 16, 15, 0))
                    self.assertEqual((dataset.SamplesPerPixel, dataset.PhotometricInterpretation),
                                     (1, "MONOCHROME2"))
                    self.assertEqual(dataset.PixelData, PIXELS)


if __name__ == "__main__":
    unittest.main()
