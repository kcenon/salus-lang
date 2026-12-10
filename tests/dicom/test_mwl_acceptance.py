"""Issue #97 DICOM Modality Worklist (MWL) independent oracle and 3-engine acceptance tests.

Runs examples/dicom_mwl/main.sal across AST, MIR, and LLVM native engines and
cross-checks every query and patient-reconciliation outcome against an independent
Python reference oracle.
"""
from dataclasses import dataclass
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENTRY = ROOT / "examples/dicom_mwl/main.sal"
PROJECT = ROOT / "examples/dicom_mwl/dicom_mwl.salproj"


@dataclass(frozen=True)
class OracleEntry:
    sps_id: str
    accession_no: str
    modality: str
    station_aet: str
    start_date: int
    patient_id: str
    patient_name: str
    birth_date: int
    study_uid: str
    charset: str


@dataclass(frozen=True)
class OracleQuery:
    modality: str = ""
    station_aet: str = ""
    date_from: int = 0
    date_to: int = 0
    accession_no: str = ""
    patient_id: str = ""
    patient_name_prefix: str = ""
    charset: str = "ISO_IR 192"


ALLOWED_CHARSETS = {"", "ISO_IR 6", "ISO_IR 192", "ISO 2022 IR 149", "\\ISO 2022 IR 149"}


def oracle_validate_query(q: OracleQuery):
    if q.charset not in ALLOWED_CHARSETS:
        return "ERR_UNSUPPORTED_CHARSET"
    if "*" in (q.patient_name_prefix, q.patient_id, q.accession_no):
        return "ERR_UNBOUNDED_WILDCARD"
    if q.date_from > 0 and q.date_to > 0 and q.date_from > q.date_to:
        return "ERR_INVALID_DATE_RANGE"
    if not any([
        q.modality, q.station_aet, q.date_from, q.date_to,
        q.accession_no, q.patient_id, q.patient_name_prefix,
    ]):
        return "ERR_EMPTY_QUERY_SCOPE"
    return None


def oracle_matches(q: OracleQuery, e: OracleEntry) -> bool:
    if q.modality and q.modality != e.modality:
        return False
    if q.station_aet and q.station_aet != e.station_aet:
        return False
    if q.date_from > 0 and e.start_date < q.date_from:
        return False
    if q.date_to > 0 and e.start_date > q.date_to:
        return False
    if q.accession_no and q.accession_no != e.accession_no:
        return False
    if q.patient_id and q.patient_id != e.patient_id:
        return False
    if q.patient_name_prefix and not e.patient_name.startswith(q.patient_name_prefix):
        return False
    return True


def oracle_reconcile(expected: OracleEntry, acquired: dict, matched_count: int) -> str:
    if not acquired["accession_no"]:
        return "QUARANTINED_MISSING_ACCESSION"
    if matched_count > 1:
        return "QUARANTINED_DUPLICATE_ORDER"
    if expected.patient_name == acquired["patient_name"] and (
        expected.birth_date != acquired["birth_date"]
        or expected.patient_id != acquired["patient_id"]
    ):
        return "REJECTED_HOMONYM_MISMATCH"
    if (
        expected.patient_id != acquired["patient_id"]
        or expected.birth_date != acquired["birth_date"]
    ):
        return "REJECTED_PATIENT_ID_MISMATCH"
    if expected.modality != acquired["modality"]:
        return "REJECTED_MODALITY_MISMATCH"
    return "VERIFIED"


def expected_oracle_lines():
    entries = [
        OracleEntry(
            "SPS-1001", "ACC-2026-001", "CT", "CT_SCANNER_01", 20261211,
            "P-9001", "KIM^MINJUN=김^민준", 19840512, "2.25.97001.1", "ISO_IR 192",
        ),
        OracleEntry(
            "SPS-1002", "ACC-2026-002", "CT", "CT_SCANNER_01", 20261212,
            "P-9002", "KIM^MINJUN=김^민준", 19950820, "2.25.97001.2", "ISO_IR 192",
        ),
        OracleEntry(
            "SPS-1003", "ACC-2026-003", "MR", "MR_SCANNER_02", 20261211,
            "P-9003", "PARK^JIYUN=박^지윤", 19651102, "2.25.97001.3", "ISO 2022 IR 149",
        ),
        OracleEntry(
            "SPS-1004", "ACC-2026-004", "CR", "CR_ER_01", 20261215,
            "P-9004", "CHOI^DOYUN=최^도윤", 20010209, "2.25.97001.4", "ISO_IR 192",
        ),
    ]
    queries = [
        ("ct_range", OracleQuery(
            modality="CT", station_aet="CT_SCANNER_01",
            date_from=20261211, date_to=20261212, charset="ISO_IR 192",
        )),
        ("mr_korean_prefix", OracleQuery(
            modality="MR", date_from=20261211, date_to=20261211,
            patient_name_prefix="PARK^", charset="ISO 2022 IR 149",
        )),
        ("exact_accession", OracleQuery(
            accession_no="ACC-2026-004", charset="ISO_IR 192",
        )),
        ("wildcard_guard", OracleQuery(
            modality="CT", patient_id="*", charset="ISO_IR 192",
        )),
        ("unsupported_charset", OracleQuery(
            modality="CT", date_from=20261211, date_to=20261211, charset="ISO_IR 100",
        )),
        ("inverted_dates", OracleQuery(
            modality="CT", date_from=20261215, date_to=20261211, charset="ISO_IR 192",
        )),
    ]
    lines = ["MWL SOP=1.2.840.10008.5.1.4.31"]
    for label, q in queries:
        err = oracle_validate_query(q)
        if err is None:
            matched = sum(1 for e in entries if oracle_matches(q, e))
            lines.append(f"QUERY {label}: OK matches={matched}")
        else:
            lines.append(f"QUERY {label}: REJECTED code={err}")

    reconcile_cases = [
        ("exact_match", entries[0], {
            "accession_no": "ACC-2026-001", "modality": "CT",
            "patient_id": "P-9001", "patient_name": "KIM^MINJUN=김^민준", "birth_date": 19840512,
        }, 1),
        ("homonym_dob", entries[0], {
            "accession_no": "ACC-2026-001", "modality": "CT",
            "patient_id": "P-9002", "patient_name": "KIM^MINJUN=김^민준", "birth_date": 19950820,
        }, 1),
        ("missing_accession", entries[2], {
            "accession_no": "", "modality": "MR",
            "patient_id": "P-9003", "patient_name": "PARK^JIYUN=박^지윤", "birth_date": 19651102,
        }, 1),
        ("duplicate_order", entries[2], {
            "accession_no": "ACC-2026-003", "modality": "MR",
            "patient_id": "P-9003", "patient_name": "PARK^JIYUN=박^지윤", "birth_date": 19651102,
        }, 2),
        ("modality_mismatch", entries[3], {
            "accession_no": "ACC-2026-004", "modality": "CT",
            "patient_id": "P-9004", "patient_name": "CHOI^DOYUN=최^도윤", "birth_date": 20010209,
        }, 1),
        ("patient_id_mismatch", entries[3], {
            "accession_no": "ACC-2026-004", "modality": "CR",
            "patient_id": "P-9999", "patient_name": "OTHER^PATIENT", "birth_date": 19900101,
        }, 1),
    ]
    for label, entry, acq, count in reconcile_cases:
        decision = oracle_reconcile(entry, acq, count)
        lines.append(f"RECONCILE {label}: {decision} sps={entry.sps_id}")
    return lines


class DicomMwlAcceptanceTest(unittest.TestCase):
    def _run_salus(self, *args):
        return subprocess.run(
            [str(BINARY), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def _stdout_non_audit_lines(self, stdout: str):
        return [
            line for line in stdout.splitlines()
            if not line.startswith("audit:")
        ]

    def test_three_engines_match_independent_oracle(self):
        expected = expected_oracle_lines()

        ast_res = self._run_salus("run", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
        self.assertEqual(self._stdout_non_audit_lines(ast_res.stdout), expected)

        mir_res = self._run_salus("run", "--engine", "mir", str(ENTRY.relative_to(ROOT)))
        self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
        self.assertEqual(mir_res.stdout, ast_res.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "dicom_mwl"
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
        self.assertIn("5 passed, 0 failed, 0 errors", test_res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
