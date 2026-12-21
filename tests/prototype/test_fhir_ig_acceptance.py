"""Issue #95 FHIR R4 base vs KR Core IG profile independent oracle and 3-engine acceptance tests.

Runs examples/fhir_ig_validator/main.sal across AST, MIR, and LLVM native engines
and cross-checks base R4 vs IG profile separation against an independent Python
reference oracle.
"""
from dataclasses import dataclass
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/fhir_ig_validator/main.sal"
PROJECT = ROOT / "examples/fhir_ig_validator/fhir_ig_validator.salproj"
KRCORE_BUNDLE = ROOT / "review/m1-fhir/profiles/krcore-r4-profiles.bundle.json"
USCORE_BUNDLE = ROOT / "review/m1-fhir/profiles/uscore-r4-profiles.bundle.json"
CORPUS_PRIM_EXT = ROOT / "review/m1-fhir/corpus/patient-primitive-extension.json"
CORPUS_MODEXT = ROOT / "review/m1-fhir/corpus/patient-unknown-modifier.json"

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
        self.assertIn("4 passed, 0 failed, 0 errors", test_res.stdout)

    def test_stdlib_structure_definition_bundles_krcore_and_uscore_three_engines(self):
        oracle_vs = {
            "http://hl7.org/fhir/ValueSet/administrative-gender": {"male", "female", "other", "unknown"},
            "http://hl7.org/fhir/ValueSet/observation-status": {
                "registered", "preliminary", "final", "amended",
                "corrected", "cancelled", "entered-in-error", "unknown",
            },
            "http://hl7.org/fhir/ValueSet/imagingstudy-status": {
                "registered", "available", "cancelled", "entered-in-error", "unknown",
            },
            "http://terminology.hl7.org/ValueSet/observation-category": {
                "social-history", "vital-signs", "imaging", "laboratory",
                "procedure", "survey", "exam", "therapy", "activity",
            },
            "http://hl7.org/fhir/ValueSet/observation-category": {
                "social-history", "vital-signs", "imaging", "laboratory",
                "procedure", "survey", "exam", "therapy", "activity",
            },
            "http://www.hl7korea.or.kr/fhir/krcore/ValueSet/krcore-patient-identifier-systems": {
                "urn:oid:2.16.410.100001.1",
                "http://www.hl7korea.or.kr/CodeSystem/hira-edi-patient-id",
                "urn:oid:2.16.410.100001.2",
            },
            "http://hl7.org/fhir/ValueSet/observation-vitalsignresult": {
                "85353-1", "9279-1", "8867-4", "2708-6", "8310-5", "8302-2",
                "9843-4", "29463-7", "39156-5", "85354-9", "8480-6", "8462-4",
            },
        }

        def has_modext(node):
            if isinstance(node, dict):
                return "modifierExtension" in node or any(has_modext(v) for v in node.values())
            if isinstance(node, list):
                return any(has_modext(v) for v in node)
            return False

        def collect_vals(node, segs):
            cur = [node]
            for seg in segs:
                nxt = []
                for item in cur:
                    if isinstance(item, dict) and seg in item:
                        val = item[seg]
                        if val is None or val == "":
                            continue
                        if isinstance(val, list):
                            for sub in val:
                                if sub is not None and sub != "":
                                    nxt.append(sub)
                        else:
                            nxt.append(val)
                cur = nxt
            return cur

        def oracle_sd(resource_text, sd_obj):
            if has_modext(sd_obj) or sd_obj.get("resourceType") != "StructureDefinition":
                return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
            sd_type = sd_obj.get("type", "")
            elems = (sd_obj.get("differential") or {}).get("element") or []
            if not sd_obj.get("url") or not sd_type or not elems:
                return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
            dot = chr(46)
            for el in elems:
                path = el.get("path", "")
                if path != sd_type and not path.startswith(sd_type + dot):
                    return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
                if "max" in el and el["max"] != "*" and not str(el["max"]).isdigit():
                    return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
                binding = el.get("binding") or {}
                if binding.get("strength") == "required":
                    if binding.get("valueSet") not in oracle_vs:
                        return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_UNKNOWN_VALUESET")
            try:
                res = json.loads(resource_text)
            except Exception:
                return ("BASE_FAIL", "ERR_FHIR_JSON", "SKIPPED_BASE_FAILED")
            if has_modext(res):
                return ("MODEXT_REJECTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED", "ERR_MODIFIER_EXTENSION_UNSUPPORTED")
            if res.get("resourceType") != sd_type:
                return ("BASE_FAIL", "ERR_BASE_INVALID_RESOURCE_TYPE", "SKIPPED_BASE_FAILED")
            if sd_type == "Patient":
                if "gender" in res and res["gender"] not in oracle_vs["http://hl7.org/fhir/ValueSet/administrative-gender"]:
                    return ("BASE_FAIL", "ERR_BASE_INVALID_GENDER", "SKIPPED_BASE_FAILED")
            elif sd_type == "Observation":
                if res.get("status") not in oracle_vs["http://hl7.org/fhir/ValueSet/observation-status"]:
                    return ("BASE_FAIL", "ERR_BASE_INVALID_OBS_STATUS", "SKIPPED_BASE_FAILED")
                code_obj = res.get("code") or {}
                codings = code_obj.get("coding") or []
                if not (codings and codings[0].get("code")) and not code_obj.get("text"):
                    return ("BASE_FAIL", "ERR_BASE_MISSING_OBS_CODE", "SKIPPED_BASE_FAILED")
            for el in elems:
                path = el["path"]
                if path == sd_type:
                    continue
                vals = collect_vals(res, path.split(dot)[1:])
                if "min" in el and len(vals) < int(el["min"]):
                    return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MIN_CARDINALITY")
                if "max" in el and el["max"] != "*" and len(vals) > int(el["max"]):
                    return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_MAX_CARDINALITY")
                for fk in ("fixedUri", "fixedCode", "fixedString"):
                    if fk in el and str(el[fk]) not in [str(v) for v in vals]:
                        return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_FIXED_VALUE")
                binding = el.get("binding") or {}
                if binding.get("strength") == "required":
                    allowed = oracle_vs[binding["valueSet"]]
                    for v in vals:
                        if str(v) not in allowed:
                            return ("BASE_PASS_PROFILE_FAIL", "OK", "ERR_IG_BINDING_VIOLATION")
            return ("PASS", "OK", "OK")

        def oracle_bundle(resource_text, bundle_obj, url):
            if has_modext(bundle_obj) or bundle_obj.get("resourceType") != "Bundle":
                return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
            for entry in bundle_obj.get("entry") or []:
                res = entry.get("resource") or {}
                if res.get("resourceType") == "StructureDefinition" and res.get("url") == url:
                    return oracle_sd(resource_text, res)
            return ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_NOT_FOUND")

        kr_bundle_obj = json.loads(KRCORE_BUNDLE.read_text(encoding="utf-8"))
        us_bundle_obj = json.loads(USCORE_BUNDLE.read_text(encoding="utf-8"))
        kr_pat = "http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-patient"
        kr_vit = "http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-vital-signs"
        us_pat = "http://hl7.org/fhir/us/core/StructureDefinition/us-core-patient"
        us_vit = "http://hl7.org/fhir/us/core/StructureDefinition/us-core-vital-signs"

        max1_sd = json.dumps({
            "resourceType": "StructureDefinition",
            "url": "https://salus.example/StructureDefinition/single-id-patient",
            "type": "Patient",
            "differential": {"element": [{"path": "Patient"}, {"path": "Patient.identifier", "min": 1, "max": "1"}]},
        })
        unknown_vs_sd = json.dumps({
            "resourceType": "StructureDefinition",
            "url": "https://salus.example/StructureDefinition/unknown-vs",
            "type": "Patient",
            "differential": {"element": [
                {"path": "Patient"},
                {"path": "Patient.gender", "binding": {"strength": "required", "valueSet": "https://salus.example/ValueSet/unknown"}},
            ]},
        })

        p_kr_ok = json.dumps({
            "resourceType": "Patient",
            "id": "SECRET-PAT-ID",
            "identifier": [{"system": "urn:oid:2.16.410.100001.1", "value": "900101-1234567"}],
            "name": [{"family": "Kim", "given": ["Minjun"]}],
            "gender": "male",
        })
        p_kr_no_id = json.dumps({
            "resourceType": "Patient",
            "id": "p-no-id",
            "name": [{"family": "Kim"}],
            "gender": "female",
        })
        p_kr_bad_sys = json.dumps({
            "resourceType": "Patient",
            "id": "SECRET-PAT-ID",
            "identifier": [{"system": "https://hospital.local/mrn", "value": "SECRET-MRN"}],
            "name": [{"family": "Kim"}],
            "gender": "female",
        })
        p_kr_no_name = json.dumps({
            "resourceType": "Patient",
            "id": "p-no-name",
            "identifier": [{"system": "urn:oid:2.16.410.100001.1", "value": "P-2"}],
            "gender": "male",
        })
        p_kr_no_gender = json.dumps({
            "resourceType": "Patient",
            "id": "p-no-gender",
            "identifier": [{"system": "urn:oid:2.16.410.100001.1", "value": "P-3"}],
            "name": [{"family": "Park"}],
        })
        p_kr_bad_gender = json.dumps({
            "resourceType": "Patient",
            "id": "p-bad-gender",
            "identifier": [{"system": "urn:oid:2.16.410.100001.1", "value": "P-4"}],
            "name": [{"family": "Park"}],
            "gender": "nonbinary",
        })
        p_escaped_modext = (
            '{"resourceType":"Patient","id":"p-esc",'
            '"\\u006dodifierExtension":[{"url":"https://salus.example/ext","valueBoolean":true}],'
            '"identifier":[{"system":"urn:oid:2.16.410.100001.1","value":"P-5"}],'
            '"name":[{"family":"Park"}],"gender":"female"}'
        )
        p_two_ids = json.dumps({
            "resourceType": "Patient",
            "id": "p-two-ids",
            "identifier": [
                {"system": "urn:oid:2.16.410.100001.1", "value": "A"},
                {"system": "urn:oid:2.16.410.100001.1", "value": "B"},
            ],
            "name": [{"family": "Lee"}],
            "gender": "female",
        })
        o_ok = json.dumps({
            "resourceType": "Observation",
            "id": "obs-hr-1",
            "status": "final",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "http://loinc.org", "code": "8867-4"}]},
            "subject": {"reference": "Patient/SECRET-PAT-ID"},
            "effectiveDateTime": "2026-12-20T09:00:00Z",
        })
        o_non_loinc = json.dumps({
            "resourceType": "Observation",
            "id": "obs-local",
            "status": "final",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "https://hospital.local/codes", "code": "LOCAL-HR"}]},
            "subject": {"reference": "Patient/p-1"},
            "effectiveDateTime": "2026-12-20T09:00:00Z",
        })
        o_no_effdt = json.dumps({
            "resourceType": "Observation",
            "id": "obs-no-dt",
            "status": "final",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "http://loinc.org", "code": "8867-4"}]},
            "subject": {"reference": "Patient/p-1"},
        })
        o_bad_status = json.dumps({
            "resourceType": "Observation",
            "id": "obs-bad-st",
            "status": "invalid-status",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "http://loinc.org", "code": "8867-4"}]},
            "subject": {"reference": "Patient/p-1"},
            "effectiveDateTime": "2026-12-20T09:00:00Z",
        })
        p_us_missing_val = json.dumps({
            "resourceType": "Patient",
            "id": "p-us-noval",
            "identifier": [{"system": "http://hospital.example.org/mrn"}],
            "name": [{"family": "Doe"}],
            "gender": "other",
        })
        o_us_ok = json.dumps({
            "resourceType": "Observation",
            "id": "obs-us-bp",
            "status": "final",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "http://loinc.org", "code": "8480-6"}]},
            "subject": {"reference": "Patient/p-us-1"},
            "effectiveDateTime": "2026-12-20T09:00:00Z",
        })
        o_us_bad_loinc = json.dumps({
            "resourceType": "Observation",
            "id": "obs-us-nonvital",
            "status": "final",
            "category": [{"coding": [{"system": "http://terminology.hl7.org/CodeSystem/observation-category", "code": "vital-signs"}]}],
            "code": {"coding": [{"system": "http://loinc.org", "code": "1234-5"}]},
            "subject": {"reference": "Patient/p-us-1"},
            "effectiveDateTime": "2026-12-20T09:00:00Z",
        })

        prim_ext_text = CORPUS_PRIM_EXT.read_text(encoding="utf-8")
        modext_text = CORPUS_MODEXT.read_text(encoding="utf-8")

        scenarios = [
            ("kr_patient_valid", "bundle", "kr", kr_pat, p_kr_ok),
            ("kr_patient_missing_id", "bundle", "kr", kr_pat, p_kr_no_id),
            ("kr_patient_invalid_id_sys", "bundle", "kr", kr_pat, p_kr_bad_sys),
            ("kr_patient_missing_name", "bundle", "kr", kr_pat, p_kr_no_name),
            ("kr_patient_missing_gender", "bundle", "kr", kr_pat, p_kr_no_gender),
            ("kr_patient_invalid_base_gender", "bundle", "kr", kr_pat, p_kr_bad_gender),
            ("kr_patient_escaped_modext", "bundle", "kr", kr_pat, p_escaped_modext),
            ("custom_patient_max_cardinality", "sd", max1_sd, "", p_two_ids),
            ("kr_vitals_valid", "bundle", "kr", kr_vit, o_ok),
            ("kr_vitals_non_loinc", "bundle", "kr", kr_vit, o_non_loinc),
            ("kr_vitals_missing_effdt", "bundle", "kr", kr_vit, o_no_effdt),
            ("kr_vitals_bad_base_status", "bundle", "kr", kr_vit, o_bad_status),
            ("us_patient_valid", "bundle", "us", us_pat, p_kr_ok),
            ("us_patient_missing_id_val", "bundle", "us", us_pat, p_us_missing_val),
            ("us_vitals_valid", "bundle", "us", us_vit, o_us_ok),
            ("us_vitals_non_vital_loinc", "bundle", "us", us_vit, o_us_bad_loinc),
            ("corpus_patient_prim_ext", "bundle", "kr", kr_pat, prim_ext_text),
            ("corpus_patient_modext", "bundle", "kr", kr_pat, modext_text),
            ("neg_missing_profile", "bundle", "kr", "https://salus.example/StructureDefinition/missing", p_kr_ok),
            ("neg_unknown_valueset", "sd", unknown_vs_sd, "", p_kr_ok),
            ("neg_malformed_sd", "sd", "{not-json", "", p_kr_ok),
        ]

        expected_map = {}
        sal_calls = []
        def sal_str(s: str) -> str:
            return json.dumps(s, ensure_ascii=False)

        for label, kind, target, prof_url, res_text in scenarios:
            if kind == "bundle":
                bobj = kr_bundle_obj if target == "kr" else us_bundle_obj
                bvar = "kr_b" if target == "kr" else "us_b"
                expected_map[label] = oracle_bundle(res_text, bobj, prof_url)
                sal_calls.append(
                    f'    let r_{label} = fhir::validate_against_profile_bundle({sal_str(res_text)}, {bvar}, {sal_str(prof_url)});\n'
                    f'    show("{label}", &r_{label});'
                )
            else:
                try:
                    sd_obj = json.loads(target)
                except Exception:
                    expected_map[label] = ("PROFILE_INVALID", "SKIPPED", "ERR_IG_PROFILE_SCHEMA")
                else:
                    expected_map[label] = oracle_sd(res_text, sd_obj)
                sal_calls.append(
                    f'    let r_{label} = fhir::validate_against_structure_definition({sal_str(res_text)}, {sal_str(target)});\n'
                    f'    show("{label}", &r_{label});'
                )

        driver = (
            "module ig_bundle_acceptance;\n"
            "import salus.fhir;\n"
            "import salus.fs;\n\n"
            "fn show(label: str, r: &fhir::FhirIgReport) {\n"
            "    io::println(f\"IG|{label}|{r.outcome_class}|{r.base_status}|{r.profile_status}|{r.detail}\");\n"
            "}\n\n"
            "fn main() {\n"
            f'    let kr_b = fs::try_read_text({sal_str(str(KRCORE_BUNDLE.relative_to(ROOT)))}, 1048576).unwrap_or("");\n'
            f'    let us_b = fs::try_read_text({sal_str(str(USCORE_BUNDLE.relative_to(ROOT)))}, 1048576).unwrap_or("");\n'
            + "\n".join(sal_calls) + "\n"
            "}\n"
        )

        with tempfile.TemporaryDirectory() as tmp:
            drv = Path(tmp) / "ig_bundle_acceptance.sal"
            exe = Path(tmp) / "ig_bundle_acceptance"
            drv.write_text(driver, encoding="utf-8")

            ast_res = self._run_salus("run", str(drv))
            self.assertEqual(ast_res.returncode, 0, ast_res.stderr)

            mir_res = self._run_salus("run", "--engine", "mir", str(drv))
            self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
            self.assertEqual(mir_res.stdout, ast_res.stdout)

            build_res = self._run_salus("build", "-o", str(exe), str(drv))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

            lines = ast_res.stdout.splitlines()
            self.assertEqual(len(lines), len(scenarios))
            for line in lines:
                tag, label, oc, base_s, prof_s, detail = line.split("|", 5)
                self.assertEqual(tag, "IG")
                self.assertEqual((oc, base_s, prof_s), expected_map[label], msg=f"{label}: {line}")
                self.assertNotIn("SECRET-PAT-ID", detail)
                self.assertNotIn("SECRET-MRN", detail)
                self.assertNotIn("900101-1234567", detail)

    def test_unsupported_base_resource_and_patient_phi_three_engines(self):
        unsupported_res = json.dumps({
            "resourceType": "MedicationRequest",
            "id": "medrx-1",
            "status": "active",
            "intent": "order",
        })
        unsupported_sd = json.dumps({
            "resourceType": "StructureDefinition",
            "url": "http://example.org/StructureDefinition/test-medrx",
            "type": "MedicationRequest",
            "status": "active",
            "differential": {
                "element": [
                    {
                        "id": "MedicationRequest.status",
                        "path": "MedicationRequest.status",
                        "min": 1,
                        "max": "1",
                    }
                ]
            },
        })
        phi_pat = json.dumps({
            "resourceType": "Patient",
            "id": "pat-phi-1",
            "gender": "female",
            "birthDate": "1990-05-12",
            "name": [{"use": "official", "family": "Kim", "given": ["Min", "Ho"]}],
        })
        minimal_pat = json.dumps({
            "resourceType": "Patient",
            "id": "pat-phi-2",
            "birthDate": "1991",
            "name": [],
        })
        bad_modext = json.dumps({
            "resourceType": "Patient",
            "id": "pat-phi-3",
            "birthDate": "1991",
            "modifierExtension": [{"url": "http://example.org/ext"}],
        })
        bad_date = json.dumps({
            "resourceType": "Patient",
            "id": "pat-phi-4",
            "birthDate": "not-a-date",
        })

        def sal_lit(text: str) -> str:
            return text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")

        driver = (
            "module fhir_base_and_phi;\n"
            "import salus.fhir;\n\n"
            "fn main() {\n"
            f'    let rep = fhir::validate_against_structure_definition("{sal_lit(unsupported_res)}", "{sal_lit(unsupported_sd)}");\n'
            '    io::println(f"{rep.outcome_class}|{rep.base_status}");\n'
            f'    match fhir::parse_patient_phi("{sal_lit(phi_pat)}") {{\n'
            "        Ok(p) => {\n"
            '            let fam = match p.family { Some(x) => x.reveal("fhir-phi-test"), None => "NONE" };\n'
            '            let giv = match p.given { Some(x) => x.reveal("fhir-phi-test"), None => "NONE" };\n'
            '            let bd = match p.birth_date { Some(x) => x.reveal("fhir-phi-test"), None => "NONE" };\n'
            '            let gd = p.gender.unwrap_or("NONE");\n'
            '            let pid = p.id.reveal("fhir-phi-test");\n'
            '            io::println(f"PHI|{pid}|{fam}|{giv}|{bd}|{gd}");\n'
            "        },\n"
            '        Err(e) => io::println(f"ERR|{e.code}"),\n'
            "    }\n"
            f'    match fhir::parse_patient_phi("{sal_lit(minimal_pat)}") {{\n'
            "        Ok(p2) => {\n"
            '            let pid2 = p2.id.reveal("fhir-phi-test");\n'
            '            io::println(f"MIN|{pid2}|{p2.family.is_none()}|{p2.given.is_none()}|{p2.gender.is_none()}");\n'
            "        },\n"
            '        Err(e) => io::println(f"ERR|{e.code}"),\n'
            "    }\n"
            f'    io::println(fhir::parse_patient_phi("{sal_lit(bad_modext)}").is_err());\n'
            f'    io::println(fhir::parse_patient_phi("{sal_lit(bad_date)}").is_err());\n'
            "}\n"
        )
        expected = (
            "BASE_FAIL|ERR_BASE_UNSUPPORTED_RESOURCE_TYPE\n"
            "PHI|pat-phi-1|Kim|Min Ho|1990-05-12|female\n"
            "MIN|pat-phi-2|true|true|true\n"
            "true\n"
            "true\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            drv = Path(tmp) / "fhir_base_and_phi.sal"
            exe = Path(tmp) / "fhir_base_and_phi"
            drv.write_text(driver, encoding="utf-8")

            ast_res = self._run_salus("run", str(drv))
            self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
            self.assertEqual(ast_res.stdout, expected)

            mir_res = self._run_salus("run", "--engine", "mir", str(drv))
            self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
            self.assertEqual(mir_res.stdout, expected)

            build_res = self._run_salus("build", "-o", str(exe), str(drv))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, expected)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
