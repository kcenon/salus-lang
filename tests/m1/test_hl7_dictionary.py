"""합성 CodeSystem과 선택적인 원문 입력에서 M1 용어 사전의 계약을 검증한다."""

from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "review/m1-hl7/generate_dictionary.py"
spec = spec_from_file_location("salus_hl7_dictionary", SCRIPT)
generator = module_from_spec(spec)
spec.loader.exec_module(generator)

SELECTED = {
    "0003": ("A01", "A08", "A40", "O01", "O23"),
    "0008": ("AA", "AE", "AR", "CA", "CE", "CR"),
    "0076": ("ACK", "ADT", "OMI", "ORM"),
    "0104": ("2.3.1", "2.4", "2.5.1"),
    "0119": ("CA", "DC", "NW", "XO"),
    "0155": ("AL", "ER", "NE", "SU"),
    "0211": ("ASCII", "KS X 1001", "UNICODE UTF-8"),
    "0354": ("ACK", "ADT_A01", "ADT_A39", "OMI_O23", "ORM_O01"),
    "0357": ("101",),
}


def synthetic_sources():
    docs = {}
    for table, codes in SELECTED.items():
        id_ = f"v2-{table}"
        docs[table] = {
            "resourceType": "CodeSystem", "id": id_,
            "url": f"http://terminology.hl7.org/CodeSystem/{id_}", "version": "3.0.0",
            "language": "en", "caseSensitive": True, "content": "complete",
            "concept": [
                {"code": code, "display": f"synthetic {table} {code}",
                 "property": [{"code": "status", "valueCode": "active"}]}
                for code in (*reversed(codes), "not-selected")
            ],
        }
    orm = next(c for c in docs["0076"]["concept"] if c["code"] == "ORM")
    orm["display"] = "synthetic 0076 ORM \u2013 fixture"
    orm["property"].extend([{"code": "v2-concComment", "valueString": "fixture editorial"},
                            {"code": "v2-concCommentAsPub", "valueString": "fixture publication"}])
    o01 = next(c for c in docs["0003"]["concept"] if c["code"] == "O01")
    o01["property"] = [{"code": "status", "valueCode": "deprecated"}]
    return docs


class Dictionary(unittest.TestCase):
    def invoke(self, docs, *, accept_synthetic=True):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            originals = {table: json.dumps(doc).encode() for table, doc in docs.items()}
            for table, data in originals.items():
                (root / f"CodeSystem-v2-{table}.json").write_bytes(data)
            pins = ({table: sha256(data).hexdigest() for table, data in originals.items()}
                    if accept_synthetic else generator.SOURCE_SHA256)
            out, err = io.StringIO(), io.StringIO()
            with patch.object(generator, "SOURCE_SHA256", pins), redirect_stdout(out), redirect_stderr(err):
                code = generator.main([str(root)])
            for table, data in originals.items():
                self.assertEqual((root / f"CodeSystem-v2-{table}.json").read_bytes(), data)
            return code, out.getvalue(), err.getvalue()

    def decoded(self):
        result = self.invoke(synthetic_sources())
        self.assertEqual((result[0], result[2]), (0, ""))
        return json.loads(result[1])

    def test_selected_resources_codes_and_provenance(self):
        payload = self.decoded()
        self.assertEqual(payload["kind"], "salus_m1_derived_vocabulary")
        self.assertEqual((payload["schema_version"], payload["terminology_release"]), (1, "7.5.0"))
        tables = payload["tables"]
        self.assertEqual(set(tables), set(SELECTED))
        for table, codes in SELECTED.items():
            with self.subTest(table=table):
                row = tables[table]
                self.assertEqual([item["code"] for item in row["concepts"]], list(codes))
                info = row["source"]
                self.assertEqual(info["version"], "3.0.0")
                self.assertIn(f"/7.5.0/en/CodeSystem-v2-{table}.json", info["download"])
                self.assertEqual(info["sha256"],
                                 sha256(json.dumps(synthetic_sources()[table]).encode()).hexdigest())
        rendered = self.invoke(synthetic_sources())
        self.assertEqual(rendered, self.invoke(synthetic_sources()))
        self.assertTrue(rendered[1].isascii(), "JSON should be safe for a non-UTF-8 stdout locale")

    def test_table_specific_ca_and_published_status_are_separate(self):
        tables = self.decoded()["tables"]
        code = lambda table, value: next(item for item in tables[table]["concepts"] if item["code"] == value)
        self.assertEqual(code("0008", "CA")["display"], "synthetic 0008 CA")
        self.assertEqual(code("0119", "CA")["display"], "synthetic 0119 CA")
        self.assertEqual(code("0003", "O01")["status"], "deprecated")
        self.assertEqual(code("0076", "ORM")["display"], "synthetic 0076 ORM \u2013 fixture")
        self.assertEqual(code("0076", "ORM")["status"], "active")
        self.assertEqual(code("0076", "ORM")["comment"], "fixture editorial")
        self.assertEqual(code("0076", "ORM")["published_comment"], "fixture publication")

    def test_modified_bytes_and_wrong_resource_version_fail(self):
        for allow_synthetic, expected in ((False, "SHA-256"), (True, "version")):
            docs = synthetic_sources()
            docs["0003"]["version"] = "9.0.0"
            result = self.invoke(docs, accept_synthetic=allow_synthetic)
            self.assertEqual((result[0], result[1]), (2, ""))
            self.assertIn(expected, result[2])

    def test_missing_selected_code_or_duplicate_is_rejected(self):
        for remove, expected in ((True, "A08"), (False, "duplicate")):
            docs = synthetic_sources()
            events = docs["0003"]["concept"]
            a08 = next(item for item in events if item["code"] == "A08")
            if remove:
                events.remove(a08)
            else:
                events.append(a08)
            code, out, err = self.invoke(docs)
            self.assertEqual((code, out), (2, ""))
            self.assertIn(expected, err)


@unittest.skipUnless(os.environ.get("SALUS_HL7_THO_DIR"), "pinned official local directory not supplied")
class OfficialVocabulary(unittest.TestCase):
    def test_existing_m2_snapshot_vocabulary(self):
        tables = generator.generate(Path(os.environ["SALUS_HL7_THO_DIR"]))["tables"]
        rows = {table: {item["code"]: item for item in entry["concepts"]} for table, entry in tables.items()}
        self.assertEqual(sum(map(len, rows.values())), 35)
        self.assertEqual(rows["0003"]["O01"]["status"], "deprecated")
        self.assertEqual(rows["0354"]["ORM_O01"]["status"], "deprecated")
        self.assertEqual(rows["0076"]["ORM"]["published_comment"], "4 - Deprecated")
        self.assertEqual(rows["0076"]["ORM"]["status"], "active")

        versions, events, ack_codes = set(), set(), set()
        input_count = ack_count = missing = 0
        for name in ("reference", "candidate", "retry-and-rejection"):
            path = ROOT / "review/m2-equivalence/examples" / f"{name}.json"
            fixture = json.loads(path.read_bytes())
            for message in fixture["inputs"]:
                input_count += 1
                fields = message.split("\r", 1)[0].split("|")
                kind, event, structure = fields[8].split("^")
                for table, code in (("0076", kind), ("0003", event), ("0354", structure), ("0104", fields[11])):
                    self.assertIn(code, rows[table])
                versions.add(fields[11])
                events.add(event)
            for ack in fixture["acks"]:
                ack_count += 1
                kind, event, structure = ack["MSH-9"].split("^")
                for table, code in (("0076", kind), ("0003", event), ("0354", structure), ("0008", ack["MSA-1"])):
                    self.assertIn(code, rows[table])
                ack_codes.add(ack["MSA-1"])
                if "ERR-3" in ack:
                    missing += 1
                    code, label, system = ack["ERR-3"].split("^")
                    self.assertEqual((label, system), (rows["0357"][code]["display"], "HL70357"))
        self.assertEqual((input_count, ack_count, missing), (10, 10, 1))
        self.assertEqual((versions, events, ack_codes), ({"2.4", "2.5.1"}, {"A01", "A08"}, {"AA", "AE", "AR"}))


if __name__ == "__main__":
    unittest.main()
