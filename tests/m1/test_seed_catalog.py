"""M1 정상 입력 목록을 원래 픽스처 바이트와 대조한다."""
import csv
import hashlib
import sys
import unittest
from pathlib import Path

# `python3 -IB tests/m1/test_seed_catalog.py`(verify --full의 단계)로 직접 실행하면 격리 모드라 이 디렉터리가
# 가져오기 경로에 없다. discover로 실행할 때와 같이 옆 시험 모듈을 찾도록 이 디렉터리를 더한다.
sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_dicom_corpus import FILES
from test_fhir_corpus import STUDIES
from test_hl7_corpus import ACKS, REQUESTS


ROOT = Path(__file__).resolve().parents[2]
CATALOG = ROOT / "review/m1-seeds.tsv"
# 목록과 독립적으로 각 판독기에 사용한 고정 사례 정의를 확인한다.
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


if __name__ == "__main__":
    unittest.main()
