"""Issue #99 DICOM MPPS independent oracle and 3-engine acceptance tests.

Runs examples/dicom_mpps/main.sal across AST, MIR, and LLVM native engines and
cross-checks N-CREATE / N-SET state transitions, duplicate N-CREATE (0x0111),
out-of-order N-SET (0x0112), terminal state immutability (0x0110), and
completion/discontinuation gates against an independent Python reference oracle.

Verification scope: pure-Salus in-memory state machine and transition logic with
zero DIMSE network/socket or filesystem wire I/O (see spec/clinical-stdlib-boundaries.md).
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/dicom_mpps/main.sal"
PROJECT = ROOT / "examples/dicom_mpps/dicom_mpps.salproj"


@dataclass
class OracleMpps:
    uid: str
    status: str = "NONE"
    start_tick: int = 0
    end_tick: int = 0
    series: int = 0
    discontinue_reason: str = ""


def oracle_n_create(inst: OracleMpps, uid: str, study: str, acc: str, sps: str, mod: str, start_tick: int):
    if inst.status != "NONE" and inst.uid == uid:
        return ("0x0111", "DUP_CREATE_REJECTED", inst.status, False)
    if not all([uid, study, acc, sps, mod]):
        return ("0x0120", "MISSING_REQUIRED_ATTR", inst.status, False)
    if start_tick <= 0:
        return ("0x0106", "INVALID_START_TIME", inst.status, False)
    return ("0x0000", "CREATED_IN_PROGRESS", "IN_PROGRESS", True)


def oracle_n_set(inst: OracleMpps, uid: str, target: str, end_tick: int, series: int, reason: str):
    if inst.status == "NONE" or inst.uid != uid:
        return ("0x0112", "OUT_OF_ORDER_NO_SUCH_OBJECT", inst.status, False)
    if inst.status in ("COMPLETED", "DISCONTINUED"):
        return ("0x0110", "TERMINAL_IMMUTABLE", inst.status, False)
    if target == "IN_PROGRESS":
        if series < inst.series:
            return ("0x0106", "SERIES_COUNT_REGRESSION", inst.status, False)
        return ("0x0000", "UPDATED_IN_PROGRESS", "IN_PROGRESS", True)
    if target == "COMPLETED":
        if series < 1:
            return ("0x0106", "COMPLETE_REQUIRES_SERIES", inst.status, False)
        if end_tick < inst.start_tick:
            return ("0x0106", "END_BEFORE_START", inst.status, False)
        return ("0x0000", "TRANSITION_COMPLETED", "COMPLETED", True)
    if target == "DISCONTINUED":
        if not reason:
            return ("0x0120", "DISCONTINUE_REQUIRES_REASON", inst.status, False)
        if end_tick < inst.start_tick:
            return ("0x0106", "END_BEFORE_START", inst.status, False)
        return ("0x0000", "TRANSITION_DISCONTINUED", "DISCONTINUED", True)
    return ("0x0106", "INVALID_TARGET_STATUS", inst.status, False)


def fmt_line(label: str, uid: str, res):
    dicom_status, code, nxt, accepted = res
    verdict = "ACCEPT" if accepted else "REJECT"
    return f"SCENARIO {label}: uid={uid} dicom={dicom_status} code={code} next={nxt} verdict={verdict} phi=REDACTED"


def expected_oracle_lines():
    lines = ["MPPS SOP=1.2.840.10008.3.1.2.3.3"]
    uid1 = "2.25.99.1001"
    uid2 = "2.25.99.1002"

    inst1 = OracleMpps(uid1)
    r1 = oracle_n_create(inst1, uid1, "2.25.99.5001", "ACC-2026-0099", "SPS-CT-01", "CT", 1000)
    lines.append(fmt_line("create_in_progress", uid1, r1))
    inst1.status, inst1.start_tick = "IN_PROGRESS", 1000

    r2 = oracle_n_create(inst1, uid1, "2.25.99.5001", "ACC-2026-0099", "SPS-CT-01", "CT", 1000)
    lines.append(fmt_line("duplicate_create", uid1, r2))

    r3 = oracle_n_set(inst1, uid1, "IN_PROGRESS", 0, 2, "")
    lines.append(fmt_line("update_in_progress", uid1, r3))
    inst1.series = 2

    r4 = oracle_n_set(inst1, uid1, "COMPLETED", 1200, 0, "")
    lines.append(fmt_line("complete_without_series", uid1, r4))

    r5 = oracle_n_set(inst1, uid1, "COMPLETED", 1250, 2, "")
    lines.append(fmt_line("complete_normal", uid1, r5))
    inst1.status, inst1.end_tick = "COMPLETED", 1250

    r6 = oracle_n_set(inst1, uid1, "DISCONTINUED", 1300, 2, "110500")
    lines.append(fmt_line("mutate_after_completed", uid1, r6))

    inst2 = OracleMpps(uid2)
    r7 = oracle_n_set(inst2, uid2, "COMPLETED", 1400, 1, "")
    lines.append(fmt_line("out_of_order_set", uid2, r7))

    inst2.status, inst2.start_tick = "IN_PROGRESS", 1500
    r8 = oracle_n_set(inst2, uid2, "DISCONTINUED", 1600, 0, "")
    lines.append(fmt_line("discontinue_no_reason", uid2, r8))

    r9 = oracle_n_set(inst2, uid2, "DISCONTINUED", 1620, 0, "110501")
    lines.append(fmt_line("discontinue_normal", uid2, r9))
    return lines


class DicomMppsAcceptanceTest(unittest.TestCase):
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
            exe = Path(tmp) / "dicom_mpps"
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
