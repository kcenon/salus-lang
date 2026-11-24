"""Check the positive M1 seed inventory against the original fixture bytes."""
import csv
import hashlib
import unittest
from pathlib import Path

from test_dicom_corpus import FILES
from test_fhir_corpus import STUDIES
from test_hl7_corpus import ACKS, REQUESTS


ROOT = Path(__file__).resolve().parents[2]
CATALOG = ROOT / "review/m1-seeds.tsv"
# Use the fixed case definitions used by each reader, independent of the catalog.
HL7_NORMAL = (REQUESTS.keys() - {"a01-missing-id"}) | {
    name for name, (_, _, _, status) in ACKS.items() if status in {"AA", "CA"}
}
FHIR_NORMAL = {name for name, (issue, _) in STUDIES.items() if issue is None} | {
    "observation-decimal", "patient-primitive-extension",
}
SOURCES = {
    "hl7": {f"review/m1-hl7/corpus/{name}.hl7" for name in HL7_NORMAL},
    "fhir": {f"review/m1-fhir/corpus/{name}.json" for name in FHIR_NORMAL},
    "dicom": {f"review/m1-dicom/corpus/{name}" for name, _, _ in FILES},
}


class NormalSeedCatalog(unittest.TestCase):
    def catalog_rows(self):
        with CATALOG.open(encoding="utf-8", newline="") as source:
            reader = csv.DictReader(source, delimiter="\t")
            self.assertEqual(reader.fieldnames, ["kind", "path", "sha256", "format", "expected"])
            return list(reader)

    def check_rows(self, rows):
        expected = [(kind, path) for kind, paths in SOURCES.items() for path in paths]
        self.assertCountEqual([(row["kind"], row["path"]) for row in rows], expected, "normal seed paths")
        for row in rows:
            with self.subTest(path=row["path"]):
                self.assertNotIn(None, row)
                path = Path(row["path"])
                self.assertEqual(hashlib.sha256((ROOT / path).read_bytes()).hexdigest(), row["sha256"])
                self.assertTrue(row["format"] and row["expected"])

    def test_catalog_pins_one_original_file_per_normal_case(self):
        self.check_rows(self.catalog_rows())

    def test_rejected_fixture_cannot_replace_normal_seed_with_matching_digest(self):
        for normal, rejected in (("a01-original.hl7", "a01-missing-id.hl7"),
                                 ("study-available.json", "study-missing-subject.json")):
            with self.subTest(rejected=rejected):
                rows = self.catalog_rows()
                row = next(row for row in rows if Path(row["path"]).name == normal)
                path = Path(row["path"]).with_name(rejected)
                row.update(path=path.as_posix(), sha256=hashlib.sha256((ROOT / path).read_bytes()).hexdigest())
                with self.assertRaisesRegex(AssertionError, "normal seed paths"):
                    self.check_rows(rows)
