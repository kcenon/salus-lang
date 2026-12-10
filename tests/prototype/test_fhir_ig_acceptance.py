"""Issue #95 FHIR R4 base vs KR Core IG profile independent oracle and 3-engine acceptance tests.

Runs examples/fhir_ig_validator/main.sal across AST, MIR, and LLVM native engines
and cross-checks base R4 vs IG profile separation against an independent Python
reference oracle.
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/fhir_ig_validator/main.sal"
PROJECT = ROOT / "examples/fhir_ig_validator/fhir_ig_validator.salproj"

KRCORE_ID_SYSTEMS = {
    "urn:oid:2.16.410.100001.1",
    "http://www.hl7korea.or.kr/CodeSystem/hira-edi-patient-id",
}
VALID_GENDERS = {"", "male", "female", "other", "unknown"}
VALID_OBS_STATUSES = {"registered", "preliminary", "final", "amended"}


@dataclass(frozen=True)
class OraclePatient:
    resource_type: str
    has_identifier: bool
    identifier_system: str
    has_name: bool
    gender: str
    has_unknown_modifier_ext: bool


@dataclass(frozen=True)
class OracleObservation:
    resource_type: str
    status: str
    code_system: str
    code_value: str
    category_system: str
    category_code: str
    has_subject: bool
    has_effective_dt: bool
    has_unknown_modifier_ext: bool


def oracle_patient(p: OraclePatient):
    if p.has_unknown_modifier_ext:
        return ("MODEXT_REJECTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED")
    if p.resource_type != "Patient":
        return ("BASE_FAIL", "ERR_BASE_INVALID_RESOURCE_TYPE", "SKIPPED_BASE_FAILED")
    if p.gender not in VALID_GENDERS:
        return ("BASE_FAIL", "ERR_BASE_INVALID_GENDER_CODE", "SKIPPED_BASE_FAILED")
    if not p.has_identifier:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MISSING_IDENTIFIER_1_N")
    if p.identifier_system not in KRCORE_ID_SYSTEMS:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_INVALID_IDENTIFIER_SYSTEM")
    if not p.has_name:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MISSING_NAME_1_N")
    if not p.gender:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MISSING_GENDER_1_1")
    return ("PASS", "OK", "OK")


def oracle_vitals(o: OracleObservation):
    if o.has_unknown_modifier_ext:
        return ("MODEXT_REJECTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED")
    if o.resource_type != "Observation":
        return ("BASE_FAIL", "ERR_BASE_INVALID_RESOURCE_TYPE", "SKIPPED_BASE_FAILED")
    if o.status not in VALID_OBS_STATUSES:
        return ("BASE_FAIL", "ERR_BASE_INVALID_OBS_STATUS", "SKIPPED_BASE_FAILED")
    if not o.code_value:
        return ("BASE_FAIL", "ERR_BASE_MISSING_OBS_CODE", "SKIPPED_BASE_FAILED")
    if (
        o.category_system != "http://terminology.hl7.org/CodeSystem/observation-category"
        or o.category_code != "vital-signs"
    ):
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_CATEGORY_BINDING_MISMATCH")
    if o.code_system != "http://loinc.org":
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_LOINC_SYSTEM_REQUIRED")
    if not o.has_subject:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MISSING_SUBJECT_1_1")
    if not o.has_effective_dt:
        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MISSING_EFFECTIVE_DT_1_1")
    return ("PASS", "OK", "OK")


def expected_oracle_lines():
    lines = [
        "IG_PROFILE_PATIENT=http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-patient",
        "IG_PROFILE_VITALS=http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-vital-signs",
    ]
    cases = [
        ("patient_krcore_valid", oracle_patient(OraclePatient(
            "Patient", True, "urn:oid:2.16.410.100001.1", True, "female", False,
        ))),
        ("patient_base_ok_profile_missing_id", oracle_patient(OraclePatient(
            "Patient", False, "", True, "male", False,
        ))),
        ("patient_unknown_modext", oracle_patient(OraclePatient(
            "Patient", True, "urn:oid:2.16.410.100001.1", True, "female", True,
        ))),
        ("vitals_krcore_valid", oracle_vitals(OracleObservation(
            "Observation", "final", "http://loinc.org", "8867-4",
            "http://terminology.hl7.org/CodeSystem/observation-category", "vital-signs",
            True, True, False,
        ))),
        ("vitals_base_ok_profile_non_loinc", oracle_vitals(OracleObservation(
            "Observation", "final", "http://hospital.local/codes", "LOCAL-HR-01",
            "http://terminology.hl7.org/CodeSystem/observation-category", "vital-signs",
            True, True, False,
        ))),
        ("vitals_base_invalid_status", oracle_vitals(OracleObservation(
            "Observation", "invalid-status", "http://loinc.org", "8867-4",
            "http://terminology.hl7.org/CodeSystem/observation-category", "vital-signs",
            True, True, False,
        ))),
    ]
    for label, (cls, base, prof) in cases:
        lines.append(f"CASE {label}: class={cls} base={base} profile={prof}")
    return lines


class FhirIgAcceptanceTest(unittest.TestCase):
    def _run_salus(self, *args):
        return subprocess.run(
            [str(BINARY), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def test_three_engines_match_independent_oracle(self):
        expected = expected_oracle_lines()

        ast_res = self._run_salus("run", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
        self.assertEqual(ast_res.stdout.splitlines(), expected)

        mir_res = self._run_salus("run", "--engine", "mir", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
        self.assertEqual(mir_res.stdout, ast_res.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "fhir_ig_validator"
            build_res = self._run_salus("build", "-o", str(exe), str(ENTRY.relative_to(ROOT)))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

    def test_salproj_verify_and_tests_pass(self):
        verify_res = self._run_salus("verify", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(verify_res.returncode, 0, verify_res.stderr)
        self.assertIn("7 IDs, 0 issues", verify_res.stdout)

        test_res = self._run_salus("test", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(test_res.returncode, 0, test_res.stderr)
        self.assertIn("3 passed, 0 failed, 0 errors", test_res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
