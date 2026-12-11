"""Issue #102 DICOM Storage Commitment independent oracle and 3-engine acceptance tests.

Runs examples/dicom_stgcmt/main.sal across AST, MIR, and LLVM native engines and
cross-checks per-instance fsync durability, partial failures, delayed responses,
expiration, restart recovery, and duplicate report idempotency against an
independent Python reference oracle.
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/dicom_stgcmt/main.sal"
PROJECT = ROOT / "examples/dicom_stgcmt/dicom_stgcmt.salproj"


@dataclass(frozen=True)
class OracleInstance:
    uid: str
    supported: bool
    present: bool
    fsynced: bool
    checksum_ok: bool


@dataclass(frozen=True)
class OracleJournal:
    tx_uid: str
    created_tick: int
    max_delay_ticks: int
    already_resolved: bool
    restarted_before_reply: bool


def oracle_eval_instance(inst: OracleInstance) -> str:
    if not inst.supported:
        return "FAIL_0122_UNSUPPORTED_CLASS"
    if not inst.present:
        return "FAIL_0112_NO_SUCH_OBJECT"
    if not (inst.fsynced and inst.checksum_ok):
        return "FAIL_0110_PROCESSING_FAILURE"
    return "COMMITTED"


def oracle_build_report(tx_uid: str, instances):
    statuses = [oracle_eval_instance(i) for i in instances]
    committed = sum(1 for s in statuses if s == "COMMITTED")
    failed = len(statuses) - committed
    event_type = 1 if failed == 0 else 2
    return {
        "tx_uid": tx_uid,
        "event_type": event_type,
        "committed": committed,
        "failed": failed,
        "statuses": statuses,
    }


def oracle_reconcile(journal: OracleJournal, report: dict, reply_tick: int):
    if journal.already_resolved:
        return ("DUPLICATE_IGNORED", report["event_type"], report["committed"], report["failed"], False)
    elapsed = reply_tick - journal.created_tick
    if elapsed > journal.max_delay_ticks and not journal.restarted_before_reply:
        return ("EXPIRED_RETRY_NEEDED", 2, 0, 3, False)
    all_committed = (
        journal.tx_uid == report["tx_uid"]
        and report["event_type"] == 1
        and report["failed"] == 0
    )
    if journal.restarted_before_reply:
        return ("RECOVERED_AFTER_BOOT", report["event_type"], report["committed"], report["failed"], all_committed)
    if not all_committed:
        return ("PARTIAL_RESOLVED", report["event_type"], report["committed"], report["failed"], False)
    return ("DELAYED_RESOLVED", report["event_type"], report["committed"], report["failed"], True)


def expected_oracle_lines():
    d1 = OracleInstance("2.25.102.1", True, True, True, True)
    d2 = OracleInstance("2.25.102.2", True, True, True, True)
    d3 = OracleInstance("2.25.102.3", True, True, True, True)
    unflushed_2 = OracleInstance("2.25.102.2", True, True, False, True)
    missing_3 = OracleInstance("2.25.102.3", True, False, False, False)

    rep_full = oracle_build_report("2.25.901.1", [d1, d2, d3])
    rep_partial = oracle_build_report("2.25.902.1", [d1, unflushed_2, missing_3])

    lines = ["STGCMT SOP=1.2.840.10008.1.20.1 INST=1.2.840.10008.1.20.1.1"]

    def fmt_line(label, res):
        phase, ev, c, f, allow = res
        return f"SCENARIO {label}: phase={phase} event={ev} committed={c} failed={f} delete={'ALLOW_ALL' if allow else 'HOLD'}"

    lines.append(fmt_line(
        "delayed_full_commit",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, False), rep_full, 240),
    ))
    lines.append(fmt_line(
        "partial_failure",
        oracle_reconcile(OracleJournal("2.25.902.1", 100, 300, False, False), rep_partial, 120),
    ))
    gates = [s == "COMMITTED" for s in rep_partial["statuses"]]
    lines.append(
        f"PARTIAL_DELETE_GATE: i1={str(gates[0]).lower()} i2={str(gates[1]).lower()} i3={str(gates[2]).lower()}"
    )
    lines.append(fmt_line(
        "expired_delay",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, False), rep_full, 450),
    ))
    lines.append(fmt_line(
        "restart_full_recovery",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, False, True), rep_full, 520),
    ))
    lines.append(fmt_line(
        "restart_partial_recovery",
        oracle_reconcile(OracleJournal("2.25.902.1", 100, 300, False, True), rep_partial, 530),
    ))
    lines.append(fmt_line(
        "duplicate_reply",
        oracle_reconcile(OracleJournal("2.25.901.1", 100, 300, True, False), rep_full, 600),
    ))
    return lines


class DicomStgcmtAcceptanceTest(unittest.TestCase):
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
            exe = Path(tmp) / "dicom_stgcmt"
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
