#!/usr/bin/env python3
"""Bidirectional verification of CL-*/evidence.json, CI workflows, and claim ledgers.

Checks that:
1. Every Evidenced or CI-backed Tested claim in spec/claims.md and spec/claims.ko.md
   has a valid tests/claims/CL-NN/evidence.json (and vice versa), with matching
   status classifications and CI workflow lists.
2. Sampling-only universal claims (spec/claims.md:14) cannot exceed 'tested' without
   an explicit soundness_argument.
3. Every evidence.json entry only references test targets under tests/ (never
   production tools or non-test files).
4. Every workflow listed in ci_workflows executes at least one listed
   verification_test, and every verification_test is executed by at least one
   listed ci_workflow (excluding trigger-only `paths:` filters and comments).
"""

from __future__ import annotations

import datetime
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import verify  # noqa: E402

DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
CLAIM_DIR_RE = re.compile(r"^CL-\d{2,}$")
CLAIM_TEST_DIR_RE = re.compile(r"^tests/claims/CL-\d{2,}$")
CI_LIST_RE = re.compile(r"CI:\s*`([^`]+)`")
FENCE_RE = re.compile(r"^\s{0,3}(`{3,}|~{3,})")
ALLOWED_STATUSES = frozenset({"evidenced", "tested"})
SAMPLING_CEILING_CLAIMS = frozenset({"CL-02", "CL-05", "CL-07"})


def _split_row(line: str) -> list[str]:
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|") and not s.endswith("\\|"):
        s = s[:-1]
    cells: list[str] = []
    buf: list[str] = []
    i = 0
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s):
            buf.append("|" if s[i + 1] == "|" else s[i : i + 2])
            i += 2
        elif ch == "|":
            cells.append("".join(buf).strip())
            buf = []
            i += 1
        else:
            buf.append(ch)
            i += 1
    cells.append("".join(buf).strip())
    return cells


def parse_ledger_evidence_rows(
    ledger_path: Path, evidenced_prefix: str, tested_prefix: str
) -> tuple[dict[str, tuple[str, list[str]]], list[str]]:
    """Return ({claim_id: (status, [ci_workflows...])}, errors) for Evidenced/Tested rows."""
    if not ledger_path.is_file():
        return {}, [f"missing claim ledger: {ledger_path}"]

    found: dict[str, tuple[str, list[str]]] = {}
    errors: list[str] = []
    fence: str | None = None
    in_table = False

    for lineno, raw in enumerate(ledger_path.read_text(encoding="utf-8").splitlines(), start=1):
        fm = FENCE_RE.match(raw)
        if fence:
            if fm and raw.strip().startswith(fence[0]) and set(raw.strip()) == {fence[0]}:
                fence = None
            continue
        if fm:
            fence = fm.group(1)
            continue

        stripped = raw.strip()
        if not stripped.startswith("|"):
            in_table = False
            continue
        cells = _split_row(stripped)
        if not in_table:
            if cells and cells[0] == "ID" and len(cells) >= 8:
                in_table = True
            continue
        if all(re.fullmatch(r":?-+:?", c or "") for c in cells):
            continue
        if len(cells) < 8:
            continue
        cid = cells[0]
        if not CLAIM_DIR_RE.match(cid):
            continue
        status_cell = cells[6]
        row_status: str | None = None
        if status_cell.startswith(evidenced_prefix):
            row_status = "evidenced"
        elif status_cell.startswith(tested_prefix):
            row_status = "tested"
        if row_status is not None:
            if cid in found:
                errors.append(f"{ledger_path.name}:{lineno}: duplicate {row_status} row for {cid}")
                continue
            m = CI_LIST_RE.search(status_cell)
            if not m:
                errors.append(f"{ledger_path.name}:{lineno}: {cid} missing CI workflow list in Status column")
                found[cid] = (row_status, [])
            else:
                found[cid] = (row_status, [w.strip() for w in m.group(1).split(",") if w.strip()])
    return found, errors


def _strip_workflow_non_exec(raw: str) -> str:
    """Strip `on.*.paths:` filter blocks and YAML comments, joining shell continuations."""
    out: list[str] = []
    in_paths_indent: int | None = None
    for line in raw.splitlines():
        stripped = line.lstrip()
        indent = len(line) - len(stripped)
        if in_paths_indent is not None:
            if not stripped or stripped.startswith("#"):
                continue
            if indent > in_paths_indent and stripped.startswith("-"):
                continue
            in_paths_indent = None
        if re.match(r"^\s*paths\s*:\s*$", line):
            in_paths_indent = indent
            continue
        no_comment = re.sub(r"(?:^|\s)#.*$", "", line)
        out.append(no_comment)
    return re.sub(r"\\\r?\n\s*", " ", "\n".join(out))


def _workflow_runs_target(wf_name: str, target: str, py_covered: dict[str, set[str]], wf_bodies: dict[str, str]) -> bool:
    if CLAIM_TEST_DIR_RE.match(target):
        return "tests/claims/test_claims.py" in py_covered.get(wf_name, set())
    if target.endswith(".py"):
        return target in py_covered.get(wf_name, set())
    body = wf_bodies.get(wf_name, "")
    pat = rf"(?<![A-Za-z0-9_./-]){re.escape(target)}(?![A-Za-z0-9_./-])"
    return re.search(pat, body) is not None


def _is_nonempty_unique_str_list(val: object) -> bool:
    return (
        isinstance(val, list)
        and len(val) > 0
        and all(isinstance(item, str) and item.strip() == item and bool(item) for item in val)
        and len(set(val)) == len(val)
    )


def validate_claims_evidence(root: Path) -> list[str]:
    """Validate all evidence.json files against workflows and English/Korean ledgers."""
    errors: list[str] = []
    claims_dir = root / "tests/claims"
    if not claims_dir.is_dir():
        return [f"missing claims directory: {claims_dir}"]

    ev_files = sorted(claims_dir.glob("CL-*/evidence.json"))
    if not ev_files:
        return [f"no evidence.json files found under {claims_dir}"]

    wf_dir = root / ".github/workflows"
    py_covered = verify.workflow_covered_suites(root)
    wf_bodies: dict[str, str] = {}
    if wf_dir.is_dir():
        for wf_path in sorted(wf_dir.glob("*.yml")):
            wf_bodies[wf_path.name] = _strip_workflow_non_exec(wf_path.read_text(encoding="utf-8"))

    evidence_by_id: dict[str, dict] = {}
    for ev_path in ev_files:
        cid = ev_path.parent.name
        if not CLAIM_DIR_RE.match(cid):
            errors.append(f"{ev_path}: unexpected directory name {cid!r}")
            continue
        try:
            data = json.loads(ev_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            errors.append(f"{ev_path}: invalid JSON: {exc}")
            continue
        if not isinstance(data, dict):
            errors.append(f"{ev_path}: top-level JSON value must be an object")
            continue

        if data.get("schema") != "salus.claim.evidence.v1":
            errors.append(f"{cid}: invalid schema {data.get('schema')!r}")
        if data.get("claim_id") != cid:
            errors.append(f"{cid}: claim_id {data.get('claim_id')!r} != {cid!r}")
        status_val = data.get("status")
        if status_val not in ALLOWED_STATUSES:
            errors.append(f"{cid}: status must be in {sorted(ALLOWED_STATUSES)}, got {status_val!r}")
        if cid in SAMPLING_CEILING_CLAIMS and status_val == "evidenced":
            soundness = data.get("soundness_argument")
            if not isinstance(soundness, str) or not soundness.strip():
                errors.append(
                    f"{cid}: sampling-only universal claim cannot exceed 'tested' "
                    "without 'soundness_argument' (spec/claims.md:14)"
                )
        for req_str in ("scope", "approved_by"):
            v = data.get(req_str)
            if not isinstance(v, str) or not v.strip():
                errors.append(f"{cid}: missing or empty '{req_str}'")
        vdate = data.get("verified_at")
        if not isinstance(vdate, str) or not DATE_RE.match(vdate):
            errors.append(f"{cid}: verified_at must be YYYY-MM-DD, got {vdate!r}")
        else:
            try:
                datetime.date.fromisoformat(vdate)
            except ValueError as exc:
                errors.append(f"{cid}: invalid verified_at date {vdate!r}: {exc}")

        wfs = data.get("ci_workflows")
        tests = data.get("verification_tests")
        if not _is_nonempty_unique_str_list(wfs):
            errors.append(f"{cid}: ci_workflows must be a non-empty list of unique strings")
            wfs = []
        if not _is_nonempty_unique_str_list(tests):
            errors.append(f"{cid}: verification_tests must be a non-empty list of unique strings")
            tests = []

        valid_wfs: list[str] = []
        for wf in wfs:
            if not wf.endswith(".yml") or "/" in wf or not (wf_dir / wf).is_file():
                errors.append(f"{cid}: ci_workflow not found: .github/workflows/{wf}")
            else:
                valid_wfs.append(wf)

        valid_tests: list[str] = []
        for target in tests:
            if not target.startswith("tests/"):
                errors.append(f"{cid}: verification_test must live under tests/, got {target!r}")
                continue
            full_target = root / target
            if not full_target.exists():
                errors.append(f"{cid}: verification_test does not exist: {target}")
                continue
            valid_tests.append(target)

        # Bidirectional execution checks between ci_workflows and verification_tests.
        for wf in valid_wfs:
            if valid_tests and not any(_workflow_runs_target(wf, t, py_covered, wf_bodies) for t in valid_tests):
                errors.append(
                    f"{cid}: workflow {wf} does not execute any listed verification_test ({valid_tests})"
                )
        for target in valid_tests:
            if valid_wfs and not any(_workflow_runs_target(wf, target, py_covered, wf_bodies) for wf in valid_wfs):
                errors.append(
                    f"{cid}: verification_test {target} is not executed by any listed ci_workflow ({valid_wfs})"
                )

        evidence_by_id[cid] = data

    en_rows, en_errs = parse_ledger_evidence_rows(root / "spec/claims.md", "Evidenced", "Tested")
    ko_rows, ko_errs = parse_ledger_evidence_rows(root / "spec/claims.ko.md", "증거 확보", "시험함")
    errors.extend(en_errs)
    errors.extend(ko_errs)

    if set(en_rows) != set(evidence_by_id):
        errors.append(
            f"spec/claims.md Evidenced/Tested set mismatch: only_in_md={sorted(set(en_rows) - set(evidence_by_id))}, "
            f"only_in_json={sorted(set(evidence_by_id) - set(en_rows))}"
        )
    if set(ko_rows) != set(evidence_by_id):
        errors.append(
            f"spec/claims.ko.md Evidenced/Tested set mismatch: only_in_ko={sorted(set(ko_rows) - set(evidence_by_id))}, "
            f"only_in_json={sorted(set(evidence_by_id) - set(ko_rows))}"
        )

    for cid, data in sorted(evidence_by_id.items()):
        json_wfs = data.get("ci_workflows")
        json_status = data.get("status")
        if not isinstance(json_wfs, list):
            continue
        if cid in en_rows:
            en_status, en_wfs = en_rows[cid]
            if en_status != json_status:
                errors.append(f"{cid}: spec/claims.md status {en_status!r} != evidence.json {json_status!r}")
            if en_wfs != json_wfs:
                errors.append(f"{cid}: spec/claims.md CI list {en_wfs} != evidence.json {json_wfs}")
        if cid in ko_rows:
            ko_status, ko_wfs = ko_rows[cid]
            if ko_status != json_status:
                errors.append(f"{cid}: spec/claims.ko.md status {ko_status!r} != evidence.json {json_status!r}")
            if ko_wfs != json_wfs:
                errors.append(f"{cid}: spec/claims.ko.md CI list {ko_wfs} != evidence.json {json_wfs}")

    return errors


def _write_synthetic_repo(root: Path, *, target: str = "tests/sample/test_one.py", run_target: bool = True,
                          extra_paths_only: bool = False, md_ci: str = "sample-ci.yml",
                          create_json: bool = True, claim_id: str = "CL-99",
                          status: str = "evidenced", soundness_argument: str | None = None) -> None:
    (root / "tools").mkdir(parents=True, exist_ok=True)
    (root / "tools/fake_prod_tool.py").write_text("print('tool')\n", encoding="utf-8")
    (root / "tests/sample").mkdir(parents=True, exist_ok=True)
    (root / "tests/sample/test_one.py").write_text(
        "import unittest\nclass T(unittest.TestCase):\n    def test_ok(self): pass\n",
        encoding="utf-8",
    )
    (root / "tests/sample/test_unrun.py").write_text(
        "import unittest\nclass U(unittest.TestCase):\n    def test_ok(self): pass\n",
        encoding="utf-8",
    )
    (root / ".github/workflows").mkdir(parents=True, exist_ok=True)
    paths_block = f"  pull_request:\n    paths:\n      - \"{target}\"\n" if extra_paths_only else ""
    trigger_block = paths_block if paths_block else "  workflow_dispatch:\n"
    exec_line = f"        run: python3 -B -m unittest {target} -v\n" if run_target else "        run: echo noop\n"
    (root / ".github/workflows/sample-ci.yml").write_text(
        "name: sample-ci\n"
        f"on:\n{trigger_block}"
        "jobs:\n  t:\n    runs-on: ubuntu-24.04\n    steps:\n"
        f"{exec_line}",
        encoding="utf-8",
    )
    (root / "spec").mkdir(parents=True, exist_ok=True)
    en_prefix = "Tested" if status == "tested" else "Evidenced"
    ko_prefix = "시험함" if status == "tested" else "증거 확보"
    (root / "spec/claims.md").write_text(
        "| ID | Kind | Claim | Conditions | Method | Phase | Status | Declaration |\n"
        "|---|---|---|---|---|---|---|---|\n"
        f"| {claim_id} | Guarantee | Sample | Scope | Test | P1 | {en_prefix} (`status: {status}`, CI: `{md_ci}`, `tests/claims/{claim_id}/evidence.json`) | README intro |\n",
        encoding="utf-8",
    )
    (root / "spec/claims.ko.md").write_text(
        "| ID | 구분 | 주장 | 조건 | 검증 수단 | 단계 | 상태(상한) | 선언 위치 |\n"
        "|---|---|---|---|---|---|---|---|\n"
        f"| {claim_id} | 보장 | 표본 | 범위 | 시험 | P1 | {ko_prefix} (`status: {status}`, CI: `{md_ci}`, `tests/claims/{claim_id}/evidence.json`) | README 머리말 |\n",
        encoding="utf-8",
    )
    if create_json:
        cdir = root / f"tests/claims/{claim_id}"
        cdir.mkdir(parents=True, exist_ok=True)
        payload = {
            "schema": "salus.claim.evidence.v1",
            "claim_id": claim_id,
            "status": status,
            "scope": "prototype-verified",
            "ci_workflows": ["sample-ci.yml"],
            "verification_tests": [target],
            "verified_at": "2026-12-19",
            "approved_by": "kcenon",
        }
        if soundness_argument is not None:
            payload["soundness_argument"] = soundness_argument
        (cdir / "evidence.json").write_text(
            json.dumps(payload, indent=2),
            encoding="utf-8",
        )


class ClaimsEvidenceTests(unittest.TestCase):
    def test_repository_claims_evidence_is_valid_and_bidirectional(self) -> None:
        errors = validate_claims_evidence(ROOT)
        self.assertEqual(errors, [], "Claims evidence mismatch:\n" + "\n".join(errors))

    def test_rejects_non_test_target_such_as_production_tool(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, target="tools/fake_prod_tool.py", run_target=False)
            errs = validate_claims_evidence(root)
            self.assertTrue(any("must live under tests/" in e for e in errs), errs)

    def test_rejects_paths_filter_only_mention_without_execution(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, target="tests/sample/test_one.py", run_target=False, extra_paths_only=True)
            errs = validate_claims_evidence(root)
            self.assertTrue(any("does not execute any listed verification_test" in e for e in errs), errs)
            self.assertTrue(any("is not executed by any listed ci_workflow" in e for e in errs), errs)

    def test_rejects_unexecuted_second_verification_test(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root)
            ev_path = root / "tests/claims/CL-99/evidence.json"
            data = json.loads(ev_path.read_text(encoding="utf-8"))
            data["verification_tests"].append("tests/sample/test_unrun.py")
            ev_path.write_text(json.dumps(data), encoding="utf-8")
            errs = validate_claims_evidence(root)
            self.assertTrue(any("test_unrun.py is not executed" in e for e in errs), errs)

    def test_rejects_ledger_missing_json_and_ci_list_drift(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, create_json=True)
            with (root / "spec/claims.md").open("a", encoding="utf-8") as f:
                f.write("| CL-98 | Guarantee | Extra | Scope | Test | P1 | Evidenced (`status: evidenced`, CI: `sample-ci.yml`, `tests/claims/CL-98/evidence.json`) | README intro |\n")
            with (root / "spec/claims.ko.md").open("a", encoding="utf-8") as f:
                f.write("| CL-98 | 보장 | 추가 | 범위 | 시험 | P1 | 증거 확보 (`status: evidenced`, CI: `sample-ci.yml`, `tests/claims/CL-98/evidence.json`) | README 머리말 |\n")
            errs = validate_claims_evidence(root)
            self.assertTrue(any("only_in_md=['CL-98']" in e for e in errs), errs)
            self.assertTrue(any("only_in_ko=['CL-98']" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, md_ci="other-ci.yml")
            errs = validate_claims_evidence(root)
            self.assertTrue(any("CI list" in e for e in errs), errs)

    def test_accepts_tested_status_for_sampling_ceiling_claim(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, claim_id="CL-02", status="tested")
            self.assertEqual(validate_claims_evidence(root), [])

    def test_rejects_evidenced_without_soundness_argument_for_sampling_ceiling_claim(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, claim_id="CL-02", status="evidenced")
            errs = validate_claims_evidence(root)
            self.assertTrue(any("without 'soundness_argument'" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_synthetic_repo(root, claim_id="CL-02", status="evidenced", soundness_argument="formal proof ref")
            self.assertEqual(validate_claims_evidence(root), [])


if __name__ == "__main__":
    unittest.main()
