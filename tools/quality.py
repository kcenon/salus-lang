#!/usr/bin/env python3
"""처리계 품질 지표(층 1)를 한 번에 모아 JSON과 Markdown 표로 낸다.

지표의 정의는 docs/prereg/toolchain-quality.md의 "지표 정의와 수집 명령"에 있다. 무거운 측정(커버리지, 변이, 전체 회귀)은
다시 돌리지 않고 이미 있는 결과물을 읽는다. 지표마다 출처(파일이나 명령, 그 결과를 낸 커밋, 날짜)를 붙이고, 출처의 커밋이
현재 HEAD와 다르면 "낡음", 출처가 없으면 0이나 빈칸 대신 "측정 없음"으로 낸다. 가벼운 것(문서 파싱, 시험 파일 등록 검사,
문서 예제의 시제품 검사, 수용 시나리오)은 지금 실행해 얻는다. 임계값 판정은 하지 않는다(임계값은 사전 등록 뒤에 정한다).

    python3 -B tools/quality.py                                   # Markdown 표를 표준 출력에
    python3 -B tools/quality.py --verify-json 결과.json --save-baseline  # review/quality/quality-<커밋>.{json,md}
                                                                  # (깨끗한 작업 트리, HEAD의 실패·오류 0인 verify 결과만.
                                                                  #  도구 부재로 뺀 단계는 사유가 있으면 부분 기준선)
    python3 -B tools/quality.py --verify-json 결과.json            # verify.py --full --json의 결과를 읽는다
    python3 -B tools/quality.py --run-verify                       # verify.py --full --json을 지금 돌린다(오래 걸린다)
    python3 -B tools/quality.py --compare 이전.json                # 이전 결과와 비교(오른 것, 내린 것)

종료 코드: 0 수집 완료, 1 --gate에서 실행한 검사 또는 지정한 전체 회귀 실패, 2 도구·입력 문제.
tools/verify.py의 단계가 아닌 별도 명령이다. 결과에는 저장소 기준 상대 경로만 남기고 절대 경로·사용자 이름은 넣지 않는다.
"""
import argparse
from datetime import date
import importlib.util
import json
import math
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools/doccheck"))
import claims as claim_registry  # noqa: E402  (tools/doccheck/claims.py)
import suite_runner  # noqa: E402

ANOMALIES = "docs/anomalies.md"
CLAIMS = "spec/claims.md"
COVERAGE_GLOB = "review/quality/coverage-*.json"
REQUIRED_C99_SHIM_FAMILIES = (
    ("framing_shim", ("stdlib/salus/framing_shim.c",)),
    ("sqlite_shim", ("stdlib/salus/sqlite_shim.c",)),
    ("observability_shim", ("stdlib/salus/observability_shim.c", "stdlib/salus/obs_")),
    ("pacs_bridge_shim", ("stdlib/salus/pacs_bridge_shim.c", "stdlib/salus/pacs_")),
    ("tls_http_shim", ("stdlib/salus/tls_http_shim.c", "stdlib/salus/tls_http_")),
)
MUTATION_DIR = "review/mutation"
EQUIVALENT = "review/mutation/equivalent.json"
SALUS = "compiler/prototype/build/salus"
BASELINE_DIR = "review/quality"
COMMAND_TIMEOUT = 600
VERIFY_TIMEOUT = 4 * 3600

ANOMALY_HEADER = ["ID", "대상과 확인된 영향", "심각도", "상태와 근거"]
ANOMALY_HEADERS = (
    ANOMALY_HEADER,
    ["ID", "Target and Confirmed Impact", "Severity", "Status and Evidence"],
)
ANOMALY_STATES = ("수정 확인 대기", "열림", "종결", "환경 제한")  # 긴 것부터 맞춘다
ANOMALY_STATE_ALIASES = {
    "수정 확인 대기": "수정 확인 대기",
    "열림": "열림",
    "종결": "종결",
    "환경 제한": "환경 제한",
    "Pending fix verification": "수정 확인 대기",
    "Open": "열림",
    "Closed": "종결",
    "Environment limit": "환경 제한",
}
UNRESOLVED = ("열림", "수정 확인 대기")
SEVERITIES = ("치명", "높음", "중간", "낮음", "미분류")
SEVERITY_ALIASES = {
    "치명": "치명",
    "높음": "높음",
    "중간": "중간",
    "낮음": "낮음",
    "미분류": "미분류",
    "Critical": "치명",
    "High": "높음",
    "Medium": "중간",
    "Low": "낮음",
    "Unclassified": "미분류",
}
CLAIM_STATES = ("설계만", "시험함", "증거 있음")
CLAIM_STATE_ALIASES = {
    "설계만": "설계만",
    "시험함": "시험함",
    "증거 있음": "증거 있음",
    "Design only": "설계만",
    "Tested": "시험함",
    "Evidenced": "증거 있음",
    "With evidence": "증거 있음",
}
SANITIZER_FINDING = re.compile(r"ERROR: (?:Address|Leak|Memory|Thread)Sanitizer|runtime error:")

STATE_LABEL = {"measured": "측정", "stale": "낡음", "not_measured": "측정 없음"}


class QualityError(Exception):
    """입력의 형식 문제나 도구 문제다(종료 코드 2)."""


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.path.insert(0, str(Path(path).parent))
    try:
        spec.loader.exec_module(module)
    finally:
        sys.path.remove(str(Path(path).parent))
    return module


# ---------------------------------------------------------------- git

class Git:
    """저장소 상태를 읽는다. 시험에서는 같은 메서드를 가진 가짜로 바꾼다."""

    def __init__(self, root=ROOT):
        self.root = root

    def run(self, *argv):
        try:
            done = subprocess.run(["git", "-C", str(self.root), *argv], capture_output=True, text=True, timeout=60)
        except (OSError, subprocess.TimeoutExpired):
            return None
        return done.stdout if done.returncode == 0 else None

    def head(self):
        out = self.run("rev-parse", "HEAD")
        if not out:
            raise QualityError("git rev-parse HEAD가 실패했다. 출처의 낡음 판정에 커밋이 필요하다")
        return out.strip()

    def dirty(self, *paths):
        out = self.run("status", "--porcelain", "--untracked-files=all", "--", *paths)
        return sorted({line[3:] for line in (out or "").splitlines() if line[3:] and not line[3:].startswith(".vscode/")})

    def commits_between(self, older, newer):
        """older가 newer의 조상이면 그 사이의 커밋 수, 아니면 None."""
        out = self.run("rev-list", "--count", f"{older}..{newer}")
        if out is None or self.run("merge-base", "--is-ancestor", older, newer) is None:
            return None
        return int(out.strip())

    def changed_since(self, commit, *paths):
        out = self.run("diff", "--name-only", f"{commit}", "HEAD", "--", *paths)
        return None if out is None else sorted(line for line in out.splitlines() if line)

    def first_commit_adding(self, needle, path):
        """path에서 needle이 처음 나타난 커밋의 (짧은 해시, 날짜). 없으면 None."""
        out = self.run("log", "--reverse", "--format=%h %cs", "-S", needle, "--", path)
        if not out or not out.strip():
            return None
        sha, day = out.splitlines()[0].split()
        return sha, day


def source_state(commit, head, git):
    """출처 커밋과 HEAD를 비교해 (상태, 세부)를 돌려준다."""
    if not commit:
        return "stale", {"reason": "출처에 커밋이 적혀 있지 않다"}
    if commit == head:
        return "measured", {}
    behind = git.commits_between(commit, head)
    detail = {"commits_behind": behind} if behind is not None else {"reason": "출처 커밋이 HEAD의 조상이 아니다"}
    return "stale", detail


def metric(mid, title, state, value, source, **extra):
    return {"id": mid, "title": title, "state": state, "value": value, "source": source, **extra}


def not_measured(mid, title, reason, source=None):
    return metric(mid, title, "not_measured", None, source, reason=reason)


def short(commit):
    return commit[:7] if commit else None


# ---------------------------------------------------------------- 문서 파싱

def read_document(root, rel):
    """저장소의 문서를 읽는다. 없거나 읽을 수 없으면 트레이스백 대신 QualityError(종료 코드 2)다."""
    try:
        return (Path(root) / rel).read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise QualityError(f"{rel}: 읽을 수 없다: {exc.strerror or exc}") from None


def parse_anomalies(text, path=ANOMALIES):
    """이상 목록 표의 행을 읽는다. 표가 없거나 형식이 어긋나면 일부만 세지 않고 QualityError다."""
    lines = text.split("\n")
    heads = [i for i, line in enumerate(lines)
             if line.lstrip().startswith("|") and claim_registry.split_row(line) in ANOMALY_HEADERS]
    if len(heads) != 1:
        raise QualityError(f"{path}: 머리 줄 `| {' | '.join(ANOMALY_HEADER)} |`인 표가 {len(heads)}개다(하나여야 한다)")
    start = heads[0]
    if start + 1 >= len(lines) or not claim_registry._is_separator(lines[start + 1]):
        raise QualityError(f"{path}:{start + 2}: 이상 목록 표의 머리 줄 뒤에 구분 줄이 없다")
    rows, seen, index = [], set(), start + 2
    while index < len(lines) and lines[index].lstrip().startswith("|"):
        no, cells = index + 1, claim_registry.split_row(lines[index])
        index += 1
        if len(cells) != len(ANOMALY_HEADER) or not all(cells):
            raise QualityError(f"{path}:{no}: 이상 목록 행은 비지 않은 칸 {len(ANOMALY_HEADER)}개여야 한다")
        ident, _, severity_cell, state_cell = cells
        if not re.fullmatch(r"ANO-[0-9]{3,}", ident):
            raise QualityError(f"{path}:{no}: 이상 ID {ident!r}의 형식이 틀렸다(ANO-NNN)")
        if ident in seen:
            raise QualityError(f"{path}:{no}: 이상 ID {ident}가 두 번 있다")
        seen.add(ident)
        severity = next((canon for word, canon in SEVERITY_ALIASES.items() if severity_cell.startswith(word)), None)
        state = next((canon for word, canon in ANOMALY_STATE_ALIASES.items()
                      if state_cell.startswith(word) and re.match(r"(?:$|[.,(\s])", state_cell[len(word):])), None)
        if severity is None:
            raise QualityError(f"{path}:{no}: {ident}의 심각도는 {'·'.join(SEVERITIES)} 가운데 하나로 시작해야 한다")
        if state is None:
            raise QualityError(f"{path}:{no}: {ident}의 상태 첫 낱말은 {'·'.join(ANOMALY_STATES)} 가운데 하나여야 한다")
        rows.append({"id": ident, "line": no, "severity": severity, "state": state})
    for no, line in enumerate(lines, 1):
        if re.match(r"^\s*\|\s*ANO-", line) and not any(row["line"] == no for row in rows):
            raise QualityError(f"{path}:{no}: 이상 목록 표 밖에 이상 행이 있다")
    return rows


def anomaly_metric(rows, git, today, head, dirty):
    """미해결 건수(상태별)와 나이다. 표에 접수일 열이 없어 접수일은 git에서 그 행을 처음 넣은 커밋의 날짜로 추정한다."""
    by_state = {state: sum(row["state"] == state for row in rows) for state in ("열림", "수정 확인 대기", "종결", "환경 제한")}
    items = []
    for row in rows:
        if row["state"] not in UNRESOLVED:
            continue
        found = git.first_commit_adding(f"| {row['id']} |", ANOMALIES)
        item = {"id": row["id"], "state": row["state"], "severity": row["severity"]}
        if found:
            sha, day = found
            item.update(intake=day, intake_basis=f"추정: git에서 이 행을 처음 넣은 커밋 {sha}의 날짜",
                        age_days=(today - date.fromisoformat(day)).days)
        else:
            item.update(intake=None, intake_basis="측정 없음: 이 행을 넣은 커밋을 찾지 못했다(커밋 전의 행이거나 git이 없다)",
                        age_days=None)
        items.append(item)
    unresolved_by_severity = {sev: sum(1 for item in items if item["severity"] == sev) for sev in SEVERITIES}
    ages = [item["age_days"] for item in items if item["age_days"] is not None]
    value = {"total": len(rows), "unresolved": len(items), "by_state": by_state,
             "unresolved_by_severity": unresolved_by_severity,
             "oldest_unresolved_days": max(ages) if ages else None, "items": items}
    return metric("anomalies", "미해결 이상 건수와 나이", "measured", value,
                  {"kind": "file", "path": ANOMALIES, "commit": head, "date": today.isoformat(),
                   **({"dirty": dirty} if dirty else {})},
                  note="나이의 기준인 접수일은 이상 목록에 열이 없어 git에서 추정한 값이다(항목마다 intake_basis)")


def parse_claims(text, path=CLAIMS):
    rows, issues = claim_registry.parse_registry(text, path)
    if issues:
        first = min(issues, key=lambda issue: issue["line"])
        raise QualityError(f"{first['path']}:{first['line']}: 주장 대장: {first['message']}")
    out = []
    for row in rows:
        cell = row["cells"][6]
        state = next((canon for word, canon in CLAIM_STATE_ALIASES.items() if cell.startswith(word)
                      and re.match(r"(?:$|[(\s])", cell[len(word):])), None)
        if state is None:
            raise QualityError(f"{path}:{row['line']}: {row['id']}의 상태 {cell[:20]!r}는 {'·'.join(CLAIM_STATES)} 가운데 하나로 "
                               "시작해야 한다")
        out.append({"id": row["id"], "kind": row["cells"][1], "state": state})
    return out


def claims_metric(rows, today, head, dirty):
    by_state = {state: sum(row["state"] == state for row in rows) for state in CLAIM_STATES}
    by_kind = {}
    for row in rows:
        by_kind[row["kind"]] = by_kind.get(row["kind"], 0) + 1
    return metric("claims", "주장 상태 분포", "measured", {"total": len(rows), "by_state": by_state, "by_kind": by_kind},
                  {"kind": "file", "path": CLAIMS, "commit": head, "date": today.isoformat(),
                   **({"dirty": dirty} if dirty else {})})


# ---------------------------------------------------------------- 결과 JSON

def read_json(path, rel):
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise QualityError(f"{rel}: JSON으로 읽을 수 없다: {exc}") from None
    if not isinstance(data, dict):
        raise QualityError(f"{rel}: JSON 객체가 아니다")
    return data


def require(data, keys, rel):
    missing = [key for key in keys if key not in data]
    if missing:
        raise QualityError(f"{rel}: 필드가 없다: {', '.join(missing)}")


def validate_coverage_report(data, rel):
    require(data, ("schema", "tool", "commit", "date", "status", "suites_run", "totals", "files"), rel)
    if data["tool"] != "tools/coverage.py" or data["schema"] != 1:
        raise QualityError(f"{rel}: tools/coverage.py의 schema 1 보고서가 아니다")
    if not isinstance(data["suites_run"], list) or not isinstance(data["files"], list):
        raise QualityError(f"{rel}: suites_run·files가 목록이 아니다")
    suites = data.get("suites", [])
    if not isinstance(suites, list) or not all(isinstance(s, dict) and isinstance(s.get("suite"), str) for s in suites):
        raise QualityError(f"{rel}: suites가 suite 이름을 가진 항목의 목록이 아니다")
    if data["status"] == "passed":
        if not isinstance(data["totals"], dict):
            raise QualityError(f"{rel}: totals가 사전이 아니다")
        parts = [(f"totals.{key}", data["totals"].get(key)) for key in ("lines", "branches")]
        for index, entry in enumerate(data["files"]):
            if not isinstance(entry, dict) or not isinstance(entry.get("file"), str):
                raise QualityError(f"{rel}: files[{index}]에 file이 없다")
            parts += [(f"files[{index}]({entry['file']}).{key}", entry.get(key)) for key in ("lines", "branches")]
        for where, part in parts:
            if not isinstance(part, dict) or type(part.get("count")) is not int \
                    or type(part.get("covered")) is not int:
                raise QualityError(f"{rel}: {where}의 count·covered가 정수가 아니다(필드가 없거나 형식이 다르다)")
    return data


def coverage_reports(root):
    reports = []
    for path in sorted(Path(root).glob(COVERAGE_GLOB)):
        rel = path.relative_to(root).as_posix()
        data = validate_coverage_report(read_json(path, rel), rel)
        reports.append((rel, data))
    return reports


def pick_latest(reports, git, head):
    """같은 묶음 집합의 보고서 가운데 HEAD에 가장 가까운(사이 커밋이 가장 적은) 것, 같으면 날짜가 늦은 것."""
    def key(item):
        behind = 0 if item[1]["commit"] == head else git.commits_between(item[1]["commit"], head)
        try:
            day = -date.fromisoformat(item[1]["date"]).toordinal()
        except (TypeError, ValueError):
            day = 0
        return (behind if behind is not None else 10 ** 9, day)
    return min(reports, key=key) if reports else None


def ratio(part):
    return {"covered": part["covered"], "count": part["count"],
            "percent": suite_runner.percent_value(part["covered"], part["count"])}


def coverage_metric_from_data(mid, title, rel, data, git, head):
    source = {"kind": "file", "path": rel, "commit": data["commit"], "date": data["date"],
              **({"dirty": data["dirty"]} if data.get("dirty") else {})}
    if data["status"] != "passed":
        return not_measured(mid, title, f"보고서의 상태가 {data['status']}다(묶음이 실패하면 수치를 내지 않는다)",
                            source)
    state, detail = source_state(data["commit"], head, git)
    files = [{"file": f["file"], "lines": ratio(f["lines"]), "branches": ratio(f["branches"])} for f in data["files"]]
    not_measured_items = data.get("not_measured") or []
    not_measured_paths = [item["file"] for item in not_measured_items
                          if isinstance(item, dict) and isinstance(item.get("file"), str)]
    shims = data.get("shims")
    shims_status = shims.get("status") if isinstance(shims, dict) else None
    value = {"suites": data["suites_run"], "lines": ratio(data["totals"]["lines"]),
             "branches": ratio(data["totals"]["branches"]), "files": files,
             "not_measured_files": len(not_measured_items),
             "not_measured_paths": not_measured_paths,
             "shims_status": shims_status,
             "excluded_tests": len(data.get("excluded_tests") or [])}
    return metric(mid, title, state, value, {**source, **detail})


def coverage_metrics(root, git, head):
    reports = coverage_reports(root)
    variants = {"default": [r for r in reports if "cli" not in r[1]["suites_run"]],
                "with_cli": [r for r in reports if "cli" in r[1]["suites_run"]]}
    titles = {"default": "줄·분기 커버리지(기본 묶음)", "with_cli": "줄·분기 커버리지(기본 + cli)"}
    out = []
    for variant, items in variants.items():
        mid = f"coverage_{variant}"
        chosen = pick_latest(items, git, head)
        if chosen is None:
            out.append(not_measured(mid, titles[variant], f"{COVERAGE_GLOB}에 이 묶음 집합의 보고서가 없다"))
            continue
        rel, data = chosen
        out.append(coverage_metric_from_data(mid, titles[variant], rel, data, git, head))
    return out, reports


def skip_reason_metric(reports, git, head):
    """사유별 건너뜀이다. 사유는 tools/suite_runner.py로 돈 묶음의 보고서(커버리지 JSON의 suites[].skipped)에만 있다."""
    title = "사유별 건너뜀(suite_runner로 돈 묶음)"
    with_cli = [r for r in reports if "cli" in r[1]["suites_run"] and r[1]["status"] == "passed"]
    chosen = pick_latest(with_cli, git, head) or pick_latest([r for r in reports if r[1]["status"] == "passed"], git, head)
    if chosen is None:
        return not_measured("skip_reasons", title, "사유를 담은 묶음 보고서(커버리지 JSON)가 없다")
    rel, data = chosen
    by_reason, by_suite = {}, {}
    for suite in data.get("suites") or []:
        skipped = suite.get("skipped")
        if not isinstance(skipped, list):
            raise QualityError(f"{rel}: suites[].skipped가 목록이 아니다")
        by_suite[suite["suite"]] = len(skipped)
        for entry in skipped:
            if not (isinstance(entry, list) and len(entry) == 2):
                raise QualityError(f"{rel}: skipped 항목은 [시험, 사유]여야 한다")
            by_reason[entry[1]] = by_reason.get(entry[1], 0) + 1
    state, detail = source_state(data["commit"], head, git)
    value = {"total": sum(by_suite.values()), "by_suite": by_suite,
             "by_reason": dict(sorted(by_reason.items(), key=lambda item: (-item[1], item[0]))),
             "excluded_tests": [f"{e['suite']}:{e['test']}" for e in data.get("excluded_tests") or []]}
    return metric("skip_reasons", title, state, value,
                  {"kind": "file", "path": rel, "commit": data["commit"], "date": data["date"], **detail},
                  note="verify.py의 단계 출력에는 사유가 없어 단계별 수(skips_by_stage)만 있다")


def mutation_metrics(root, git, head, mutate):
    out = []
    directory = Path(root) / MUTATION_DIR
    files = sorted(p for p in directory.glob("*.json") if p.name != Path(EQUIVALENT).name) if directory.is_dir() else []
    for path in files:
        rel = path.relative_to(root).as_posix()
        data = read_json(path, rel)
        require(data, ("schema", "tool", "file", "source_sha256", "commit", "mutants"), rel)
        if data["tool"] != "tools/mutate.py" or data["schema"] != 1 or not isinstance(data["mutants"], list):
            raise QualityError(f"{rel}: tools/mutate.py의 schema 1 결과 파일이 아니다")
        if data.get("sample"):
            continue  # 진단용 표본(--suites)은 판정 묶음이 달라 점수에 넣지 않는다(사전 등록의 "판정 묶음 대응")
        target = data["file"]
        try:
            source_path = Path(root) / "compiler/prototype" / mutate.resolve_proto_rel(Path(root), target)
        except mutate.Infra:
            source_path = Path(root) / "compiler/prototype" / target
        try:
            equivalents, stale_equivalents = mutate.load_equivalents(Path(root) / EQUIVALENT, target, data["source_sha256"])
        except (mutate.Infra, ValueError) as exc:
            raise QualityError(f"{EQUIVALENT}: {exc}") from None
        known = ("killed", "survived", "build_failed", "timeout", "error", "pending", None)
        for item in data["mutants"]:
            if not isinstance(item, dict) or "id" not in item:
                raise QualityError(f"{rel}: mutants 항목에 id가 없다")
            previous = item.get("previous")
            if item.get("status") not in known or (previous is not None and not (
                    isinstance(previous, list) and all(isinstance(p, dict) for p in previous))):
                raise QualityError(f"{rel}: {item['id']}의 status나 previous의 형식이 틀렸다")
        summary = mutate.summarize(data["mutants"], equivalents)
        counts = summary["counts"]
        baseline = {"killed": 0, "survived": 0}
        for item in data["mutants"]:
            first = (item.get("previous") or [item])[0].get("status")
            if first in baseline:
                baseline[first] += 1
        caught_later = sum(1 for item in data["mutants"]
                           if (item.get("previous") or [{}])[0].get("status") == "survived" and item.get("status") == "killed")
        judged = counts["killed"] + counts["survived"]
        value = {"mutants": len(data["mutants"]), "counts": counts,
                 "score": {"killed": counts["killed"], "judged": judged,
                           "percent": suite_runner.percent_value(counts["killed"], judged)},
                 "baseline": {**baseline, "percent": suite_runner.percent_value(baseline["killed"],
                                                                                baseline["killed"] + baseline["survived"])},
                 "survived_then_killed": caught_later, "equivalent": counts["equivalent"],
                 "unprocessed": counts["survived"], "pending": counts["pending"], "complete": counts["pending"] == 0,
                 "stale_equivalents": stale_equivalents}
        state, detail = source_state(data["commit"], head, git)
        current_hash = mutate.sha256(source_path.read_bytes()) if source_path.is_file() else None
        if current_hash != data["source_sha256"]:
            state, detail = "stale", {**detail, "source_changed": True}
        out.append(metric(f"mutation_{target}", f"변이 점수와 생존·미처리·동치({target})", state, value,
                          {"kind": "file", "path": rel, "commit": data["commit"], "date": data.get("updated"),
                           **({"tests_dirty": data["tests_dirty"]} if data.get("tests_dirty") else {}), **detail},
                          note="score는 지금 결과 파일의 판정(생존 변이를 다시 판정한 것 포함)에서 동치를 뺀 값, "
                               "baseline은 변이마다 처음 판정의 값이다. pending(미판정)이 0이 아니면 판정이 끝나지 않은 "
                               "결과라 점수는 판정한 변이만의 값이다"))
    if not out:
        out.append(not_measured("mutation", "변이 점수와 생존·미처리·동치", f"{MUTATION_DIR}에 결과 파일이 없다"))
    return out


# ---------------------------------------------------------------- verify 결과

def verification_plan():
    """전체 명령을 실행하지 않고 독립 모듈에서 단계 순서와 집계 방식을 읽는다."""
    verify = load_module("salus_verify_for_quality", ROOT / "tools/verify.py")
    with tempfile.TemporaryDirectory() as tmp:
        verify.PROTO = Path(tmp)  # full_stages가 임시 빌드 경로를 예약하는 곳
        stages = [(sid, kind) for sid, kind, _, _ in verify.full_stages(Path("salus"))]
    if any(kind == "error" for _, kind in stages):
        raise QualityError("verify.py의 단계 정의를 읽지 못했다")
    return [case.id for case in verify.CASES], stages


def verify_metrics(report, rel, git, head, expected_stages, expected_cases=None, kinds=None):
    """verify.py --full --json의 결과에서 묶음별 실패·오류, 단계별 건너뜀, 실행기 대조, 새니타이저를 읽는다."""
    ids = ("stages", "skips_by_stage", "engine_mismatch_verify", "sanitizer")
    titles = {"stages": "묶음별 실패·오류(verify.py --full)", "skips_by_stage": "단계별 건너뜀(verify.py --full)",
              "engine_mismatch_verify": "실행기 대조 불일치(verify.py의 g2 단계)", "sanitizer": "새니타이저 지적"}
    if report is None:
        reason = "verify.py --full --json의 결과가 없다(--verify-json 파일 또는 --run-verify로 준다)"
        return [not_measured(mid, titles[mid], reason) for mid in ids]
    require(report, ("mode", "status", "stages", "git_head"), rel)
    stages = report["stages"]
    cases = report.get("cases", [])
    for label, rows in (("stages", stages), ("cases", cases)):
        if not isinstance(rows, list) or not all(
                isinstance(s, dict) and all(isinstance(s.get(k), str) and s[k] for k in ("id", "status"))
                for s in rows):
            raise QualityError(f"{rel}: {label}가 id·status를 가진 목록이 아니다")
    if not all(isinstance(report[k], str) for k in ("mode", "status")) or not isinstance(
            report["git_head"], (str, type(None))):
        raise QualityError(f"{rel}: mode·status·git_head 형식이 틀렸다")
    for stage in stages:
        if (any(type(stage[k]) is not int or stage[k] < 0 for k in ("tests", "skipped") if k in stage)
                or any(not isinstance(stage[k], str) for k in ("detail", "reason") if k in stage)):
            raise QualityError(f"{rel}: {stage['id']} 단계의 시험 수 또는 설명 형식이 틀렸다")
    for name in ("unavailable_stages", "skipped_stages"):
        if not isinstance(report.get(name, []), list):
            raise QualityError(f"{rel}: {name} 목록 형식이 틀렸다")
    source = {"kind": "file" if rel != "--run-verify" else "command", "path": rel, "commit": report["git_head"],
              "date": report.get("date")}
    state, detail = source_state(report["git_head"], head, git)
    source.update(detail)
    if report["mode"] != "full":
        reason = f"verify 결과의 mode가 {report['mode']}다(--full의 결과여야 단계 지표가 된다)"
        return [not_measured(mid, titles[mid], reason, source) for mid in ids]
    seen = [s["id"] for s in stages]
    counts = {status: sum(s["status"] == status for s in stages)
              for status in ("passed", "failed", "error", "unavailable")}
    # 빠짐(unavailable)은 도구 부재로 --allow-missing-tool이 뺀 단계다. 실패가 아니므로 첫 실패로 세지 않고, 통과로도
    # 세지 않으며 사유와 함께 따로 낸다. 사유가 비었는지는 기준선 저장에서 본다(baseline_problems).
    first = next((s["id"] for s in stages if s["status"] not in ("passed", "unavailable")), None)
    unavailable = [{"id": s["id"], "reason": s.get("reason")} for s in stages if s["status"] == "unavailable"]
    # expected_stages가 None이면 단계 목록(full_stages)을 읽지 않은 것이다(--no-commands 등). 그때 도달하지 않은 단계를
    # 빈 목록(0개)으로 내면 "모두 도달했다"로 읽히므로 None(측정 없음)으로 둔다.
    not_reached = None if expected_stages is None else [
        sid for sid in expected_stages if sid not in seen and sid != "build"]
    # unittest의 tests에는 건너뜀이 들어간다. Node와 Cargo의 tests는 통과 건수다.
    invalid_counts = []
    for stage in stages:
        kind = (kinds or {}).get(stage["id"])
        if stage["status"] == "passed" and kind in ("unittest", "cargo", "node"):
            tests = stage.get("tests", 0)
            if not tests or (kind == "unittest" and stage.get("skipped", 0) >= tests):
                invalid_counts.append(stage["id"])
    stage_value = {"status": report["status"], "counts": counts, "first_non_passed": first,
                   "invalid_counts": invalid_counts,
                   "reported_omissions": bool(report.get("unavailable_stages") or report.get("skipped_stages")),
                   "first_failed_case": next((c["id"] for c in cases if c["status"] != "passed"), None),
                   "case_count": len(cases),
                   "cases_match": None if expected_cases is None else [c["id"] for c in cases] == expected_cases,
                   "plan_matches": None if expected_stages is None else seen == ["build", *expected_stages],
                   "stages": [{key: s[key] for key in ("id", "status", "tests", "skipped", "reason") if key in s}
                              for s in stages],
                   "not_reached": not_reached, "unavailable": unavailable,
                   "declared_missing_tools": report.get("declared_missing_tools") or []}
    out = [metric("stages", titles["stages"], state, stage_value, source,
                  note="첫 실패에서 멈추므로 not_reached의 단계는 이 결과에 없다. not_reached가 null이면 단계 목록을 "
                       "읽지 않아 셀 수 없었다. unavailable은 도구 부재로 뺀 단계와 사유이고 통과로 세지 않는다")]
    if any("skipped" in s for s in stages):
        skipped = {s["id"]: s["skipped"] for s in stages if "skipped" in s}
        out.append(metric("skips_by_stage", titles["skips_by_stage"], state,
                          {"total": sum(skipped.values()), "by_stage": skipped}, source,
                          note="빠진 단계(stages 지표의 unavailable)는 건너뜀이 측정 없음이며 by_stage와 합계에 들지 않는다"))
    else:
        out.append(not_measured("skips_by_stage", titles["skips_by_stage"],
                                "verify 결과의 단계에 skipped가 없다(건너뜀 수를 남기기 전의 verify.py 결과다)", source))
    g2 = {s["id"]: s for s in stages if s["id"] in ("g2-engines", "g2-parity")}
    if len(g2) == 2 and all(s["status"] == "passed" for s in g2.values()):
        out.append(metric("engine_mismatch_verify", titles["engine_mismatch_verify"], state,
                          {"failed_tests": 0, "stages": sorted(g2)}, source))
    else:
        reason = ("g2-engines·g2-parity 단계가 이 결과에 없다(앞 단계에서 멈췄다)" if len(g2) < 2 else
                  "g2 단계가 도구 부재로 빠졌다(--allow-missing-tool)"
                  if any(s["status"] == "unavailable" for s in g2.values()) else
                  "g2 단계가 실패했으나 verify.py의 출력으로는 실패한 시험 수를 셀 수 없다")
        out.append(not_measured("engine_mismatch_verify", titles["engine_mismatch_verify"], reason, source))
    sanitizer = [s for s in stages if s["id"].startswith("sanitizer-")]
    ran = [s for s in sanitizer if s["status"] != "unavailable"]
    if not ran:
        reason = ("sanitizer-* 단계가 모두 도구 부재로 빠졌다(--allow-missing-tool)" if sanitizer else
                  "sanitizer-* 단계가 이 결과에 없다(앞 단계에서 멈췄다)")
        out.append(not_measured("sanitizer", titles["sanitizer"], reason, source))
    else:
        # 빠진 새니타이저 단계의 지적 수는 0이 아니라 측정 없음이므로 findings에 넣지 않는다.
        findings = {s["id"]: len(SANITIZER_FINDING.findall(s.get("detail") or "")) for s in ran}
        out.append(metric("sanitizer", titles["sanitizer"], state,
                          {"stages": {s["id"]: s["status"] for s in sanitizer}, "findings": findings,
                           "not_reached": None if expected_stages is None else [
                               sid for sid in expected_stages if sid.startswith("sanitizer-") and sid not in seen]},
                          source, note="지적 수는 실패한 단계의 출력 끝부분(4000자)에서 센 하한이다"))
    return out


def engine_mismatch_from_coverage(reports, git, head):
    title = "실행기 대조 불일치(g2 묶음의 실패 시험)"
    usable = [r for r in reports if {"g2-engines", "g2-parity"} <= set(r[1]["suites_run"])]
    chosen = pick_latest(usable, git, head)
    if chosen is None:
        return not_measured("engine_mismatch", title, "g2-engines·g2-parity를 돌린 보고서가 없다")
    rel, data = chosen
    suites = {s["suite"]: s for s in data.get("suites", []) if s["suite"] in ("g2-engines", "g2-parity")}
    failed = sorted(t for s in suites.values() for t in (s.get("failures") or []) + (s.get("errors") or []))
    state, detail = source_state(data["commit"], head, git)
    return metric("engine_mismatch", title, state,
                  {"failed_tests": len(failed), "tests": failed, "suites": {k: v["status"] for k, v in suites.items()},
                   "tests_run": {k: v.get("tests_run") for k, v in suites.items()}},
                  {"kind": "file", "path": rel, "commit": data["commit"], "date": data["date"], **detail},
                  note="시험 하나가 여러 사례를 세 실행기에서 대조하므로 사례 수가 아니라 실패한 시험 수다")


# ---------------------------------------------------------------- 지금 실행하는 것

def run_command(argv, timeout=COMMAND_TIMEOUT):
    try:
        done = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return None, str(exc)
    return done, None


def build_is_current():
    """make -q로 처리계 빌드가 소스보다 새로운지 본다. (최신 여부, 사유)."""
    done, error = run_command(["make", "-q", "-C", "compiler/prototype", "all"], timeout=120)
    if done is None:
        return None, f"make -q를 실행할 수 없다: {error}"
    return done.returncode == 0, None if done.returncode == 0 else "make -q가 다시 빌드가 필요하다고 답했다"


def registry_metric(head, today, dirty):
    title = "등록되지 않은 시험 파일"
    registry = load_module("salus_suite_registry_for_quality", ROOT / "tests/verify/test_suite_registry.py")
    try:
        report = registry.probe_stages()
    except (AssertionError, OSError, ValueError, subprocess.TimeoutExpired) as exc:
        return not_measured("unregistered_suites", title, f"full_stages()를 읽지 못했다: {exc}"), None
    missing, both, stale, blank = registry.registry_problems(
        registry.suite_files(ROOT), registry.staged_files(report["stages"]), report["excluded"])
    value = {"unregistered": len(missing), "unregistered_files": missing, "staged_and_excluded": both,
             "stale_entries": stale, "blank_reasons": blank, "excluded": report["excluded"]}
    return (metric("unregistered_suites", title, "measured", value,
                   {"kind": "command", "command": "tests/verify/test_suite_registry.py의 검사", "commit": head,
                    "date": today.isoformat(), **({"dirty": dirty} if dirty else {})}),
            [stage[0] for stage in report["stages"]])


# 문서 예제의 모집단이다. doccheck가 시제품으로 검사하는 항목을 출처별로 나눈다(합계만 보면 무엇의 통과인지 드러나지
# 않는다).
DOC_POPULATIONS = (("design", "README·설계 문서의 코드 블록"), ("examples", "examples/의 예제 파일"),
                   ("guide", "안내서(docs/guide)의 예제"))


# 진단 불일치는 문서의 표지와 시제품의 진단이 어긋난 블록이다. 요약에서 빠지면 그 어긋남이 품질 지표에서 사라진다.
DOC_STATUS_LABEL = {"accepted": "통과", "expected-errors": "기대 진단 일치", "blocked": "차단",
                    "diagnostic-mismatch": "진단 불일치", "deferred": "유보"}


def doc_population(path):
    if path.startswith("docs/guide/"):
        return "guide"
    if path.startswith("examples/"):
        return "examples"
    return "design"


def parse_command_json(stdout, label):
    try:
        data = json.loads(stdout)
    except ValueError as exc:
        raise QualityError(f"{label}의 출력이 JSON이 아니다: {exc}") from None
    if not isinstance(data, dict):
        raise QualityError(f"{label}의 출력이 JSON 객체가 아니다")
    return data


def doc_examples_metric(head, today, dirty, current):
    title = "문서 예제의 통과·차단·유보"
    command = f"python3 -B tools/doccheck/check.py --compiler {SALUS} --json"
    salus = ROOT / SALUS
    if not salus.is_file():
        return not_measured("doc_examples", title, f"{SALUS}가 없다(make -C compiler/prototype)")
    done, error = run_command([sys.executable, "-B", "tools/doccheck/check.py", "--compiler", SALUS, "--json"])
    if done is None or not done.stdout.strip().startswith("{"):
        return not_measured("doc_examples", title, f"doccheck가 JSON을 내지 않았다: {error or done.stderr[-300:]}")
    data = parse_command_json(done.stdout, "doccheck --json")
    if done.returncode not in (0, 1):
        raise QualityError(f"doccheck --json 종료 코드 {done.returncode}")
    compiler = data.get("compiler")
    if not isinstance(compiler, dict) or not isinstance(compiler.get("statuses"), dict):
        raise QualityError("doccheck --json에 compiler.statuses가 없다")
    statuses = compiler["statuses"]
    items = compiler.get("items")
    if not isinstance(items, list) or not all(isinstance(i, dict) and isinstance(i.get("path"), str)
                                              and isinstance(i.get("status"), str) for i in items):
        raise QualityError("doccheck --json의 compiler.items가 path·status를 가진 항목의 목록이 아니다")
    populations = {key: {"label": label, "total": 0, "statuses": {}} for key, label in DOC_POPULATIONS}
    for item in items:
        group = populations[doc_population(item["path"])]
        group["total"] += 1
        group["statuses"][item["status"]] = group["statuses"].get(item["status"], 0) + 1
    # 설계 초안의 시제품 미지원 항목은 별도로 센다. 문서 자체의 오류(태그·앵커 등)는 따로 남긴다.
    issues = data.get("errors")
    if (not isinstance(issues, list) or bool(issues) != (done.returncode == 1)
            or not all(isinstance(i, dict) and isinstance(i.get("code"), str) for i in issues)):
        raise QualityError("doccheck --json의 오류 목록 형식이나 종료 코드가 잘못됐다")
    other_errors = sum(issue["code"] not in ("compiler-blocked", "compiler-diagnostic-mismatch") for issue in issues)
    value = {"total": compiler.get("total"), "accepted": statuses.get("accepted"), "other_errors": other_errors,
             "expected_errors": statuses.get("expected-errors"), "blocked": statuses.get("blocked"),
             "diagnostic_mismatch": statuses.get("diagnostic-mismatch"), "deferred": statuses.get("deferred"), "statuses": statuses, "populations": populations,
             "expectations": compiler.get("expectations"),
             "claim_candidates": len((data.get("claims") or {}).get("candidates") or [])}
    state, extra = ("measured", {}) if current[0] else ("stale", {"reason": current[1] or "빌드 최신 여부를 알 수 없다"})
    return metric("doc_examples", title, state, value,
                  {"kind": "command", "command": command, "commit": head, "date": today.isoformat(),
                   "compiler_sha256": compiler.get("compiler_sha256"), **({"dirty": dirty} if dirty else {}), **extra})


def acceptance_metric(head, today, dirty, current):
    title = "수용 시나리오"
    command = "python3 -B tools/acceptance.py --json -"
    if not (ROOT / SALUS).is_file():
        return not_measured("acceptance", title, f"{SALUS}가 없다(make -C compiler/prototype)")
    done, error = run_command([sys.executable, "-B", "tools/acceptance.py", "--json", "-"])
    if done is None or not done.stdout.strip().startswith("{"):
        return not_measured("acceptance", title,
                            f"tools/acceptance.py가 보고서를 내지 않았다(종료 코드 {getattr(done, 'returncode', None)}): "
                            f"{error or done.stderr.strip()[-300:]}")
    report = parse_command_json(done.stdout, "tools/acceptance.py --json -")
    try:
        no_evidence = [{"hazard": r["hazard"], "clause": c["number"], "text": c["text"], "reason": c["reason"]}
                       for r in report["clauses"] for c in r["clauses"] if c["status"] == "no_evidence"]
        clauses = [c for r in report["clauses"] for c in r["clauses"]]
        missing = report["controls_without_scenarios"]
        value = {"status": report["status"], "counts": report["counts"], "exit_code": done.returncode,
                 "controls_with_scenarios": sorted(report["ids"]),
                 "controls_without_scenarios": None if missing is None else len(missing),
                 "controls_without_scenarios_ids": missing,
                 "clauses": len(clauses), "clauses_passed": sum(c["status"] == "passed" for c in clauses),
                 "clauses_no_evidence": len(no_evidence), "no_evidence": no_evidence}
    except (KeyError, TypeError) as exc:
        raise QualityError(f"tools/acceptance.py의 보고서 형식이 다르다: {exc!r}") from None
    counts = value["counts"]
    if not isinstance(counts, dict) or any(type(counts.get(k)) is not int or counts[k] < 0
                                          for k in ("executed", "passed", "failed", "undefined", "error", "not_run")):
        raise QualityError("tools/acceptance.py의 시험 수 형식이 틀렸다")
    state, extra = ("measured", {}) if current[0] else ("stale", {"reason": current[1] or "빌드 최신 여부를 알 수 없다"})
    return metric("acceptance", title, state, value,
                  {"kind": "command", "command": command, "commit": head, "date": today.isoformat(),
                   "salus_sha256": report.get("salus_sha256"), **({"dirty": dirty} if dirty else {}), **extra})


def run_verify():
    done, error = run_command([sys.executable, "-IB", "tools/verify.py", "--full", "--json"], timeout=VERIFY_TIMEOUT)
    if done is None or not done.stdout.strip().startswith("{"):
        raise QualityError(f"verify.py --full --json이 JSON을 내지 않았다: {error or done.stderr[-500:]}")
    report = parse_command_json(done.stdout, "verify.py --full --json")
    if done.returncode and report.get("status") == "passed":
        raise QualityError(f"verify.py 종료 코드 {done.returncode}와 passed 결과가 다르다")
    return report


# ---------------------------------------------------------------- 모으기, 비교, 출력

def collect(args, git=None, today=None):
    git = git or Git()
    today = today or date.today()
    head = git.head()
    dirty = git.dirty()
    mutate = load_module("salus_mutate_for_quality", ROOT / "tools/mutate.py")
    metrics = []
    expected_stages = None  # 단계 목록을 읽지 못하면 None으로 남아 도달하지 않은 단계가 측정 없음이 된다
    if args.no_commands:
        metrics.append(not_measured("unregistered_suites", "등록되지 않은 시험 파일", "--no-commands로 실행하지 않았다"))
    else:
        registry, expected_stages = registry_metric(head, today, git.dirty("tests", "review", "tools/verify.py"))
        metrics.append(registry)
    report, rel = None, None
    if args.run_verify:
        report, rel = run_verify(), "--run-verify"
    elif args.verify_json:
        path = Path(args.verify_json)
        rel = path.name if path.is_absolute() or ".." in path.parts else path.as_posix()
        report = read_json(path, rel)
    expected_cases = kinds = None
    if report is not None and (args.gate or args.save_baseline):
        expected_cases, plan = verification_plan()
        kinds = dict(plan)
        if args.no_commands and args.gate and not args.save_baseline:
            expected_stages = [sid for sid, _ in plan]
    metrics.extend(verify_metrics(report, rel, git, head, expected_stages, expected_cases, kinds))
    coverage_data, coverage_rel = None, None
    if getattr(args, "coverage_json", None):
        cov_path = Path(args.coverage_json)
        coverage_rel = cov_path.name if cov_path.is_absolute() or ".." in cov_path.parts else cov_path.as_posix()
        coverage_data = validate_coverage_report(read_json(cov_path, coverage_rel), coverage_rel)
    coverage, reports = coverage_metrics(ROOT, git, head)
    metrics.append(skip_reason_metric(reports, git, head))
    metrics.append(engine_mismatch_from_coverage(reports, git, head))
    metrics.extend(coverage)
    if coverage_data is not None:
        metrics.append(coverage_metric_from_data(
            "coverage_gate", "줄·분기 커버리지(이번 실행)", coverage_rel, coverage_data, git, head
        ))
    metrics.extend(mutation_metrics(ROOT, git, head, mutate))
    metrics.append(anomaly_metric(parse_anomalies(read_document(ROOT, ANOMALIES)), git, today, head, git.dirty(ANOMALIES)))
    metrics.append(claims_metric(parse_claims(read_document(ROOT, CLAIMS)), today, head, git.dirty(CLAIMS)))
    if args.no_commands:
        reason = "--no-commands로 실행하지 않았다"
        metrics.append(not_measured("doc_examples", "문서 예제의 통과·차단·유보", reason))
        metrics.append(not_measured("acceptance", "수용 시나리오", reason))
    else:
        current = build_is_current()
        code_dirty = git.dirty("compiler/prototype", "docs", "examples", "README.md", "tests/acceptance", "tools")
        metrics.append(doc_examples_metric(head, today, code_dirty, current))
        metrics.append(acceptance_metric(head, today, code_dirty, current))
    stages = next((m for m in metrics if m["id"] == "stages" and m["value"]), None)
    unavailable = stages["value"]["unavailable"] if stages else []
    return {"schema": 1, "tool": "tools/quality.py", "date": today.isoformat(), "head": head, "dirty": dirty,
            "clean": not dirty, "partial": bool(unavailable), "unavailable_stages": unavailable,
            "environment": {"platform": f"{platform.system()} {platform.machine()}", "python": platform.python_version()},
            "metrics": metrics}


def flatten(value, prefix=""):
    """비교에 쓸 숫자 잎을 `a.b.c` 키로 모은다. id·file이 있는 사전의 목록은 그 값을 키로 쓴다."""
    out = {}
    if isinstance(value, bool) or value is None:
        return out
    if isinstance(value, (int, float)):
        out[prefix] = value
    elif isinstance(value, dict):
        for key, item in value.items():
            out.update(flatten(item, f"{prefix}.{key}" if prefix else str(key)))
    elif isinstance(value, list):
        for item in value:
            if isinstance(item, dict) and isinstance(item.get("file") or item.get("id"), str):
                name = item.get("file") or item.get("id")
                out.update(flatten({k: v for k, v in item.items() if k not in ("file", "id")}, f"{prefix}[{name}]"))
    return out


def compare(current, previous):
    if not isinstance(previous, dict) or previous.get("tool") != "tools/quality.py" or previous.get("schema") != 1:
        raise QualityError("--compare: tools/quality.py의 schema 1 결과가 아니다")
    if not isinstance(previous.get("metrics"), list) or not all(
            isinstance(m, dict) and isinstance(m.get("id"), str) and "state" in m and "value" in m
            for m in previous["metrics"]):
        raise QualityError("--compare: metrics가 id·state·value를 가진 항목의 목록이 아니다")
    before = {m["id"]: m for m in previous["metrics"]}
    after = {m["id"]: m for m in current["metrics"]}
    changes, states = [], []
    for mid in sorted(set(before) | set(after)):
        old, new = before.get(mid), after.get(mid)
        if old is None or new is None:
            states.append({"id": mid, "before": old and old["state"], "after": new and new["state"]})
            continue
        if old["state"] != new["state"]:
            states.append({"id": mid, "before": old["state"], "after": new["state"]})
        a, b = flatten(old["value"]), flatten(new["value"])
        for key in sorted(set(a) | set(b)):
            if a.get(key) != b.get(key):
                direction = ("added" if key not in a else "removed" if key not in b else
                             "up" if b[key] > a[key] else "down")
                changes.append({"id": mid, "key": key, "before": a.get(key), "after": b.get(key), "direction": direction})
    # 빠진 단계 집합이 다르면 verify에서 오는 값의 차이가 측정 범위의 차이일 수 있다. 판정하지 않고 드러내기만 한다.
    # 빠짐을 기록하기 전의 결과(unavailable_stages 없음)는 빠진 단계가 없는 실행이다(그때의 verify에는 빠짐이 없었다).
    sets = [sorted(u["id"] for u in (r.get("unavailable_stages") or [])) for r in (previous, current)]
    return {"previous_head": previous.get("head"), "previous_date": previous.get("date"), "states": states,
            "changes": changes, "unavailable_stages": {"before": sets[0], "after": sets[1], "same": sets[0] == sets[1]}}


def pct(part):
    return suite_runner.percent_text(part["covered"], part["count"]) + f"({part['covered']}/{part['count']})"


def summary(m):
    """표의 값 칸이다. 측정 없음이면 사유를 쓴다."""
    v = m["value"]
    if m["state"] == "not_measured":
        return f"측정 없음: {m['reason']}"
    mid = m["id"]
    if mid == "stages":
        c = v["counts"]
        reached = ("측정 없음(단계 목록을 읽지 않았다)" if v["not_reached"] is None else len(v["not_reached"]))
        missing = v.get("unavailable") or []
        gone = (f", 빠짐 {len(missing)}(" + ", ".join(u["id"] for u in missing) + ")") if missing else ""
        return (f"통과 {c['passed']} · 실패 {c['failed']} · 오류 {c['error']}{gone}, "
                f"첫 실패 {v['first_non_passed'] or '없음'}, 도달하지 않은 단계 {reached}")
    if mid == "skips_by_stage":
        nonzero = ", ".join(f"{k} {n}" for k, n in v["by_stage"].items() if n)
        return f"합계 {v['total']}" + (f" ({nonzero})" if nonzero else "")
    if mid == "skip_reasons":
        reasons = "; ".join(f"{r} {n}" for r, n in list(v["by_reason"].items())[:4])
        return f"합계 {v['total']}, 사유 {len(v['by_reason'])}종: {reasons}" + (" …" if len(v["by_reason"]) > 4 else "")
    if mid == "unregistered_suites":
        return f"등록 누락 {v['unregistered']}, 제외 목록 {len(v['excluded'])}건(사유 있음), 낡은 항목 {len(v['stale_entries'])}"
    if mid in ("engine_mismatch", "engine_mismatch_verify"):
        return f"실패 시험 {v['failed_tests']}"
    if mid.startswith("coverage_"):
        return f"줄 {pct(v['lines'])}, 분기 {pct(v['branches'])}, 파일 {len(v['files'])}개(대상 밖 {v['not_measured_files']}개)"
    if mid.startswith("mutation_"):
        c, s = v["counts"], v["score"]
        pending = (f", 미판정 {c['pending']}(판정이 끝나지 않은 결과)" if c["pending"] else ", 미판정 0")
        return (f"점수 {suite_runner.percent_text(s['killed'], s['judged'])}({s['killed']}/{s['judged']}), 생존(미처리) "
                f"{v['unprocessed']}, 동치 {v['equivalent']}, 시간 초과 {c['timeout']}, 빌드 실패 {c['build_failed']}, "
                f"실행 오류 {c['error']}{pending}, "
                f"처음 판정 {suite_runner.percent_text(v['baseline']['killed'], v['baseline']['killed'] + v['baseline']['survived'])}")
    if mid == "anomalies":
        sev = ", ".join(f"{k} {n}" for k, n in v["unresolved_by_severity"].items() if n)
        oldest = f"{v['oldest_unresolved_days']}일(추정)" if v["oldest_unresolved_days"] is not None else "측정 없음"
        return (f"미해결 {v['unresolved']}(열림 {v['by_state']['열림']}, 수정 확인 대기 {v['by_state']['수정 확인 대기']}; {sev}), "
                f"가장 오래된 미해결 {oldest}, 환경 제한 {v['by_state']['환경 제한']}, 종결 {v['by_state']['종결']}")
    if mid == "claims":
        return " · ".join(f"{k} {n}" for k, n in v["by_state"].items()) + f" (전체 {v['total']})"
    if mid == "doc_examples":
        groups = " + ".join(f"{g['label']} {g['total']}" for g in (v.get("populations") or {}).values())
        # 요약에 더하기 전에 저장한 결과에는 새 키가 없지만 상태별 수(statuses)에는 측정한 값이 있다. 그 값을 읽고,
        # 그것도 없을 때만 기록 없음으로 적는다. 측정한 0을 측정하지 않은 것처럼 적지 않는다.
        mismatch = v.get("diagnostic_mismatch")
        if mismatch is None:
            mismatch = (v.get("statuses") or {}).get("diagnostic-mismatch")
        if mismatch is None:
            mismatch = "기록 없음"
        return (f"통과 {v['accepted']}, 기대 진단 일치 {v['expected_errors']}, 차단 {v['blocked']}, "
                f"진단 불일치 {mismatch}, 유보 {v['deferred']} "
                f"(전체 {v['total']}" + (f" = {groups}" if groups else "") + ")")
    if mid == "sanitizer":
        return ", ".join(f"{k} {s}" for k, s in v["stages"].items()) + f", 지적 {sum(v['findings'].values())}"
    if mid == "acceptance":
        c = v["counts"]
        return (f"통과 {c['passed']} · 실패 {c['failed']} · 정의되지 않음 {c['undefined']} · 오류 {c['error']} · "
                f"미실행 {c['not_run']}, 구절 "
                f"{v['clauses']} 중 근거 없음 {v['clauses_no_evidence']}, 시나리오가 없는 통제 "
                f"{'측정 없음(부분 실행)' if v['controls_without_scenarios'] is None else v['controls_without_scenarios']}")
    return json.dumps(v, ensure_ascii=False)[:200]


def source_text(m):
    s = m.get("source")
    if not s:
        return "-"
    where = f"`{s.get('path') or s.get('command')}`"
    parts = [where, short(s.get("commit")) or "커밋 없음", s.get("date") or "날짜 없음"]
    if s.get("commits_behind") is not None:
        parts.append(f"HEAD보다 커밋 {s['commits_behind']}개 이전")
    if s.get("source_changed"):
        parts.append("대상 소스가 바뀜")
    if s.get("reason"):
        parts.append(s["reason"])
    if s.get("dirty"):
        parts.append(f"커밋 전 변경 {len(s['dirty'])}건")
    return ", ".join(parts)


def render(result, comparison=None):
    where = (f"HEAD `{short(result['head'])}`, 커밋 전 변경 0건" if not result["dirty"] else
             f"HEAD `{short(result['head'])}`의 작업 트리(커밋 전 변경 {len(result['dirty'])}건 포함. 이 커밋 자체의 측정이 "
             "아니다)")
    out = [f"# 처리계 품질 지표 ({result['date']})", "",
           f"{where}. 임계값 판정은 하지 않는다. "
           "상태: 측정(출처 커밋이 HEAD), 낡음(출처가 HEAD보다 오래됐거나 대상이 바뀌었다), 측정 없음(출처가 없다).", ""]
    missing = result.get("unavailable_stages") or []
    if missing:
        out += [f"부분 측정: 빠진 단계 {len(missing)}개(" + ", ".join(u["id"] for u in missing) + "). verify 실행에서 "
                "도구 부재로 뺀 단계이며 그 단계에서 오는 지표는 측정 없음이다. 다른 측정과는 빠진 단계 집합이 같을 때만 "
                "비교한다.", "", "| 빠진 단계 | 사유 |", "|---|---|"]
        out += [f"| {u['id']} | {(u.get('reason') or '사유 없음').replace('|', '/')} |" for u in missing]
        out.append("")
    out += ["| 지표 | 값 | 출처(파일·명령, 커밋, 날짜) | 상태 |", "|---|---|---|---|"]
    for m in result["metrics"]:
        cell = summary(m).replace("|", "\\|")
        out.append(f"| {m['title']} | {cell} | {source_text(m).replace('|', '/')} | {STATE_LABEL[m['state']]} |")
    for m in result["metrics"]:
        if m["id"].startswith("coverage_") and m["value"]:
            out += ["", f"## {m['title']}: 파일별", "", "| 파일 | 줄 | 분기 |", "|---|---|---|"]
            out += [f"| `{f['file']}` | {pct(f['lines'])} | {pct(f['branches'])} |" for f in m["value"]["files"]]
        if m["id"] == "anomalies":
            out += ["", "## 미해결 이상", "", "| ID | 상태 | 심각도 | 접수일 | 나이(일) | 접수일의 근거 |", "|---|---|---|---|---|---|"]
            out += [f"| {i['id']} | {i['state']} | {i['severity']} | {i['intake'] or '측정 없음'} | "
                    f"{i['age_days'] if i['age_days'] is not None else '측정 없음'} | {i['intake_basis']} |"
                    for i in m["value"]["items"]]
        if m["id"] == "doc_examples" and m["value"] and m["value"].get("populations"):
            names = sorted({s for g in m["value"]["populations"].values() for s in g["statuses"]},
                           key=lambda s: (list(DOC_STATUS_LABEL).index(s) if s in DOC_STATUS_LABEL else 99, s))
            out += ["", "## 문서 예제의 모집단", "", "| 모집단 | 전체 | " + " | ".join(DOC_STATUS_LABEL.get(s, s) for s in names) + " |",
                    "|---|---|" + "---|" * len(names)]
            out += [f"| {g['label']} | {g['total']} | " + " | ".join(str(g["statuses"].get(s, 0)) for s in names) + " |"
                    for g in m["value"]["populations"].values()]
        if m["id"] == "acceptance" and m["value"] and m["value"]["no_evidence"]:
            out += ["", "## 수용 시나리오의 근거 없음 구절", "", "| 통제 | 구절 | 사유 |", "|---|---|---|"]
            out += [f"| {n['hazard']} | {n['clause']}. {n['text']} | {n['reason']} |" for n in m["value"]["no_evidence"]]
    if comparison:
        out += ["", f"## 이전 결과와 비교({short(comparison['previous_head'])}, {comparison['previous_date']})", ""]
        sets = comparison.get("unavailable_stages")
        if sets and not sets["same"]:
            out.append(f"- 빠진 단계 집합이 다르다(이전: {', '.join(sets['before']) or '없음'}, 지금: "
                       f"{', '.join(sets['after']) or '없음'}). verify에서 오는 지표의 차이는 측정 범위의 차이일 수 있다")
        if not comparison["states"] and not comparison["changes"]:
            out.append("바뀐 값이 없다.")
        for s in comparison["states"]:
            out.append(f"- 상태: {s['id']} {STATE_LABEL.get(s['before'], s['before'] or '없음')} → "
                       f"{STATE_LABEL.get(s['after'], s['after'] or '없음')}")
        label = {"up": "오름", "down": "내림", "added": "새로 생김", "removed": "사라짐"}
        for c in comparison["changes"]:
            out.append(f"- {label[c['direction']]}: {c['id']} `{c['key']}` {c['before']} → {c['after']}")
    return "\n".join(out) + "\n"


def baseline_problems(result):
    """기준선으로 저장할 수 없는 사유의 목록이다. 비어 있으면 저장할 수 있다."""
    problems = []
    if result["dirty"]:
        problems.append(f"작업 트리에 커밋 전 변경이 {len(result['dirty'])}건 있다(파일 이름의 커밋과 측정한 내용이 달라진다)")
    stages = next((m for m in result["metrics"] if m["id"] == "stages"), None)
    if stages is None or stages["state"] != "measured":
        problems.append("HEAD에서 낸 verify.py --full --json 결과가 없다(--verify-json 또는 --run-verify)")
    else:
        value = stages["value"]
        counts = value.get("counts") or {}
        unavailable = value.get("unavailable") or []
        # 손으로 고친 결과도 거른다. first_non_passed는 passed·unavailable 밖의 상태(모르는 상태 포함)를 잡고,
        # not_reached는 verify.py의 단계 정의(full_stages)와 대조해 잘라 낸 단계 목록을 잡는다.
        not_reached = value.get("not_reached")
        if (value["status"] not in ("passed", "incomplete") or counts.get("failed") or counts.get("error")
                or value.get("first_non_passed") or value.get("first_failed_case")):
            problems.append(f"verify 결과가 통과가 아니다(첫 실패 {value['first_non_passed']}). 환경 제한으로 실패한 "
                            "verify 실행은 기준선 측정으로 세지 않는다. 처리계 결함으로 실패했다면 --json으로 따로 남기고 "
                            "사유를 적는다. 도구가 없어 돌 수 없는 단계는 verify.py --allow-missing-tool 도구=사유로 뺀다")
        elif not_reached is None:
            problems.append("verify.py의 단계 정의를 읽지 못해 verify 결과의 단계 목록이 온전한지 대조하지 못했다"
                            "(--no-commands로 실행했거나 단계 정의를 읽는 데 실패했다. 앞의 경우 기준선을 저장하지 않는다)")
        elif not_reached:
            problems.append("verify 결과에 verify.py의 단계 정의에 있는 단계가 빠져 있다: " + ", ".join(not_reached))
        elif value.get("plan_matches") is False:
            problems.append("verify 결과의 빌드 및 시험 단계 순서가 단계 정의와 다르다")
        elif value.get("cases_match") is False:
            problems.append("verify 결과의 검수 사례 목록이 정의와 다르다")
        elif value.get("invalid_counts") or (value.get("reported_omissions") and not unavailable):
            problems.append("verify 결과의 실행 건수 또는 빠진 단계 요약이 통과 상태와 맞지 않는다")
        elif [u for u in unavailable if not (u.get("reason") or "").strip()]:
            problems.append("빠진 단계 가운데 사유가 기록되지 않은 것이 있다: "
                            + ", ".join(u["id"] for u in unavailable if not (u.get("reason") or "").strip()))
        elif (value["status"] == "incomplete") != bool(unavailable):
            problems.append(f"verify 결과의 status({value['status']})와 빠진 단계 목록({len(unavailable)}개)이 맞지 않는다")
    return problems


def parse_file_threshold(spec, flag):
    """FILE=PCT 인수를 (파일 이름, 임계값)으로 읽는다."""
    target, sep, raw = spec.partition("=")
    target = target.strip()
    if not sep or not target or not raw.strip():
        raise QualityError(f"{flag}: FILE=PCT 형식이어야 한다: {spec!r}")
    try:
        pct = float(raw.strip())
    except ValueError:
        raise QualityError(f"{flag}: 0에서 100 사이의 숫자여야 한다: {spec!r}") from None
    if not math.isfinite(pct) or pct < 0.0 or pct > 100.0:
        raise QualityError(f"{flag}: 0에서 100 사이의 숫자여야 한다: {spec!r}")
    return target, pct


def gate_problems(result, *, commands, verify_requested,
                  coverage_requested=False, min_line_coverage=None, min_branch_coverage=None,
                  require_full_tcb=False, min_file_lines=(), min_file_branches=()):
    """이번에 시킨 검사만 판정한다. 과거 측정치에 임계값을 적용하지 않는다."""
    problems = []
    metrics = {m["id"]: m for m in result["metrics"]}

    def current(mid):
        metric = metrics[mid]
        if metric["state"] != "measured":
            problems.append(f"{mid}: {metric['state']}")
            return None
        return metric["value"]

    if commands:
        registry = current("unregistered_suites")
        if registry is not None:
            for key in ("unregistered_files", "staged_and_excluded", "stale_entries", "blank_reasons"):
                if registry[key]:
                    problems.append(f"{key}: " + ", ".join(registry[key]))
        docs = current("doc_examples")
        if docs is not None:
            guide = docs["populations"]["guide"]
            if (docs["other_errors"] or not guide["total"]
                    or set(guide["statuses"]) - {"accepted", "expected-errors"}):
                problems.append("doc_examples: 문서 검사 또는 안내서 예제 실패")
        acceptance = current("acceptance")
        if acceptance is not None:
            counts = acceptance["counts"]
            if (acceptance["status"] != "passed" or acceptance["exit_code"] != 0
                    or not counts["executed"] or counts["executed"] != counts["passed"]
                    or counts["failed"] or counts["undefined"] or counts["error"]):
                problems.append(f"acceptance: {acceptance['status']}, {counts}")

    if verify_requested:
        stages = current("stages")
        if stages is not None:
            if (stages["status"] != "passed" or stages["first_non_passed"] or stages["unavailable"]
                    or stages["reported_omissions"] or stages["invalid_counts"]
                    or stages["first_failed_case"] or not stages["cases_match"] or not stages["plan_matches"]):
                failure = (stages["first_non_passed"] or stages["first_failed_case"]
                           or ", ".join(stages["invalid_counts"]) or "단계·사례 목록 확인 필요")
                problems.append(f"verify: {stages['status']}, {failure}")
            sanitizer = metrics["sanitizer"]["value"]
            if sanitizer and any(sanitizer["findings"].values()):
                problems.append("sanitizer: 지적 있음")

    if coverage_requested:
        cov = current("coverage_gate")
        if cov is not None:
            lines = cov["lines"]
            branches = cov["branches"]
            if lines["count"] <= 0 or not (0 < lines["covered"] <= lines["count"]):
                problems.append("coverage_gate: invalid or zero covered lines")
            else:
                if min_line_coverage is not None and (lines["percent"] is None or lines["percent"] < min_line_coverage):
                    problems.append(f"coverage_gate: line coverage {lines['percent']}% < {min_line_coverage}%")
                if min_branch_coverage is not None and (
                    branches["count"] <= 0 or branches["percent"] is None or branches["percent"] < min_branch_coverage
                ):
                    problems.append(f"coverage_gate: branch coverage {branches['percent']}% < {min_branch_coverage}%")
            if require_full_tcb:
                omitted_sources = [p for p in (cov.get("not_measured_paths") or [])
                                   if p.endswith(".cpp") or p.endswith(".c")]
                if omitted_sources:
                    problems.append("coverage_gate: unmeasured TCB sources: " + ", ".join(omitted_sources))
                if cov.get("shims_status") != "passed":
                    problems.append(f"coverage_gate: C99 shims not measured (shims_status={cov.get('shims_status')})")
                else:
                    measured_files = [row["file"] for row in cov["files"] if row["lines"]["count"] > 0]
                    for family, prefixes in REQUIRED_C99_SHIM_FAMILIES:
                        if not any(f.startswith(prefixes) for f in measured_files):
                            problems.append(f"coverage_gate: missing C99 shim family {family}")
            for kind, thresholds in (("lines", min_file_lines), ("branches", min_file_branches)):
                label = "line" if kind == "lines" else "branch"
                for target, min_pct in thresholds:
                    matches = [row for row in cov["files"]
                               if row["file"] == target or Path(row["file"]).name == target]
                    if not matches:
                        problems.append(f"coverage_gate: missing file {target}")
                    elif len(matches) > 1:
                        problems.append(f"coverage_gate: ambiguous file {target}")
                    else:
                        row = matches[0]
                        part = row[kind]
                        if part["count"] <= 0 or part["percent"] is None or part["percent"] < min_pct:
                            problems.append(
                                f"coverage_gate: {row['file']} {label} coverage {part['percent']}% < {min_pct}%"
                            )
    return problems


def check_output_paths(inputs, outputs):
    for i, path in enumerate(outputs):
        for other in inputs + outputs[:i]:
            if path.resolve() == other.resolve() or (path.exists() and other.exists() and path.samefile(other)):
                raise QualityError(f"입출력 파일 경로가 겹친다: {path}")


def main(argv=None):
    ap = argparse.ArgumentParser(description="처리계 품질 지표를 모은다. 종료 코드: 0 완료, 1 검사 실패, 2 도구·입력 문제.")
    ap.add_argument("--json", metavar="경로", help="JSON 결과를 쓴다. -면 표준 출력에 JSON만 쓴다")
    ap.add_argument("--markdown", metavar="경로", help="Markdown 표를 파일로도 쓴다")
    group = ap.add_mutually_exclusive_group()
    group.add_argument("--verify-json", metavar="파일", help="python3 -IB tools/verify.py --full --json의 결과 파일")
    group.add_argument("--run-verify", action="store_true", help="verify.py --full --json을 지금 실행한다(오래 걸린다)")
    ap.add_argument("--coverage-json", metavar="파일", help="이번 실행의 tools/coverage.py --json 결과 파일")
    ap.add_argument("--min-line-coverage", type=float, metavar="PCT",
                    help="--gate에서 --coverage-json의 최소 줄 커버리지(%%)를 검사한다")
    ap.add_argument("--min-branch-coverage", type=float, metavar="PCT",
                    help="--gate에서 --coverage-json의 최소 분기 커버리지(%%)를 검사한다")
    ap.add_argument("--require-full-tcb", action="store_true",
                    help="--gate에서 --coverage-json에 누락된 .cpp/.c 소스가 0건이고 5개 C99 심이 모두 포함되었는지 검사한다")
    ap.add_argument("--min-file-line", action="append", default=[], metavar="FILE=PCT",
                    help="--gate에서 지정한 파일의 최소 줄 커버리지(%%)를 검사한다(반복 가능)")
    ap.add_argument("--min-file-branch", action="append", default=[], metavar="FILE=PCT",
                    help="--gate에서 지정한 파일의 최소 분기 커버리지(%%)를 검사한다(반복 가능)")
    ap.add_argument("--compare", metavar="이전.json", help="이전 결과와 비교해 오른 값·내린 값·상태 변화를 보여 준다")
    ap.add_argument("--no-commands", action="store_true",
                    help="doccheck, 수용 시나리오, 시험 파일 등록 검사를 실행하지 않는다(그 지표는 측정 없음)")
    ap.add_argument("--date", type=date.fromisoformat, help="측정일(기본 오늘). 이상 나이의 기준이다")
    ap.add_argument("--gate", action="store_true",
                    help="등록·문서·수용 검사와 명시한 전체 회귀를 판정한다. 실패하면 종료 코드 1을 반환한다")
    ap.add_argument("--format", choices=["text", "json"], default="text",
                    help="출력 형식 선택 (text 또는 json)")
    ap.add_argument("--save-baseline", action="store_true",
                    help=f"{BASELINE_DIR}/quality-<HEAD 7자리>.json·.md로 저장한다. 깨끗한 작업 트리이고 HEAD의 verify "
                         "결과에 실패·오류가 없고 단계 목록이 verify.py의 단계 정의와 맞으며 빠진 단계마다 사유가 "
                         "있을 때만 받는다(아니면 종료 코드 2). "
                         "빠진 단계가 있으면 부분 기준선으로 표 머리와 JSON에 남긴다")
    args = ap.parse_args(argv)
    outputs = [Path(p) for p in (None if args.json == "-" else args.json, args.markdown) if p]
    inputs = [Path(p) for p in (args.verify_json, args.coverage_json, args.compare) if p]
    try:
        if (args.min_line_coverage is not None or args.min_branch_coverage is not None
                or args.require_full_tcb or args.min_file_line or args.min_file_branch) and not args.coverage_json:
            raise QualityError("--min-line-coverage·--min-branch-coverage·--require-full-tcb·"
                               "--min-file-line·--min-file-branch는 --coverage-json과 함께 써야 한다")
        for flag, val in (("--min-line-coverage", args.min_line_coverage),
                          ("--min-branch-coverage", args.min_branch_coverage)):
            if val is not None and (not math.isfinite(val) or val < 0.0 or val > 100.0):
                raise QualityError(f"{flag}: 0에서 100 사이의 숫자여야 한다")
        min_file_lines = [parse_file_threshold(spec, "--min-file-line") for spec in args.min_file_line]
        min_file_branches = [parse_file_threshold(spec, "--min-file-branch") for spec in args.min_file_branch]
        check_output_paths(inputs, outputs)
        result = collect(args, today=args.date)
        if args.save_baseline:
            stem = ROOT / BASELINE_DIR / f"quality-{short(result['head'])}"
            targets = [stem.with_suffix(".json"), stem.with_suffix(".md")]
            check_output_paths(inputs + outputs, targets)
        comparison = None
        if args.compare:
            comparison = compare(result, read_json(args.compare, Path(args.compare).name))
            result["comparison"] = comparison
    except (OSError, QualityError) as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    text = json.dumps(result, ensure_ascii=False, indent=1) + "\n"
    markdown = render(result, comparison)
    failing = []
    if args.gate:
        failing = gate_problems(
            result,
            commands=not args.no_commands,
            verify_requested=args.run_verify or args.verify_json is not None,
            coverage_requested=args.coverage_json is not None,
            min_line_coverage=args.min_line_coverage,
            min_branch_coverage=args.min_branch_coverage,
            require_full_tcb=args.require_full_tcb,
            min_file_lines=min_file_lines,
            min_file_branches=min_file_branches,
        )
    if args.save_baseline and not failing:
        problems = baseline_problems(result)
        problems += [f"{target.relative_to(ROOT).as_posix()}가 이미 있다(기준선 기록은 덮어쓰지 않는다)"
                     for target in targets if target.exists()]
        if problems:
            print("오류: 기준선으로 저장하지 않았다: " + "; ".join(problems), file=sys.stderr)
            return 2
    sys.stdout.write(text if args.json == "-" or args.format == "json" else markdown)
    try:
        if args.json and args.json != "-":
            Path(args.json).write_text(text, encoding="utf-8")
        if args.markdown:
            Path(args.markdown).write_text(markdown, encoding="utf-8")
        if args.save_baseline and not failing:
            targets[0].write_text(text, encoding="utf-8")
            targets[1].write_text(markdown, encoding="utf-8")
            print(f"기준선을 저장했다: {', '.join(t.relative_to(ROOT).as_posix() for t in targets)}", file=sys.stderr)
    except OSError as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    if failing:
        print("QUALITY GATE FAILED: " + ", ".join(failing), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
