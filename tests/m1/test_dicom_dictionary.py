"""독립 합성 DocBook과 선택적인 공식 원본에서 PS3.6 생성기를 확인한다."""

from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
import io
import json
import os
from pathlib import Path
import re
import tempfile
import unittest
from unittest.mock import patch
from xml.sax.saxutils import escape


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "review/m1-dicom/generate_dictionary.py"
spec = spec_from_file_location("salus_dicom_dictionary", SCRIPT)
generator = module_from_spec(spec)
spec.loader.exec_module(generator)


def table(number, examples):
    headers = "".join(f"<th>{label}</th>" for label in ("Tag", "Name", "Keyword", "VR", "VM", ""))
    rows = "".join("<tr>" + "".join(f"<td><para>{escape(field)}</para></td>" for field in example)
                   + "</tr>" for example in examples)
    return f'<table xml:id="table_{number}-1"><thead><tr>{headers}</tr></thead><tbody>{rows}</tbody></table>'


def row(tag, keyword, vr, vm, status=""):
    return tag, "Synthetic display name", keyword, vr, vm, status


DATA_ROWS = (
    row("(602x,30x0)", "Synthetic\u200bOverlay", "OB or OW", "2-2n"),
    row("(0600,1234)", "", "", "", "RET (2004) - See Note"),
    row("(0028,0001)", "SyntheticUnion", "US or SS or OW", "1-n or 1", "DICOS"),
    row("(FFFE,E000)", "SyntheticDelimiter", "See Note", "1"),
    row("(0020,1234)", "SyntheticBounded", "DS", "1-8", "DICONDE"),
)


def fixture(data=DATA_ROWS):
    source = ('<book xmlns="http://docbook.org/ns/docbook" label="PS3.6">'
              '<subtitle>DICOM PS3.6 2026d - Data Dictionary</subtitle><chapter>'
              + table(6, data)
              + table(7, (row("(0002,0010)", "SyntheticMeta", "UI", "1"),))
              + table(8, (row("(0004,1220)", "SyntheticDirectory", "SQ", "1"),))
              + table(9, (row("(0006,0001)", "SyntheticRtp", "SQ", "1"),))
              + '</chapter></book>')
    return source.encode("utf-8")


class Dictionary(unittest.TestCase):
    def invoke(self, data, *, synthetic=True):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "part06.xml"
            path.write_bytes(data)
            out, err = io.StringIO(), io.StringIO()
            digest = sha256(data).hexdigest() if synthetic else generator.SOURCE_SHA256
            with patch.object(generator, "SOURCE_SHA256", digest), redirect_stdout(out), redirect_stderr(err):
                status = generator.main([str(path)])
            self.assertEqual(path.read_bytes(), data)
            return status, out.getvalue(), err.getvalue()

    def decoded(self):
        status, out, err = self.invoke(fixture())
        self.assertEqual((status, err), (0, ""))
        return json.loads(out)

    def test_registries_stay_separate_and_are_deterministic(self):
        payload = self.decoded()
        groups = payload["registries"]
        self.assertEqual({group: len(rows) for group, rows in groups.items()},
                         {"data_elements": 5, "file_meta": 1, "directory": 1, "rtp": 1})
        self.assertEqual([item["tag"] for item in groups["data_elements"]],
                         ["00201234", "00280001", "06001234", "602x30x0", "FFFEE000"])
        self.assertEqual(groups["file_meta"][0]["vr"], {"kind": "listed", "values": ["UI"]})
        self.assertEqual(payload["schema_version"], 1)
        self.assertEqual(payload["source"]["edition"], "2026d")
        self.assertEqual(payload["source"]["tables"],
                         {"data_elements": "6-1", "file_meta": "7-1", "directory": "8-1", "rtp": "9-1"})
        self.assertEqual(payload["source"]["sha256"], sha256(fixture()).hexdigest())
        self.assertNotIn("Synthetic display name", json.dumps(payload))
        self.assertEqual(self.invoke(fixture()), self.invoke(fixture()))

    def test_patterns_and_alternative_vr_are_preserved(self):
        rows = {record["tag"]: record for record in self.decoded()["registries"]["data_elements"]}
        overlay = rows["602x30x0"]
        self.assertEqual((overlay["tag_value"], overlay["tag_mask"], overlay["keyword"]),
                         ("60203000", "FFF0FF0F", "SyntheticOverlay"))
        self.assertEqual(overlay["vr"], {"kind": "listed", "values": ["OB", "OW"]})
        self.assertEqual(rows["00280001"]["vr"], {"kind": "listed", "values": ["US", "SS", "OW"]})

    def test_vm_range_alternatives_steps_and_status(self):
        rows = {record["tag"]: record for record in self.decoded()["registries"]["data_elements"]}
        self.assertEqual(rows["602x30x0"]["vm"], [{"min": 2, "max": None, "multiple": 2}])
        self.assertEqual(rows["00280001"]["vm_expression"], "1-n or 1")
        self.assertEqual(rows["00280001"]["vm"],
                         [{"min": 1, "max": None, "multiple": 1}, {"min": 1, "max": 1, "multiple": 1}])
        self.assertEqual(rows["00201234"]["vm"], [{"min": 1, "max": 8, "multiple": 1}])
        self.assertEqual(rows["00280001"]["status"]["profile"], "DICOS")
        self.assertEqual(rows["00201234"]["status"]["profile"], "DICONDE")
        retired = rows["06001234"]
        self.assertEqual(retired["status"],
                         {"retired": True, "last_edition": "2004", "profile": None, "note": True})
        self.assertEqual((retired["keyword"], retired["vr"], retired["vm"]),
                         (None, {"kind": "unspecified"}, None))
        self.assertEqual(rows["FFFEE000"]["vr"], {"kind": "see_note"})

    def test_edition_and_bytes_are_checked(self):
        for source, allow_synthetic, expected in (
            (b"not a document", False, "SHA-256"),
            (fixture().replace(b"2026d", b"2026e"), True, "edition"),
            (fixture().replace(b"table_9-1", b"table_9-2"), True, "table_9-1"),
        ):
            with self.subTest(expected=expected):
                code, out, err = self.invoke(source, synthetic=allow_synthetic)
                self.assertEqual((code, out), (2, ""))
                self.assertIn(expected, err)

    def test_drift_or_duplicate_fails_closed(self):
        for record, expected in (
            (DATA_ROWS[0], "duplicate"),
            (row("(7654,1234)", "BadVR", "choose", "1"), "VR"),
            (row("(7654,1234)", "BadVM", "CS", "4-2"), "VM"),
        ):
            with self.subTest(expected=expected):
                code, out, err = self.invoke(fixture(DATA_ROWS + (record,)))
                self.assertEqual((code, out), (2, ""))
                self.assertIn(expected, err)


@unittest.skipUnless(os.environ.get("SALUS_DICOM_PS36_XML"), "pinned official local XML not supplied")
class OfficialPacsDictionary(unittest.TestCase):
    def test_ps36_tags_used_by_pacs_sources(self):
        data = Path(os.environ["SALUS_DICOM_PS36_XML"]).read_bytes()
        payload = generator.generate(data)["registries"]
        self.assertEqual({group: len(rows) for group, rows in payload.items()},
                         {"data_elements": 5268, "file_meta": 22, "directory": 19, "rtp": 1})
        source = (ROOT / "examples/dicom/dicom/dataset.sal").read_text(encoding="utf-8")
        ct = source.split("export fn synthetic_ct(", 1)[1].split("export fn publish(", 1)[0]
        meta = source.split("export fn publish(", 1)[1].split("export fn load(", 1)[0]
        for group, section, count in (("data_elements", ct, 38), ("file_meta", meta, 7)):
            rows = {row["tag"]: row for row in payload[group]}
            seen = []
            for call in re.finditer(r'^    (text_element|unsigned_short|header)\(\w+, (?:explicit|true), '
                                   r'(\d+), (\d+), (?:"([A-Z]{2})"|\d+)', section, re.M):
                name, number, element, vr = call.groups()
                tag = f"{int(number):04X}{int(element):04X}"
                seen.append(tag)
                self.assertIn("US" if name == "unsigned_short" else vr,
                              rows[tag]["vr"]["values"], tag)
            self.assertEqual(len(seen), count)
            self.assertEqual(len(set(seen)), count)

        ct_rows = {row["tag"]: row for row in payload["data_elements"]}
        for tag in ("00081110", "00081115", "00081140", "00082112"):
            self.assertEqual(ct_rows[tag]["vr"]["values"], ["SQ"], tag)
        self.assertEqual(ct_rows["00200037"]["vm"], [{"min": 6, "max": 6, "multiple": 1}])
        self.assertEqual(ct_rows["7FE00010"]["vr"]["values"], ["OB", "OW"])
        self.assertEqual(ct_rows["60xx3000"]["tag_mask"], "FF00FFFF")


if __name__ == "__main__":
    unittest.main()
