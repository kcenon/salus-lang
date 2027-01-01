"""tools/quality.py(처리계 품질 지표 수집)의 파서, 출처 표시, 형식 오류 거부, 비교를 시험한다.

실제 측정(커버리지, 변이, 전체 회귀)은 돌리지 않는다. 임시 디렉터리의 가짜 결과 파일과 가짜 git을 쓴다. 사례마다 그 사례가
없으면 놓칠 결함을 주석으로 적었다.
"""
import importlib.util
import io
import json
import os
from contextlib import redirect_stderr, redirect_stdout
from datetime import date
from pathlib import Path
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.path.insert(0, str(path.parent))
    try:
        spec.loader.exec_module(module)
    finally:
        sys.path.remove(str(path.parent))
    return module


quality = load("salus_quality_tool", ROOT / "tools/quality.py")
mutate = quality.load_module("salus_mutate_for_quality_test", ROOT / "tools/mutate.py")
HEAD = "c" * 40
OLD = "a" * 40


class FakeGit:
    def __init__(self, behind=None, intake=None):
        self.behind = behind or {}
        self.intake = intake or {}

    def head(self):
        return HEAD

    def dirty(self, *paths):
        return []

    def commits_between(self, older, newer):
        return self.behind.get(older)

    def first_commit_adding(self, needle, path):
        return self.intake.get(needle)


ANOMALIES = """\
# 이상 목록

| 첫 낱말 | 뜻 |
| --- | --- |
| 열림 | 수정 전 |

| ID | 대상과 확인된 영향 | 심각도 | 상태와 근거 |
| --- | --- | --- | --- |
| ANO-001 | 빌드 실패 | 미분류(사유) | 수정 확인 대기. `abc`에서 고쳤다 |
| ANO-002 | 관측 | 높음 | 열림. 원인 미확인 |
| ANO-003 | 환경 | 미분류(사유) | 환경 제한. 처리계 결함이 아니다 |
| ANO-004 | 고침 | 치명, 잠정 | 종결. 기록 있음 |

뒤 문단이다.
"""


class Documents(unittest.TestCase):
    def test_anomaly_rows_states_and_ages(self):
        # 상태 첫 낱말 넷과 심각도를 읽고, 미해결(열림 + 수정 확인 대기)만 나이를 잰다. 접수일은 git 추정이며 그렇게
        # 표시해야 한다. 커밋을 찾지 못한 행의 나이를 0이나 오늘로 채우는 구현을 구별한다.
        rows = quality.parse_anomalies(ANOMALIES)
        self.assertEqual([(r["id"], r["state"], r["severity"]) for r in rows],
                         [("ANO-001", "수정 확인 대기", "미분류"), ("ANO-002", "열림", "높음"),
                          ("ANO-003", "환경 제한", "미분류"), ("ANO-004", "종결", "치명")])
        git = FakeGit(intake={"| ANO-001 |": ("1111111", "2026-11-20")})
        m = quality.anomaly_metric(rows, git, date(2026, 11, 27), HEAD, [])
        v = m["value"]
        self.assertEqual((v["total"], v["unresolved"]), (4, 2))
        self.assertEqual(v["by_state"], {"열림": 1, "수정 확인 대기": 1, "종결": 1, "환경 제한": 1})
        self.assertEqual(v["unresolved_by_severity"]["높음"], 1)
        first, second = v["items"]
        self.assertEqual((first["intake"], first["age_days"]), ("2026-11-20", 7))
        self.assertTrue(first["intake_basis"].startswith("추정"))
        self.assertEqual((second["intake"], second["age_days"]), (None, None))
        self.assertTrue(second["intake_basis"].startswith("측정 없음"))
        self.assertEqual(v["oldest_unresolved_days"], 7)

    def test_malformed_anomaly_tables_are_rejected_not_partly_counted(self):
        # 형식이 어긋난 행을 건너뛰고 나머지만 세면 미해결 건수가 조용히 줄어든다. 모두 오류여야 한다.
        bad = {
            "상태 첫 낱말": ANOMALIES.replace("열림. 원인 미확인", "조사 중. 원인 미확인"),
            "열림표": ANOMALIES.replace("열림. 원인 미확인", "열림표 원인"),
            "심각도": ANOMALIES.replace("| 높음 |", "| 매우 높음 |"),
            "칸": ANOMALIES.replace("| ANO-002 | 관측 | 높음 |", "| ANO-002 | 관측 |"),
            "두 번": ANOMALIES.replace("ANO-003", "ANO-002"),
            "형식": ANOMALIES.replace("ANO-004", "ANO-4"),
            "표 밖": ANOMALIES + "\n| ANO-009 | 떨어진 행 | 높음 | 열림 |\n",
            "구분 줄": ANOMALIES.replace("| ID | 대상과 확인된 영향 | 심각도 | 상태와 근거 |\n| --- | --- | --- | --- |\n",
                                       "| ID | 대상과 확인된 영향 | 심각도 | 상태와 근거 |\n"),
            "머리 줄": ANOMALIES.replace("상태와 근거", "상태"),
        }
        for label, text in bad.items():
            with self.subTest(label), self.assertRaises(quality.QualityError):
                quality.parse_anomalies(text)

    def test_claim_states(self):
        # 상태 열의 첫 낱말로 분포를 센다. 괄호 안의 범위 설명은 상태가 아니다. 모르는 상태는 오류다(거둔 항목의 표기가
        # 정해지면 CLAIM_STATES에 더한다).
        header = ("| ID | 구분 | 주장 | 조건과 한계 | 검증 수단 | 시험할 수 있는 단계 | 상태(상한) | 선언 위치 |\n"
                  "|---|---|---|---|---|---|---|---|\n")
        rows = ("| CL-01 | 보장 | a | b | c | P1a | 시험함(범위: x) | 02 2.8 |\n"
                "| CL-02 | 목표 | a | b | c | P2 | 설계만 | 02 2.8 |\n"
                "| CL-03 | 보장 | a | b | c | P2 | 설계만(상한: 시험함) | 02 2.8 |\n")
        parsed = quality.parse_claims(header + rows)
        m = quality.claims_metric(parsed, date(2026, 11, 27), HEAD, [])
        self.assertEqual(m["value"]["by_state"], {"설계만": 2, "시험함": 1, "증거 있음": 0})
        self.assertEqual(m["value"]["by_kind"], {"보장": 2, "목표": 1})
        with self.assertRaises(quality.QualityError):
            quality.parse_claims(header + rows.replace("설계만 |", "거둠 |"))
        with self.assertRaises(quality.QualityError):
            quality.parse_claims(header + "| CL-04 | 보장 | a | b |\n")

    def test_real_documents_parse(self):
        # 저장소의 실제 문서가 지금의 형식 규칙을 만족하는지 본다(문서 형식이 바뀌면 이 도구도 함께 고친다).
        self.assertTrue(quality.parse_anomalies((ROOT / quality.ANOMALIES).read_text(encoding="utf-8")))
        self.assertTrue(quality.parse_claims((ROOT / quality.CLAIMS).read_text(encoding="utf-8")))


    def test_missing_documents_are_input_errors_not_tracebacks(self):
        # 이상 목록이 없을 때 트레이스백(종료 코드 1)이 나면 "도구·입력 문제는 2"라는 종료 코드 규약이 깨진다.
        with tempfile.TemporaryDirectory(prefix="salus-quality-test-") as tmp:
            with self.assertRaises(quality.QualityError) as raised:
                quality.read_document(tmp, quality.ANOMALIES)
            self.assertIn("docs/anomalies.md: 읽을 수 없다", str(raised.exception))


def coverage_report(commit, suites, covered=50, status="passed", day="2026-11-27"):
    return {"schema": 1, "tool": "tools/coverage.py", "commit": commit, "date": day, "dirty": [], "status": status,
            "suites_run": suites, "excluded_tests": [],
            "suites": [{"suite": s, "status": "passed", "failures": [], "errors": [], "tests_run": 3,
                        "skipped": [["T.test_a", "도구 없음"]] if s == "cli" else []} for s in suites],
            "totals": {"lines": {"count": 100, "covered": covered, "percent": covered},
                       "branches": {"count": 10, "covered": 5, "percent": 50.0}},
            "files": [{"file": "a.cpp", "lines": {"count": 100, "covered": covered}, "branches": {"count": 10, "covered": 5}}],
            "not_measured": []}


class ResultFiles(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="salus-quality-test-")
        self.root = Path(self.tmp.name)
        (self.root / "review/quality").mkdir(parents=True)
        (self.root / "review/mutation").mkdir(parents=True)
        (self.root / "compiler/prototype").mkdir(parents=True)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, rel, data):
        (self.root / rel).write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")

    def test_coverage_states_measured_stale_and_not_measured(self):
        # HEAD에서 잰 보고서는 측정, 이전 커밋의 보고서는 낡음(사이 커밋 수와 함께), 보고서가 없는 묶음 집합은 0%가
        # 아니라 측정 없음이어야 한다. 실패한 측정의 수치를 쓰지 않는지도 본다.
        self.write("review/quality/coverage-old-default.json", coverage_report(OLD, ["unit"], covered=40, day="2026-11-20"))
        self.write("review/quality/coverage-new-default.json", coverage_report(HEAD, ["unit"], covered=60))
        metrics, _ = quality.coverage_metrics(self.root, FakeGit(behind={OLD: 3}), HEAD)
        by_id = {m["id"]: m for m in metrics}
        default = by_id["coverage_default"]
        self.assertEqual((default["state"], default["value"]["lines"]["covered"]), ("measured", 60))
        self.assertEqual(default["source"]["path"], "review/quality/coverage-new-default.json")
        self.assertEqual(by_id["coverage_with_cli"]["state"], "not_measured")
        self.assertIsNone(by_id["coverage_with_cli"]["value"])
        (self.root / "review/quality/coverage-new-default.json").unlink()
        metrics, _ = quality.coverage_metrics(self.root, FakeGit(behind={OLD: 3}), HEAD)
        default = {m["id"]: m for m in metrics}["coverage_default"]
        self.assertEqual((default["state"], default["source"]["commits_behind"]), ("stale", 3))
        self.write("review/quality/coverage-old-default.json", coverage_report(OLD, ["unit"], status="failed"))
        metrics, _ = quality.coverage_metrics(self.root, FakeGit(behind={OLD: 3}), HEAD)
        self.assertEqual({m["id"]: m for m in metrics}["coverage_default"]["state"], "not_measured")

    def test_malformed_result_files_are_rejected(self):
        broken = coverage_report(HEAD, ["unit"])
        del broken["totals"]
        self.write("review/quality/coverage-x.json", broken)
        with self.assertRaises(quality.QualityError):
            quality.coverage_metrics(self.root, FakeGit(), HEAD)
        (self.root / "review/quality/coverage-x.json").write_text("{", encoding="utf-8")
        with self.assertRaises(quality.QualityError):
            quality.coverage_metrics(self.root, FakeGit(), HEAD)
        (self.root / "review/quality/coverage-x.json").unlink()
        self.write("review/mutation/a.json", {"schema": 1, "tool": "tools/mutate.py", "file": "a.cpp"})
        with self.assertRaises(quality.QualityError):
            quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)

    def test_coverage_entries_without_branches_or_suites_are_rejected(self):
        # files[]에 branches가 없거나 suites 항목에 이름이 없으면 KeyError 트레이스백이 났다. 형식 오류(2)여야 한다.
        bad = {"files[0](a.cpp).branches": lambda r: r["files"][0].pop("branches"),
               "suites": lambda r: r["suites"][0].pop("suite"),
               "files가 목록": lambda r: r.update(files={"a.cpp": {}})}
        for expected, change in bad.items():
            with self.subTest(expected):
                report = coverage_report(HEAD, ["unit"])
                change(report)
                self.write("review/quality/coverage-x.json", report)
                with self.assertRaises(quality.QualityError) as raised:
                    quality.coverage_metrics(self.root, FakeGit(), HEAD)
                self.assertIn(expected, str(raised.exception))

    def test_skip_reasons_and_engine_mismatch_come_from_suite_reports(self):
        self.write("review/quality/coverage-c.json", coverage_report(HEAD, ["unit", "g2-engines", "g2-parity", "cli"]))
        _, reports = quality.coverage_metrics(self.root, FakeGit(), HEAD)
        skips = quality.skip_reason_metric(reports, FakeGit(), HEAD)
        self.assertEqual(skips["value"]["by_reason"], {"도구 없음": 1})
        self.assertEqual(skips["value"]["by_suite"]["cli"], 1)
        mismatch = quality.engine_mismatch_from_coverage(reports, FakeGit(), HEAD)
        self.assertEqual((mismatch["state"], mismatch["value"]["failed_tests"]), ("measured", 0))

    def mutation_file(self, source="int f() { return a < b; }\n", **extra):
        (self.root / "compiler/prototype/a.cpp").write_text(source, encoding="utf-8")
        digest = mutate.sha256(source.encode())
        mutants = [
            {"id": "a.cpp:1:1:lt-le", "status": "killed"},
            {"id": "a.cpp:1:2:lt-le", "status": "killed", "previous": [{"status": "survived"}]},
            {"id": "a.cpp:1:3:lt-le", "status": "survived"},
            {"id": "a.cpp:1:4:lt-le", "status": "survived"},
            {"id": "a.cpp:1:5:lt-le", "status": "timeout"},
        ]
        self.write("review/mutation/a.json", {"schema": 1, "tool": "tools/mutate.py", "file": "a.cpp",
                                              "source_sha256": digest, "commit": HEAD, "updated": "2026-11-27",
                                              "mutants": mutants, **extra})
        self.write("review/mutation/equivalent.json", {"schema": 1, "entries": [
            {"id": "a.cpp:1:4:lt-le", "file": "a.cpp", "source_sha256": digest, "reason": "같다", "judged_by": "s",
             "date": "2026-11-27"}]})
        return digest

    def test_mutation_score_survivors_equivalents_and_source_change(self):
        # 점수는 잡힘 ÷ (잡힘 + 동치가 아닌 생존)이고, 처음 판정의 점수와 시험을 더해 잡은 수를 따로 낸다. 대상 소스가
        # 결과 파일의 해시와 다르면 커밋이 같아도 낡음이다.
        self.mutation_file()
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        v = m["value"]
        self.assertEqual((v["score"]["killed"], v["score"]["judged"], v["unprocessed"], v["equivalent"]), (2, 3, 1, 1))
        self.assertEqual((v["baseline"]["killed"], v["baseline"]["survived"]), (1, 3))
        self.assertEqual(v["survived_then_killed"], 1)
        self.assertEqual(m["state"], "measured")
        (self.root / "compiler/prototype/a.cpp").write_text("changed\n", encoding="utf-8")
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertEqual((m["state"], m["source"].get("source_changed")), ("stale", True))

    def test_pending_mutants_are_shown_and_unknown_statuses_rejected(self):
        # 미판정(pending) 변이가 있는 결과는 판정이 끝나지 않은 것이다. 점수만 내면 끝난 결과처럼 읽힌다. 모르는 상태는
        # mutate.summarize의 KeyError 트레이스백 대신 형식 오류여야 한다.
        digest = self.mutation_file()
        data = json.loads((self.root / "review/mutation/a.json").read_text(encoding="utf-8"))
        data["mutants"].append({"id": "a.cpp:1:6:lt-le"})
        self.write("review/mutation/a.json", data)
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertEqual((m["value"]["pending"], m["value"]["complete"]), (1, False))
        self.assertIn("미판정 1(판정이 끝나지 않은 결과)", quality.summary(m))
        self.assertIn('"pending": 1', json.dumps(m["value"]))
        data["mutants"][-1]["status"] = "lost"
        self.write("review/mutation/a.json", data)
        with self.assertRaises(quality.QualityError):
            quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertTrue(digest)

    def test_mutation_samples_are_not_scored(self):
        self.mutation_file(sample={"sites_total": 9})
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertEqual(m["state"], "not_measured")

    def test_mutation_resolves_modularized_layer_subdirectory(self):
        source = "int f(int a, int b) { return a < b; }\n"
        layered = self.root / "compiler/prototype/frontend/layered.cpp"
        layered.parent.mkdir(parents=True, exist_ok=True)
        layered.write_text(source, encoding="utf-8")
        digest = mutate.sha256(source.encode())
        self.write("review/mutation/layered.json", {
            "schema": 1, "tool": "tools/mutate.py", "file": "layered.cpp",
            "source_sha256": digest, "commit": HEAD, "updated": "2027-01-01",
            "mutants": [{"id": "layered.cpp:1:32:lt-le", "status": "killed"}],
        })
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertEqual(m["state"], "measured")
        self.assertNotIn("source_changed", m["source"])
        layered.write_text("changed\n", encoding="utf-8")
        (m,) = quality.mutation_metrics(self.root, FakeGit(), HEAD, mutate)
        self.assertEqual((m["state"], m["source"].get("source_changed")), ("stale", True))


def verify_report(stages, mode="full", commit=HEAD):
    return {"mode": mode, "status": "failed", "git_head": commit, "date": "2026-11-27", "stages": stages}


class VerifyResults(unittest.TestCase):
    EXPECTED = ["cli", "g2-engines", "g2-parity", "sanitizer-build", "sanitizer-cli"]

    def by_id(self, report, rel="v.json", git=None):
        return {m["id"]: m for m in quality.verify_metrics(report, rel, git or FakeGit(), HEAD, self.EXPECTED)}

    def test_missing_or_quick_results_are_not_measured(self):
        for report in (None, verify_report([{"id": "build", "status": "passed"}], mode="quick")):
            metrics = self.by_id(report)
            self.assertEqual({m["state"] for m in metrics.values()}, {"not_measured"})
            self.assertTrue(all(m["value"] is None for m in metrics.values()))

    def test_a_run_that_stopped_early_reports_what_it_did_not_reach(self):
        # 첫 실패에서 멈춘 결과를 "전부 통과"나 "새니타이저 지적 0"으로 읽지 않는지 본다.
        report = verify_report([{"id": "build", "status": "passed"},
                                {"id": "cli", "status": "failed", "skipped": 11, "detail": "x"}], commit=OLD)
        metrics = self.by_id(report, git=FakeGit(behind={OLD: 2}))
        stages = metrics["stages"]
        self.assertEqual((stages["state"], stages["value"]["first_non_passed"]), ("stale", "cli"))
        self.assertEqual(stages["value"]["not_reached"], ["g2-engines", "g2-parity", "sanitizer-build", "sanitizer-cli"])
        self.assertEqual(metrics["sanitizer"]["state"], "not_measured")
        self.assertEqual(metrics["engine_mismatch_verify"]["state"], "not_measured")
        # 실패한 단계도 요약 줄의 건너뜀 수를 남긴다. 단계에 skipped가 하나도 없는 옛 결과만 측정 없음이다.
        self.assertEqual(metrics["skips_by_stage"]["value"], {"total": 11, "by_stage": {"cli": 11}})
        old = verify_report([{"id": "build", "status": "passed"}, {"id": "cli", "status": "failed"}])
        self.assertEqual(self.by_id(old)["skips_by_stage"]["state"], "not_measured")

    def test_complete_results(self):
        detail = "==1==ERROR: AddressSanitizer: heap-use-after-free\nfoo.cpp:3: runtime error: signed overflow\n"
        report = verify_report([{"id": "build", "status": "passed"},
                                {"id": "cli", "status": "passed", "tests": 5, "skipped": 2},
                                {"id": "g2-engines", "status": "passed", "tests": 1, "skipped": 0},
                                {"id": "g2-parity", "status": "passed", "tests": 1, "skipped": 0},
                                {"id": "sanitizer-build", "status": "passed"},
                                {"id": "sanitizer-cli", "status": "failed", "detail": detail}])
        metrics = self.by_id(report)
        self.assertEqual(metrics["skips_by_stage"]["value"], {"total": 2, "by_stage": {"cli": 2, "g2-engines": 0,
                                                                                         "g2-parity": 0}})
        self.assertEqual(metrics["engine_mismatch_verify"]["value"]["failed_tests"], 0)
        self.assertEqual(metrics["sanitizer"]["value"]["findings"], {"sanitizer-build": 0, "sanitizer-cli": 2})
        self.assertEqual(metrics["stages"]["value"]["counts"], {"passed": 5, "failed": 1, "error": 0, "unavailable": 0})

    def test_unavailable_stages_are_neither_passes_nor_failures(self):
        # verify --allow-missing-tool이 뺀 단계(unavailable)는 통과 수에도 첫 실패에도 들지 않고 사유와 함께 따로 나온다.
        # 빠진 g2·새니타이저 단계에서 오는 지표를 0(불일치 0, 지적 0)으로 내면 재지 않은 것이 깨끗한 측정으로 읽힌다.
        report = verify_report([{"id": "build", "status": "passed"},
                                {"id": "cli", "status": "passed", "tests": 5, "skipped": 0},
                                {"id": "g2-engines", "status": "unavailable", "reason": "clang++ 없음: 사유"},
                                {"id": "g2-parity", "status": "passed", "tests": 1, "skipped": 0},
                                {"id": "sanitizer-build", "status": "passed"},
                                {"id": "sanitizer-cli", "status": "unavailable", "reason": "선행 단계 없음: x"}])
        report["status"] = "incomplete"
        metrics = self.by_id(report)
        value = metrics["stages"]["value"]
        self.assertEqual(value["counts"], {"passed": 4, "failed": 0, "error": 0, "unavailable": 2})
        self.assertIsNone(value["first_non_passed"])
        self.assertEqual(value["unavailable"], [{"id": "g2-engines", "reason": "clang++ 없음: 사유"},
                                                {"id": "sanitizer-cli", "reason": "선행 단계 없음: x"}])
        self.assertEqual(value["not_reached"], [])
        self.assertIn("빠짐 2(g2-engines, sanitizer-cli)", quality.summary(metrics["stages"]))
        self.assertEqual(metrics["engine_mismatch_verify"]["state"], "not_measured")
        self.assertIn("빠졌다", metrics["engine_mismatch_verify"]["reason"])
        self.assertEqual(metrics["sanitizer"]["value"]["findings"], {"sanitizer-build": 0})
        self.assertEqual(metrics["skips_by_stage"]["value"]["by_stage"], {"cli": 0, "g2-parity": 0})
        only = verify_report([{"id": "sanitizer-build", "status": "unavailable", "reason": "r"}])
        self.assertEqual(self.by_id(only)["sanitizer"]["state"], "not_measured")

    def test_unknown_stage_list_is_not_reported_as_zero_unreached(self):
        # --no-commands에서는 단계 목록을 읽지 않는다. 그때 도달하지 않은 단계를 0으로 내면 "모두 도달"로 읽힌다.
        report = verify_report([{"id": "build", "status": "passed"}, {"id": "cli", "status": "failed"}])
        metrics = {m["id"]: m for m in quality.verify_metrics(report, "v.json", FakeGit(), HEAD, None)}
        self.assertIsNone(metrics["stages"]["value"]["not_reached"])
        self.assertIn("도달하지 않은 단계 측정 없음", quality.summary(metrics["stages"]))

    def test_malformed_verify_results_are_rejected(self):
        with self.assertRaises(quality.QualityError):
            quality.verify_metrics({"mode": "full", "stages": []}, "v.json", FakeGit(), HEAD, [])
        with self.assertRaises(quality.QualityError):
            quality.verify_metrics(verify_report([{"status": "passed"}]), "v.json", FakeGit(), HEAD, [])


class Comparison(unittest.TestCase):
    def result(self, metrics):
        return {"schema": 1, "tool": "tools/quality.py", "head": HEAD, "date": "2026-11-27", "metrics": metrics}

    def test_changes_and_state_transitions(self):
        # 오른 값·내린 값·새로 생긴 값과 측정 없음 → 측정 같은 상태 변화를 구별해 낸다. 파일별 목록은 파일 이름으로 맞춘다.
        before = self.result([
            quality.metric("cov", "c", "stale", {"lines": {"covered": 5}, "files": [{"file": "a.cpp", "covered": 1}]}, None),
            quality.not_measured("acc", "a", "없음"),
            quality.metric("gone", "g", "measured", {"n": 1}, None)])
        after = self.result([
            quality.metric("cov", "c", "measured", {"lines": {"covered": 4}, "files": [{"file": "a.cpp", "covered": 2},
                                                                                       {"file": "b.cpp", "covered": 1}]}, None),
            quality.metric("acc", "a", "measured", {"passed": 3}, None)])
        result = quality.compare(after, before)
        changes = {(c["id"], c["key"]): c["direction"] for c in result["changes"]}
        self.assertEqual(changes[("cov", "lines.covered")], "down")
        self.assertEqual(changes[("cov", "files[a.cpp].covered")], "up")
        self.assertEqual(changes[("cov", "files[b.cpp].covered")], "added")
        self.assertEqual(changes[("acc", "passed")], "added")
        states = {s["id"]: (s["before"], s["after"]) for s in result["states"]}
        self.assertEqual(states, {"cov": ("stale", "measured"), "acc": ("not_measured", "measured"),
                                  "gone": ("measured", None)})
        with self.assertRaises(quality.QualityError):
            quality.compare(after, {"tool": "x"})
        with self.assertRaises(quality.QualityError):
            quality.compare(after, {"schema": 1, "tool": "tools/quality.py", "metrics": [{"id": "x"}]})


class Reporting(unittest.TestCase):
    def test_doc_example_population_is_shown(self):
        # 합계(통과 114 등)만 내면 설계 문서·예제 파일·안내서 가운데 무엇의 통과인지 드러나지 않는다.
        self.assertEqual([quality.doc_population(p) for p in ("README.md", "docs/02-syntax.md", "examples/a.sal",
                                                               "docs/guide/x.md")], ["design", "design", "examples", "guide"])
        populations = {"design": {"label": "설계", "total": 2, "statuses": {"accepted": 1, "blocked": 1}},
                       "guide": {"label": "안내서", "total": 1, "statuses": {"accepted": 1}}}
        m = quality.metric("doc_examples", "문서 예제", "measured",
                           {"total": 3, "accepted": 2, "expected_errors": 0, "blocked": 1, "deferred": 0,
                            "populations": populations}, {"command": "c", "commit": HEAD})
        self.assertIn("전체 3 = 설계 2 + 안내서 1", quality.summary(m))
        text = quality.render({"date": "2026-11-27", "head": HEAD, "dirty": [], "metrics": [m]})
        self.assertIn("| 설계 | 2 | 1 | 1 |", text)

    def test_doc_example_summary_keeps_diagnostic_mismatches(self):
        # 진단 불일치(문서의 표지와 시제품의 진단이 어긋난 블록)가 요약과 모집단 표에서 빠지면 그 어긋남이 품질 지표에서
        # 사라진다. 요약에 더하기 전에 저장한 결과는 상태별 수에 남은 측정값을 읽고, 그것도 없으면 0이 아니라 기록 없음이다.
        populations = {"design": {"label": "설계", "total": 2, "statuses": {"accepted": 1, "diagnostic-mismatch": 1}}}
        value = {"total": 2, "accepted": 1, "expected_errors": 0, "blocked": 0, "diagnostic_mismatch": 1, "deferred": 0,
                 "populations": populations}
        m = quality.metric("doc_examples", "문서 예제", "measured", value, {"command": "c", "commit": HEAD})
        self.assertIn("차단 0, 진단 불일치 1, 유보 0", quality.summary(m))
        text = quality.render({"date": "2026-11-27", "head": HEAD, "dirty": [], "metrics": [m]})
        self.assertIn("| 모집단 | 전체 | 통과 | 진단 불일치 |", text)
        old = {key: item for key, item in value.items() if key != "diagnostic_mismatch"}
        stored = quality.metric("doc_examples", "문서 예제", "measured", old, {"command": "c", "commit": HEAD})
        self.assertIn("진단 불일치 기록 없음", quality.summary(stored))
        # 저장된 기준선(review/quality)은 새 키 없이 statuses에 측정한 0을 담고 있다. 측정한 0은 0으로 적는다.
        measured = quality.metric("doc_examples", "문서 예제", "measured",
                                  dict(old, statuses={"accepted": 1, "diagnostic-mismatch": 0}), {"command": "c", "commit": HEAD})
        self.assertIn("진단 불일치 0, 유보 0", quality.summary(measured))

    def test_dirty_work_tree_is_marked_and_cannot_be_saved_as_a_baseline(self):
        # 커밋 전 변경이 있는 측정에 커밋 이름을 붙이면 측정한 내용과 이름이 어긋난다. 환경 제한으로 실패한 verify 실행도
        # 기준선으로 세지 않는다.
        stages = quality.metric("stages", "s", "measured", {"status": "failed", "first_non_passed": "cli"}, None)
        dirty = {"date": "2026-11-27", "head": HEAD, "dirty": ["tools/x.py"], "metrics": [stages]}
        self.assertIn("커밋 전 변경 1건 포함. 이 커밋 자체의 측정이 아니다", quality.render({**dirty, "metrics": []}))
        self.assertNotIn("이 커밋 자체의 측정이 아니다", quality.render({**dirty, "dirty": [], "metrics": []}))
        problems = quality.baseline_problems(dirty)
        self.assertEqual(len(problems), 2, problems)
        clean = {**dirty, "dirty": [], "metrics": [{**stages, "value": {"status": "passed", "first_non_passed": None,
                                                                             "not_reached": []}}]}
        self.assertEqual(quality.baseline_problems(clean), [])
        self.assertEqual(len(quality.baseline_problems({**clean, "metrics": [quality.not_measured("stages", "s", "r")]})), 1)


    def stages_metric(self, status, unavailable, failed=0, first=None, not_reached=()):
        return quality.metric("stages", "s", "measured",
                              {"status": status, "first_non_passed": first, "unavailable": unavailable,
                               "not_reached": None if not_reached is None else list(not_reached),
                               "counts": {"passed": 3, "failed": failed, "error": 0, "unavailable": len(unavailable)}},
                              None)

    def test_partial_baseline_needs_reasons_and_is_marked(self):
        # 도구 부재로 뺀 단계가 있고 실패가 0이면 부분 기준선으로 받는다. 사유가 빈 빠짐, 빠짐이 있는데 실패한 실행,
        # status와 목록이 어긋난 결과는 받지 않는다. 받은 기준선은 표 머리에 빠진 단계와 사유가 남아야 같은 단계 집합끼리
        # 비교할 수 있다.
        rust = [{"id": "rust", "reason": "cargo 없음: 이 기계에 없다"}, {"id": "m2-live", "reason": "rustc 없음: 같다"}]
        base = {"date": "2026-11-27", "head": HEAD, "dirty": []}
        self.assertEqual(quality.baseline_problems({**base, "metrics": [self.stages_metric("incomplete", rust)]}), [])
        for label, metric in (("사유 없음", self.stages_metric("incomplete", [{"id": "rust", "reason": " "}])),
                              ("실패", self.stages_metric("failed", rust, failed=1)),
                              ("목록 없음", self.stages_metric("incomplete", [])),
                              ("통과인데 빠짐", self.stages_metric("passed", rust))):
            with self.subTest(label):
                self.assertEqual(len(quality.baseline_problems({**base, "metrics": [metric]})), 1)
        text = quality.render({**base, "unavailable_stages": rust, "metrics": []})
        self.assertIn("부분 측정: 빠진 단계 2개(rust, m2-live)", text)
        self.assertIn("| rust | cargo 없음: 이 기계에 없다 |", text)
        self.assertNotIn("부분 측정", quality.render({**base, "unavailable_stages": [], "metrics": []}))

    def test_hand_edited_verify_results_are_not_saved_as_a_baseline(self):
        # 실패한 단계를 지우고 status를 passed로 고친 결과는 실패·오류가 0이어서, 단계 정의와 대조하지 않으면 통과로 받힌다.
        # 모르는 상태(skipped 등)로 바꾼 단계도 failed·error 수에 들지 않으므로 첫 비통과 단계로 거른다.
        base = {"date": "2026-11-27", "head": HEAD, "dirty": []}
        self.assertEqual(quality.baseline_problems({**base, "metrics": [self.stages_metric("passed", [])]}), [])
        for label, metric, needle in (
                ("잘라 낸 단계 목록", self.stages_metric("passed", [], not_reached=["sanitizer-cli"]), "sanitizer-cli"),
                ("단계 정의를 읽지 않음", self.stages_metric("passed", [], not_reached=None), "--no-commands"),
                ("모르는 단계 상태", self.stages_metric("passed", [], first="cli"), "첫 실패 cli")):
            with self.subTest(label):
                problems = quality.baseline_problems({**base, "metrics": [metric]})
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(needle, problems[0])
        # 실제 verify 결과에서 단계를 잘라 내면 verify_metrics의 not_reached가 그 단계를 내고 기준선 저장을 막는다.
        report = verify_report([{"id": "build", "status": "passed"}, {"id": "cli", "status": "passed"}])
        report["status"] = "passed"
        expected = ["cli", "g2-engines"]
        stages = next(m for m in quality.verify_metrics(report, "v.json", FakeGit(), HEAD, expected) if m["id"] == "stages")
        self.assertEqual(quality.baseline_problems({**base, "metrics": [stages]}),
                         ["verify 결과에 verify.py의 단계 정의에 있는 단계가 빠져 있다: g2-engines"])
        full = verify_report([{"id": "build", "status": "passed"}, {"id": "cli", "status": "passed"},
                              {"id": "g2-engines", "status": "passed"}])
        full["status"] = "passed"
        stages = next(m for m in quality.verify_metrics(full, "v.json", FakeGit(), HEAD, expected) if m["id"] == "stages")
        self.assertEqual(quality.baseline_problems({**base, "metrics": [stages]}), [])

    def test_comparison_shows_a_different_set_of_unavailable_stages(self):
        # 빠진 단계 집합이 다른 두 결과의 단계 지표 차이는 측정 범위의 차이일 수 있다. 비교가 이를 드러내야 한다.
        before = {"schema": 1, "tool": "tools/quality.py", "head": OLD, "date": "2026-11-26", "metrics": []}
        after = {**before, "head": HEAD, "unavailable_stages": [{"id": "rust", "reason": "r"}]}
        result = quality.compare(after, before)
        self.assertEqual(result["unavailable_stages"], {"before": [], "after": ["rust"], "same": False})
        self.assertIn("빠진 단계 집합이 다르다(이전: 없음, 지금: rust)",
                      quality.render({**after, "dirty": []}, result))
        self.assertTrue(quality.compare(after, {**after, "head": OLD})["unavailable_stages"]["same"])


class QualityGate(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "verify.json"
        self.output = self.root / "metrics.json"
        self.markdown = self.root / "report.md"
        self.cases, self.plan = quality.verification_plan()

    def run_cli(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with patch.object(quality, "Git", FakeGit), redirect_stdout(out), redirect_stderr(err):
            code = quality.main(["--no-commands", *map(str, args)])
        return code, out.getvalue(), err.getvalue()

    def report(self):
        stages = [{"id": "build", "status": "passed"}]
        for sid, kind in self.plan:
            counts = {"tests": 1, "skipped": 0} if kind in ("unittest", "cargo", "node") else {}
            stages.append({"id": sid, "status": "passed", **counts})
        return {"mode": "full", "status": "passed", "git_head": HEAD, "stages": stages,
                "cases": [{"id": case, "status": "passed"} for case in self.cases]}

    def test_gate_accepts_complete_verification_and_does_not_require_omitted_measurements(self):
        self.assertEqual(self.run_cli("--gate")[0], 0)
        report = self.report()
        report["stages"][2].update(tests=10, skipped=1)
        for s in report["stages"]:
            if s["id"] in ("rust", "editor-modules"):
                s.update(tests=1, skipped=2)
        self.source.write_text(json.dumps(report))
        code, out, err = self.run_cli("--gate", "--verify-json", self.source, "--format", "json",
                                      "--json", self.output, "--markdown", self.markdown)
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(out), json.loads(self.output.read_text()))
        self.assertIn("verify.py", self.markdown.read_text())

    def test_gate_catches_failed_stale_and_incomplete_explicit_input_and_still_writes_reports(self):
        for label, change in (
            ("top-level", lambda r: r.update(status="failed")),
            ("case", lambda r: r["cases"][0].update(status="failed")),
            ("missing case", lambda r: r["cases"].pop()),
            ("stage", lambda r: r["stages"][-1].update(status="error")),
            ("missing build", lambda r: r["stages"].pop(0)),
            ("zero tests", lambda r: r["stages"][2].update(tests=0)),
            ("all skipped", lambda r: r["stages"][2].update(tests=2, skipped=2)),
            ("summary skips", lambda r: r.update(skipped_stages=[{"id": "cli"}])),
            ("summary unavailable", lambda r: r.update(unavailable_stages=[{"id": "rust"}])),
            ("duplicate", lambda r: r["stages"].append(r["stages"][1])),
            ("empty", lambda r: r.update(stages=[])),
            ("incomplete", lambda r: r.update(status="incomplete")),
            ("unavailable", lambda r: r["stages"][1].update(status="unavailable", reason="missing")),
            ("selective", lambda r: r.update(mode="quick")),
            ("stale", lambda r: r.update(git_head=OLD)),
            ("finding", lambda r: next(s for s in r["stages"] if s["id"] == "sanitizer-cli").update(
                detail="runtime error: signed integer overflow")),
        ):
            with self.subTest(label):
                report = self.report()
                change(report)
                self.source.write_text(json.dumps(report))
                code, out, err = self.run_cli("--gate", "--verify-json", self.source, "--json", self.output)
                self.assertEqual(code, 1, err)
                self.assertIn("QUALITY GATE FAILED", err)
                self.assertIn("verify.py", out)
                self.assertEqual(json.loads(self.output.read_text())["head"], HEAD)
        self.assertEqual(self.run_cli("--verify-json", self.source)[0], 0)

    def test_gate_rejects_malformed_input_and_overlapping_output_paths(self):
        for data in (None, [], {**self.report(), "stages": [{"id": 0, "status": "passed"}]},
                     {**self.report(), "stages": [{"id": "build", "status": "passed", "tests": "1"}]}):
            with self.subTest(kind=type(data)):
                self.source.write_text(json.dumps(data))
                self.assertEqual(self.run_cli("--gate", "--verify-json", self.source)[0], 2)
        self.source.write_text("unchanged")
        self.assertEqual(self.run_cli("--json", self.source, "--markdown", self.source)[0], 2)
        self.assertEqual(self.run_cli("--verify-json", self.source, "--json", self.source)[0], 2)
        self.assertEqual(self.source.read_text(), "unchanged")
        self.assertEqual(self.run_cli("--json", self.root / "missing" / "quality.json")[0], 2)

    def test_failed_gate_never_overwrites_a_baseline_via_an_output_alias(self):
        baseline = self.root / f"quality-{HEAD[:7]}.json"
        baseline.write_text("original")
        alias = self.root / "alias"
        os.link(baseline, alias)
        self.source.write_text(json.dumps({**self.report(), "status": "failed"}))
        with patch.object(quality, "BASELINE_DIR", self.root):
            for target in (baseline, alias):
                code, _, _ = self.run_cli("--gate", "--save-baseline", "--verify-json", self.source,
                                           "--json", target)
                self.assertEqual(code, 2)
                self.assertEqual(baseline.read_text(), "original")

    def test_gate_uses_command_results_without_grading_design_only_examples_or_past_coverage(self):
        registry = dict.fromkeys(("unregistered_files", "staged_and_excluded", "stale_entries", "blank_reasons"), [])
        acceptance = {"status": "passed", "exit_code": 0, "counts": {"passed": 2, "not_run": 1, "executed": 2,
                      "failed": 0, "undefined": 0, "error": 0}}
        docs = {"other_errors": 0, "blocked": 3, "diagnostic_mismatch": 1,
                "populations": {"guide": {"total": 3, "statuses": {"accepted": 2, "expected-errors": 1}}}}

        def problems(r=registry, a=acceptance, d=docs, state="measured"):
            metrics = [quality.metric(k, k, state, v, {}) for k, v in
                       (("unregistered_suites", r), ("doc_examples", d), ("acceptance", a))]
            metrics.append(quality.metric("engine_mismatch", "", "stale", {"failed_tests": 2}, {}))
            return quality.gate_problems({"metrics": metrics}, commands=True, verify_requested=False)

        self.assertEqual(problems(), [])
        for key in registry:
            self.assertTrue(problems(r={**registry, key: ["untracked.py"]}), key)
        for update in ({"exit_code": 1}, {"status": "error"}, {"status": "failed"},
                       {"counts": {**acceptance["counts"], "executed": 0, "passed": 0}},
                       {"counts": {**acceptance["counts"], "undefined": 1}}):
            self.assertTrue(problems(a={**acceptance, **update}), update)
        self.assertTrue(problems(d={**docs, "other_errors": 1}))
        self.assertTrue(problems(d={**docs, "populations": {"guide": {"total": 1, "statuses": {"blocked": 1}}}}))
        self.assertTrue(problems(state="not_measured"))
        self.assertTrue(problems(state="stale"))

    def test_gate_enforces_explicit_coverage_floor_and_rejects_stale_or_failed_reports(self):
        cov_path = self.root / "coverage.json"
        cov_path.write_text(json.dumps(coverage_report(HEAD, ["unit"], covered=60)), encoding="utf-8")

        code, out, err = self.run_cli(
            "--gate", "--coverage-json", cov_path, "--min-line-coverage", "58", "--min-branch-coverage", "48",
            "--format", "json", "--json", self.output,
        )
        self.assertEqual(code, 0, err)
        parsed = json.loads(out)
        cov_metric = next(m for m in parsed["metrics"] if m["id"] == "coverage_gate")
        self.assertEqual(cov_metric["state"], "measured")
        self.assertEqual(cov_metric["value"]["lines"]["percent"], 60.0)
        self.assertEqual(cov_metric["value"]["branches"]["percent"], 50.0)

        for flag, threshold in (("--min-line-coverage", "61"), ("--min-branch-coverage", "51")):
            with self.subTest(flag=flag, threshold=threshold):
                code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, flag, threshold)
                self.assertEqual(code, 1)
                self.assertIn("QUALITY GATE FAILED", err)

        # Without --gate, explicit below-threshold floors do not fail collection.
        code, _, err = self.run_cli("--coverage-json", cov_path, "--min-line-coverage", "99")
        self.assertEqual(code, 0, err)

        # Stale and failed coverage reports fail --gate.
        cov_path.write_text(json.dumps(coverage_report(OLD, ["unit"], covered=90)), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--min-line-coverage", "58")
        self.assertEqual(code, 1)
        self.assertIn("coverage_gate: stale", err)

        cov_path.write_text(json.dumps(coverage_report(HEAD, ["unit"], covered=90, status="failed")), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--min-line-coverage", "58")
        self.assertEqual(code, 1)
        self.assertIn("coverage_gate: not_measured", err)

        # Zero covered lines fail --gate even when no percentage threshold is supplied.
        cov_path.write_text(json.dumps(coverage_report(HEAD, ["unit"], covered=0)), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path)
        self.assertEqual(code, 1)
        self.assertIn("invalid or zero covered lines", err)

        # Invalid option combinations and overlapping paths exit with code 2.
        cov_path.write_text(json.dumps(coverage_report(HEAD, ["unit"], covered=60)), encoding="utf-8")
        self.assertEqual(self.run_cli("--gate", "--min-line-coverage", "58")[0], 2)
        self.assertEqual(self.run_cli("--gate", "--min-branch-coverage", "48")[0], 2)
        for bad in ("-1", "101", "nan", "inf"):
            self.assertEqual(self.run_cli("--gate", "--coverage-json", cov_path, "--min-line-coverage", bad)[0], 2)
            self.assertEqual(self.run_cli("--gate", "--coverage-json", cov_path, "--min-branch-coverage", bad)[0], 2)
        self.assertEqual(self.run_cli("--coverage-json", cov_path, "--json", cov_path)[0], 2)

    def test_gate_enforces_full_tcb_and_per_file_coverage_floors(self):
        cov_path = self.root / "coverage-full.json"
        full_cov = coverage_report(HEAD, ["unit"], covered=80)
        full_cov["files"] = [
            {"file": "cli/cli_pkg.cpp", "lines": {"count": 100, "covered": 78}, "branches": {"count": 50, "covered": 32}},
            {"file": "typeck/ownership.cpp", "lines": {"count": 100, "covered": 90}, "branches": {"count": 50, "covered": 41}},
            {"file": "stdlib/salus/framing_shim.c", "lines": {"count": 10, "covered": 8}, "branches": {"count": 4, "covered": 3}},
            {"file": "stdlib/salus/sqlite_shim.c", "lines": {"count": 10, "covered": 8}, "branches": {"count": 4, "covered": 3}},
            {"file": "stdlib/salus/obs_audit_chain.c", "lines": {"count": 10, "covered": 8}, "branches": {"count": 4, "covered": 3}},
            {"file": "stdlib/salus/pacs_part10.c", "lines": {"count": 10, "covered": 8}, "branches": {"count": 4, "covered": 3}},
            {"file": "stdlib/salus/tls_http_tls.c", "lines": {"count": 10, "covered": 8}, "branches": {"count": 4, "covered": 3}},
        ]
        full_cov["not_measured"] = [{"file": "version.hpp", "reason": "no regions"}]
        full_cov["shims"] = {"status": "passed", "files": full_cov["files"][2:]}
        cov_path.write_text(json.dumps(full_cov), encoding="utf-8")

        code, _, err = self.run_cli(
            "--gate", "--coverage-json", cov_path, "--require-full-tcb",
            "--min-file-line", "cli_pkg.cpp=75",
            "--min-file-branch", "cli/cli_pkg.cpp=60",
            "--min-file-branch", "ownership.cpp=80",
        )
        self.assertEqual(code, 0, err)

        # Below per-file floor or missing file fails gate with exit code 1.
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--min-file-line", "cli_pkg.cpp=80")
        self.assertEqual(code, 1)
        self.assertIn("cli/cli_pkg.cpp line coverage", err)

        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--min-file-branch", "ownership.cpp=85")
        self.assertEqual(code, 1)
        self.assertIn("typeck/ownership.cpp branch coverage", err)

        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--min-file-line", "missing.cpp=50")
        self.assertEqual(code, 1)
        self.assertIn("missing file missing.cpp", err)

        # Unmeasured .cpp fails --require-full-tcb.
        with_omitted = json.loads(json.dumps(full_cov))
        with_omitted["not_measured"].append({"file": "runtime/native_runtime.cpp", "reason": "omitted"})
        cov_path.write_text(json.dumps(with_omitted), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--require-full-tcb")
        self.assertEqual(code, 1)
        self.assertIn("unmeasured TCB sources: runtime/native_runtime.cpp", err)

        # Missing shims fails --require-full-tcb.
        no_shims = json.loads(json.dumps(full_cov))
        no_shims.pop("shims")
        cov_path.write_text(json.dumps(no_shims), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--require-full-tcb")
        self.assertEqual(code, 1)
        self.assertIn("C99 shims not measured", err)

        # Missing one C99 shim family fails --require-full-tcb.
        missing_family = json.loads(json.dumps(full_cov))
        missing_family["files"] = [r for r in missing_family["files"] if not r["file"].startswith("stdlib/salus/pacs_")]
        cov_path.write_text(json.dumps(missing_family), encoding="utf-8")
        code, _, err = self.run_cli("--gate", "--coverage-json", cov_path, "--require-full-tcb")
        self.assertEqual(code, 1)
        self.assertIn("missing C99 shim family pacs_bridge_shim", err)

        # Malformed CLI arguments exit with code 2.
        cov_path.write_text(json.dumps(full_cov), encoding="utf-8")
        self.assertEqual(self.run_cli("--gate", "--require-full-tcb")[0], 2)
        self.assertEqual(self.run_cli("--gate", "--min-file-line", "cli_pkg.cpp=75")[0], 2)
        for bad in ("cli_pkg.cpp", "=75", "cli_pkg.cpp=", "cli_pkg.cpp=abc", "cli_pkg.cpp=-1", "cli_pkg.cpp=101"):
            self.assertEqual(self.run_cli("--gate", "--coverage-json", cov_path, "--min-file-line", bad)[0], 2)
            self.assertEqual(self.run_cli("--gate", "--coverage-json", cov_path, "--min-file-branch", bad)[0], 2)


class EndToEnd(unittest.TestCase):
    def test_output_has_no_machine_specific_paths_and_unmeasured_stays_unmeasured(self):
        # 실제 저장소에서 명령 없이(--no-commands) 모은다. 결과에 절대 경로나 사용자 이름이 들어가면 기준선 파일을 저장소에
        # 넣을 수 없다. 명령을 돌리지 않은 지표는 측정 없음이어야 한다.
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = quality.main(["--no-commands", "--json", "-"])
        self.assertEqual(code, 0, err.getvalue())
        text = out.getvalue()
        self.assertNotIn(str(ROOT), text)
        home = os.path.expanduser("~")
        if home and home != "/":
            self.assertNotIn(home, text)
        result = json.loads(text)
        states = {m["id"]: m["state"] for m in result["metrics"]}
        for mid in ("unregistered_suites", "doc_examples", "acceptance", "stages", "sanitizer"):
            self.assertEqual(states[mid], "not_measured", mid)
        for m in result["metrics"]:
            if m["state"] == "not_measured":
                self.assertIsNone(m["value"])
                self.assertTrue(m["reason"])
            else:
                self.assertTrue(m["source"] and m["source"].get("commit"), m["id"])


if __name__ == "__main__":
    unittest.main()
