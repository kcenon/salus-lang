"""저장된 FHIR R4의 선택 경계와 선택적 공식 스키마 대조를 실행한다."""

from hashlib import sha256
import json
import os
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "review/m1-fhir/corpus"
M2 = ROOT / "review/m2-equivalence/examples"
SCHEMA_SHA256 = "2230406893b4cf002a4ee1e5e2bbeca22ac5d2d4931b3e9ef7b9594bbc376a01"
PROFILE_SHA256 = "c95aa595a5e78e33d7f7915eb01ea3915e5acfdca4dafee24ebd6af72ec0eb52"
ABSENT_REASON = "http://hl7.org/fhir/StructureDefinition/data-absent-reason"
LOCAL_EXTENSION = "https://salus.example/fhir/StructureDefinition/synthetic-marker"
LOCAL_MODIFIER = "https://salus.example/fhir/StructureDefinition/synthetic-modifier"
STUDY_IDENTIFIER = {"system": "urn:dicom:uid", "value": "urn:oid:2.25.321001"}
STATUS_CODES = ("registered", "available", "cancelled", "entered-in-error", "unknown")
# Negative structural outcomes are declared independently of the official schema implementation.
STUDIES = {
    "study-available": (None, "available"),
    "study-entered-in-error": (None, "entered-in-error"),
    "study-missing-status": ("missing-status", None),
    "study-missing-subject": ("missing-subject", "available"),
    "study-invalid-status": ("invalid-status", "complete"),
}
PATIENTS = {
    "reference": {"case-a": "p-71"},
    "candidate": {"case-a": "p-95"},
    "retry-and-rejection": {"case-a": "expected-a", "case-b": "expected-b", "case-c": "expected-c"},
}


class DecimalToken(str):
    """JSON 숫자 토큰의 철자를 보관하며 인용 문자열과 구분한다."""


def fixture(name, **options):
    return json.loads((CORPUS / f"{name}.json").read_bytes(), **options)


def m2_patients(snapshot):
    return json.loads((M2 / f"{snapshot}.json").read_bytes())["patients"]


def study_issue(resource):
    # R4의 status/subject 최소 카디널리티와 status 값만 보는 국소 검사다.
    if "status" not in resource and "_status" not in resource:
        return "missing-status"
    if "subject" not in resource:
        return "missing-subject"
    if "status" in resource and resource["status"] not in STATUS_CODES:
        return "invalid-status"
    return None


class R4Corpus(unittest.TestCase):
    def test_imagingstudy_status_subject_and_reference(self):
        self.assertCountEqual([path.stem for path in CORPUS.glob("*.json")],
                              (*STUDIES, "patient-primitive-extension", "patient-unknown-modifier",
                               "observation-decimal", "observation-quoted-decimal"))
        for name, (reason, expected_status) in STUDIES.items():
            with self.subTest(name=name):
                study = fixture(name)
                self.assertEqual(study["resourceType"], "ImagingStudy")
                self.assertEqual(study_issue(study), reason)
                self.assertEqual(study.get("status"), expected_status)
                self.assertEqual(study["identifier"], [STUDY_IDENTIFIER])
                if reason == "missing-subject":
                    self.assertNotIn("subject", study)
                else:
                    self.assertEqual(study["subject"], {"reference": "Patient/p-71"})
        self.assertEqual(m2_patients("reference")["case-a"]["id"], "p-71")

    def test_m2_patient_finals_are_reused_without_conversion(self):
        for snapshot, expected in PATIENTS.items():
            with self.subTest(snapshot=snapshot):
                patients = m2_patients(snapshot)
                self.assertEqual({key: resource["id"] for key, resource in patients.items()}, expected)
                self.assertTrue(all(p["resourceType"] == "Patient" and p["active"] is True
                                    and p["identifier"] for p in patients.values()))

    def test_primitive_extension_without_value_and_distinct_modifier(self):
        patient = fixture("patient-primitive-extension")
        self.assertEqual(patient["resourceType"], "Patient")
        self.assertNotIn("birthDate", patient)
        self.assertEqual(patient["_birthDate"],
                         {"extension": [{"url": ABSENT_REASON, "valueCode": "unknown"}]})
        self.assertEqual(patient["extension"], [{"url": LOCAL_EXTENSION, "valueString": "synthetic"}])
        self.assertNotIn("modifierExtension", patient)
        modifier = fixture("patient-unknown-modifier")
        self.assertEqual(modifier["resourceType"], "Patient")
        self.assertEqual(modifier["modifierExtension"], [{"url": LOCAL_MODIFIER, "valueBoolean": True}])
        self.assertNotIn("extension", modifier)

    def test_decimal_spelling_is_a_json_number_not_a_quoted_string(self):
        for name, token_type in (("observation-decimal", DecimalToken), ("observation-quoted-decimal", str)):
            with self.subTest(name=name):
                quantity = fixture(name, parse_float=DecimalToken)["valueQuantity"]
                self.assertIs(type(quantity["value"]), token_type)
                self.assertEqual(quantity["value"], "1.50")
                self.assertEqual((quantity["system"], quantity["code"]), ("http://unitsofmeasure.org", "mm"))


@unittest.skipUnless(os.environ.get("SALUS_FHIR_R4_DIR"), "pinned official R4 inputs not supplied")
class OfficialR4(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from jsonschema.validators import validator_for

        directory = Path(os.environ["SALUS_FHIR_R4_DIR"])
        dictionary = {}
        for filename, expected in (("fhir.schema.json", SCHEMA_SHA256),
                                   ("imagingstudy.profile.json", PROFILE_SHA256)):
            data = (directory / filename).read_bytes()
            if sha256(data).hexdigest() != expected:
                raise ValueError(f"{filename} SHA-256 does not match the pinned R4 artifact")
            dictionary[filename] = json.loads(data)
        cls.profile = dictionary["imagingstudy.profile.json"]
        schema = dictionary["fhir.schema.json"]
        selected = {}
        for kind in ("ImagingStudy", "Patient", "Observation"):
            view = {"$schema": schema["$schema"], "definitions": schema["definitions"],
                    "$ref": f"#/definitions/{kind}"}
            selected[kind] = validator_for(view)(view)
        cls.validators = selected

    def errors(self, resource):
        return list(self.validators[resource["resourceType"]].iter_errors(resource))

    def test_official_structuredefinition_and_schema_primitive_gap(self):
        self.assertEqual(self.profile["url"], "http://hl7.org/fhir/StructureDefinition/ImagingStudy")
        self.assertEqual((self.profile["version"], self.profile["fhirVersion"]), ("4.0.1", "4.0.1"))
        fields = {row["id"]: row for row in self.profile["snapshot"]["element"]}
        for name in ("ImagingStudy.status", "ImagingStudy.subject"):
            self.assertEqual((fields[name]["min"], fields[name]["max"]), (1, "1"))
        self.assertEqual(fields["ImagingStudy.status"]["binding"]["strength"], "required")
        self.assertEqual(fields["ImagingStudy.subject"]["type"], [{
            "code": "Reference", "targetProfile": [f"http://hl7.org/fhir/StructureDefinition/{t}"
                                                    for t in ("Patient", "Device", "Group")],
        }])

        absent = fixture("study-missing-status")
        self.assertEqual(self.errors(absent), [])
        self.assertEqual(study_issue(absent), "missing-status")

    def test_public_json_schema_checks_other_cases_and_m2_patients(self):
        for name in ("study-available", "study-entered-in-error", "patient-primitive-extension",
                     "patient-unknown-modifier", "observation-decimal"):
            with self.subTest(name=name):
                self.assertEqual(self.errors(fixture(name)), [])
        for name, rule, path in (("study-missing-subject", "required", []),
                                 ("study-invalid-status", "enum", ["status"]),
                                 ("observation-quoted-decimal", "type", ["valueQuantity", "value"])):
            with self.subTest(name=name):
                error, = self.errors(fixture(name))
                self.assertEqual((error.validator, list(error.path)), (rule, path))
                if rule == "required":
                    self.assertIn("subject", error.validator_value)
        for snapshot in PATIENTS:
            for name, patient in m2_patients(snapshot).items():
                with self.subTest(snapshot=snapshot, patient=name):
                    self.assertEqual(self.errors(patient), [])


if __name__ == "__main__":
    unittest.main()
