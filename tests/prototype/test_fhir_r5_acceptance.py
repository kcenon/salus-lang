"""Issue #90 FHIR R4 vs R5 compatibility oracle and 3-engine acceptance tests.

Runs examples/fhir_r5_compat/main.sal across AST, MIR, and LLVM native engines
and cross-checks explicit fhirVersion negotiation, representative R4 vs R5
breaking resource diffs, R4 acceptance preservation without silent coercion,
and modifierExtension fail-closed rejection against an independent Python oracle.

Verification scope: pure-Salus in-memory JSON/resource compatibility checks with
zero HTTP/TLS wire I/O or external server calls (see spec/clinical-stdlib-boundaries.md).
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/fhir_r5_compat/main.sal"
PROJECT = ROOT / "examples/fhir_r5_compat/fhir_r5_compat.salproj"

KNOWN_VERSIONS = frozenset({"4.0.1", "5.0.0"})


@dataclass(frozen=True)
class OracleEnvelope:
    resource_type: str
    payload_version: str
    endpoint_version: str
    field_shape: str
    has_modifier_extension: bool


def oracle_eval(env: OracleEnvelope):
    if env.has_modifier_extension:
        return (False, "BLOCKED_MODEXT", "ERR_MODEXT_REJECTED")
    if env.payload_version not in KNOWN_VERSIONS or env.endpoint_version not in KNOWN_VERSIONS:
        return (False, "VERSION_REJECTED", "ERR_FHIR_VERSION_UNSUPPORTED")
    if env.payload_version != env.endpoint_version:
        return (False, "VERSION_REJECTED", "ERR_FHIR_VERSION_MISMATCH")
    ver = env.payload_version
    if env.resource_type == "MedicationRequest":
        if ver == "4.0.1" and env.field_shape == "medication_x":
            return (True, "R4_INVARIANT_PRESERVED", "OK")
        if ver == "5.0.0" and env.field_shape == "codeable_reference":
            return (True, "R5_BREAKING_SCHEMA_OK", "OK")
        return (False, "BREAKING_FIELD_MISMATCH", "ERR_MEDREQ_SHAPE_MISMATCH")
    if env.resource_type == "DiagnosticReport":
        if ver == "4.0.1" and env.field_shape == "imagingStudy":
            return (True, "R4_INVARIANT_PRESERVED", "OK")
        if ver == "5.0.0" and env.field_shape == "study":
            return (True, "R5_BREAKING_SCHEMA_OK", "OK")
        return (False, "BREAKING_FIELD_MISMATCH", "ERR_DIAGREPORT_STUDY_MISMATCH")
    if env.resource_type == "Observation":
        if env.field_shape == "triggeredBy" and ver == "4.0.1":
            return (False, "R5_ONLY_FIELD_IN_R4", "ERR_R5_FIELD_IN_R4")
        if env.field_shape == "core_value" or (env.field_shape == "triggeredBy" and ver == "5.0.0"):
            return (True, "OBS_COMPATIBLE", "OK")
        return (False, "UNKNOWN_FIELD_SHAPE", "ERR_UNKNOWN_SHAPE")
    if env.resource_type == "Patient" and env.field_shape == "core_demographics":
        return (True, "COMPATIBLE_R4_R5", "OK")
    return (False, "UNSUPPORTED_RESOURCE", "ERR_UNSUPPORTED_RESOURCE")


def expected_oracle_lines():
    cases = [
        ("medreq_r4_ok", OracleEnvelope("MedicationRequest", "4.0.1", "4.0.1", "medication_x", False)),
        ("medreq_r5_ok", OracleEnvelope("MedicationRequest", "5.0.0", "5.0.0", "codeable_reference", False)),
        ("medreq_cross_version_reject", OracleEnvelope("MedicationRequest", "4.0.1", "5.0.0", "medication_x", False)),
        ("medreq_r5_wrong_shape", OracleEnvelope("MedicationRequest", "5.0.0", "5.0.0", "medication_x", False)),
        ("diagreport_r5_legacy_field", OracleEnvelope("DiagnosticReport", "5.0.0", "5.0.0", "imagingStudy", False)),
        ("obs_r5_field_in_r4", OracleEnvelope("Observation", "4.0.1", "4.0.1", "triggeredBy", False)),
        ("patient_r5_core_compat", OracleEnvelope("Patient", "5.0.0", "5.0.0", "core_demographics", False)),
        ("unknown_version_r4b", OracleEnvelope("Patient", "4.3.0", "4.0.1", "core_demographics", False)),
        ("modext_rejected_r5", OracleEnvelope("Patient", "5.0.0", "5.0.0", "core_demographics", True)),
    ]
    lines = ["FHIR_COMPAT r4=true r5=true"]
    for label, env in cases:
        accepted, impact, diag = oracle_eval(env)
        status = "ACCEPT" if accepted else "REJECT"
        lines.append(
            f"CASE {label}: type={env.resource_type} ver={env.payload_version}->{env.endpoint_version} "
            f"impact={impact} diag={diag} status={status}"
        )
    return lines


class FhirR5CompatAcceptanceTest(unittest.TestCase):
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
            exe = Path(tmp) / "fhir_r5_compat"
            build_res = self._run_salus("build", "-o", str(exe), str(ENTRY.relative_to(ROOT)))
            self.assertEqual(build_res.returncode, 0, build_res.stderr)
            native_res = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(native_res.returncode, 0, native_res.stderr)
            self.assertEqual(native_res.stdout, ast_res.stdout)

    def test_salproj_verify_and_tests_pass(self):
        verify_res = self._run_salus("verify", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(verify_res.returncode, 0, verify_res.stderr)
        self.assertIn("8 IDs, 0 issues", verify_res.stdout)

        test_res = self._run_salus("test", str(PROJECT.relative_to(ROOT)))
        self.assertEqual(test_res.returncode, 0, test_res.stderr)
        self.assertIn("5 passed, 0 failed, 0 errors", test_res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
