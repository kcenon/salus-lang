"""Issue #94 FHIRPath subset independent oracle and 3-engine acceptance tests.

Runs examples/fhirpath_subset/main.sal across AST, MIR, and LLVM native engines
and cross-checks 3-valued logic, empty-collection propagation, representative
FHIR R4 / KR Core IG invariants, fail-closed unsupported operator diagnostics,
and bounded evaluation depth against an independent Python reference oracle.

Verification scope: pure-Salus in-memory expression evaluation with zero HTTP/TLS
wire I/O or external terminology server calls (see spec/clinical-stdlib-boundaries.md).
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/fhirpath_subset/main.sal"
PROJECT = ROOT / "examples/fhirpath_subset/fhirpath_subset.salproj"

SUPPORTED_OPS = frozenset({
    "exists", "empty", "count", "hasValue",
    "and", "or", "xor", "implies", "eq", "gt", "ge",
})
MAX_DEPTH = 16


@dataclass(frozen=True)
class OracleObs:
    has_value: bool
    value_num: int
    has_data_absent_reason: bool
    component_count: int
    has_subject: bool


def oracle_or(lhs: str, rhs: str) -> str:
    if lhs == "TRUE" or rhs == "TRUE":
        return "TRUE"
    if lhs == "FALSE" and rhs == "FALSE":
        return "FALSE"
    return "EMPTY"


def oracle_implies(lhs: str, rhs: str) -> str:
    if lhs == "FALSE" or rhs == "TRUE":
        return "TRUE"
    if lhs == "TRUE" and rhs == "FALSE":
        return "FALSE"
    return "EMPTY"


def oracle_eval(expr_id: str, op_used: str, depth: int, obs: OracleObs):
    if depth <= 0:
        return ("ERROR", "ERR_FP_INVALID_DEPTH")
    if depth > MAX_DEPTH:
        return ("ERROR", "ERR_FP_DEPTH_LIMIT")
    if op_used not in SUPPORTED_OPS:
        return ("ERROR", "ERR_FP_UNSUPPORTED_OP")
    if expr_id == "obs-6":
        dar_empty = "TRUE" if not obs.has_data_absent_reason else "FALSE"
        val_empty = "TRUE" if not obs.has_value else "FALSE"
        return (oracle_or(dar_empty, val_empty), "OK")
    if expr_id == "obs-7":
        val_empty = "TRUE" if not obs.has_value else "FALSE"
        comp_empty = "TRUE" if obs.component_count == 0 else "FALSE"
        return (oracle_or(val_empty, comp_empty), "OK")
    if expr_id == "kr-bp-2comp":
        return ("TRUE" if obs.component_count >= 2 else "FALSE", "OK")
    if expr_id == "vital-positive":
        lhs = "TRUE" if obs.has_value else "FALSE"
        rhs = "EMPTY" if not obs.has_value else ("TRUE" if obs.value_num > 0 else "FALSE")
        return (oracle_implies(lhs, rhs), "OK")
    if expr_id == "empty-cmp-gt":
        val = "EMPTY" if not obs.has_value else ("TRUE" if obs.value_num > 0 else "FALSE")
        return (val, "OK")
    return ("ERROR", "ERR_FP_UNKNOWN_EXPR")


def expected_oracle_lines():
    normal_obs = OracleObs(True, 120, False, 0, True)
    conflict_obs = OracleObs(True, 80, True, 2, True)
    empty_obs = OracleObs(False, 0, True, 2, True)

    cases = [
        ("obs6_pass", "obs-6", "or", 3, normal_obs),
        ("obs6_conflict", "obs-6", "or", 3, conflict_obs),
        ("obs7_conflict", "obs-7", "or", 3, conflict_obs),
        ("kr_bp_pass", "kr-bp-2comp", "ge", 2, empty_obs),
        ("implies_false_empty", "vital-positive", "implies", 4, empty_obs),
        ("empty_propagation", "empty-cmp-gt", "gt", 2, empty_obs),
        ("unsupported_resolve", "obs-6", "resolve", 3, normal_obs),
        ("unsupported_memberOf", "obs-6", "memberOf", 3, normal_obs),
        ("unsupported_matches", "obs-6", "matches", 3, normal_obs),
        ("depth_limit_exceeded", "obs-6", "or", 20, normal_obs),
    ]
    lines = [f"FHIRPATH_SUBSET max_depth={MAX_DEPTH}"]
    for label, expr_id, op_used, depth, obs in cases:
        val, diag = oracle_eval(expr_id, op_used, depth, obs)
        lines.append(f"CASE {label}: expr={expr_id} value={val} diag={diag}")
    return lines


class FhirpathSubsetAcceptanceTest(unittest.TestCase):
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
            exe = Path(tmp) / "fhirpath_subset"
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
        self.assertIn("4 passed, 0 failed, 0 errors", test_res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
