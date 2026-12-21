"""tools/mutate.py의 변이 자리 찾기, 분류·점수, 원본 불변을 가짜 입력으로 시험한다.

처리계를 빌드하지 않는다. 자리 찾기는 작은 C++ 조각으로, 실행 흐름은 임시 Git 저장소(처리계 대신 소스를 그대로
복사하는 Makefile과 그 사본을 읽는 가짜 시험 묶음)로 확인한다. 사례마다 그 사례가 없으면 놓칠 결함을 주석으로 적었다.
"""
import _thread
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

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


mutate = load("salus_mutate_tool", ROOT / "tools/mutate.py")
runner = mutate.suite_runner


def sites(source):
    return [(s["line"], s["operator"]) for s in mutate.find_sites(source, "t.cpp")]


def wrap(body):
    return "int f(int a, int b) {\n" + body + "\n}\n"


class SiteFinding(unittest.TestCase):
    def test_comments_strings_characters_and_preprocessor_lines_are_not_mutated(self):
        # 주석·문자열·문자 리터럴·전처리 줄 안의 `<`·`==`·`&&`를 연산자로 보는 결함을 잡는다. 원시 문자열 안의 `)"`와
        # 줄 잇기(\)로 이어진 #define도 한 덩어리로 건너뛰어야 한다.
        source = ('#include <map>\n#define LESS(a, b) \\\n    ((a) < (b))\n'
                  'int f(int a, int b) {\n'
                  '    // a < b && a == b\n'
                  '    /* a != b || a >= b */\n'
                  '    const char* s = "a < b && \\" a == b";\n'
                  '    const char* r = R"x(a < b ")" && a == b)x";\n'
                  "    char c = '<';\n"
                  '    return a < b;\n'
                  '}\n')
        self.assertEqual(sites(source), [(10, "lt-le")])

    def test_template_brackets_are_not_comparisons(self):
        # 템플릿 꺾쇠를 비교로 바꾸는 변이(대부분 빌드 실패)와, 반대로 비교를 템플릿으로 보아 놓치는 결함을 함께 잡는다.
        source = wrap("    std::vector<std::map<int, std::set<Path>>> v;\n"
                      "    auto n = static_cast<int>(v.size());\n"
                      "    if (n < b && a > n) g(n);\n"
                      "    for (int i = 0; i < n; ++i) g(i);\n"
                      "    return std::optional<int>{} ? 1 : 0;")
        self.assertEqual(sites(source), [(4, "lt-le"), (4, "and-or"), (4, "gt-ge"), (4, "stmt-del"),
                                         (5, "lt-le"), (5, "stmt-del")])

    def test_declarations_returns_and_jumps_are_not_deleted(self):
        # "선언과 return은 지우지 않는다"를 어기는 결함과, 식 문장(호출·대입·증감)을 빼먹는 결함을 함께 잡는다.
        source = wrap("    int x = g(a);\n    Path p;\n    std::vector<int> v{};\n    const auto& r = v;\n"
                      "    x = h(b);\n    v.push_back(x);\n    ++x;\n"
                      "    while (x) { if (a) break; continue; }\n    return x;")
        self.assertEqual(sites(source), [(6, "stmt-del"), (7, "stmt-del"), (8, "stmt-del")])

    def test_deleting_an_if_body_keeps_the_semicolon(self):
        # 문장 삭제가 `;`까지 지우면 `if (a) g(); h();`의 h()가 if의 본문으로 들어가 다른 변이가 된다.
        source = wrap("    if (a) g();\n    h();\n    return 0;")
        site = next(s for s in mutate.find_sites(source, "t.cpp") if s["line"] == 2)
        self.assertEqual(mutate.apply(source, site), wrap("    if (a) ;\n    h();\n    return 0;"))

    def test_functions_after_default_arguments_are_still_code(self):
        # 기본 인수의 `= {}`를 문장 머리의 대입으로 보아, 그 뒤 const 멤버 함수 전체를 코드 밖으로 놓친 결함이 있었다.
        source = ("struct A {\n    bool live = a < b;\n"
                  "    int f(int x = {}, bool y = false) { return x == 1; }\n"
                  "    int g(int x) const { return x != 1; }\n};\n")
        self.assertEqual(sites(source), [(3, "eq-ne"), (4, "ne-eq")])

    def test_lambda_bodies_are_code_and_operator_declarations_are_not(self):
        source = ("bool operator==(const A&, const A&) = default;\n"
                  "auto pick = [](int a, int b) { g(a); return a <= b; };\n")
        self.assertEqual(sites(source), [(2, "stmt-del"), (2, "le-lt")])

    def test_list_is_deterministic(self):
        # 같은 소스에서 ID나 순서가 달라지면 재개와 동치 기록이 다른 변이를 가리킨다.
        text = (ROOT / "compiler/prototype/frontend/units.cpp").read_text(encoding="utf-8")
        first, second = mutate.find_sites(text, "units.cpp"), mutate.find_sites(text, "units.cpp")
        self.assertEqual([s["id"] for s in first], [s["id"] for s in second])
        self.assertEqual(sorted(first, key=lambda s: s["start"]), first)
        self.assertEqual(len({s["id"] for s in first}), len(first))


class Classification(unittest.TestCase):
    def test_verdict(self):
        passed = {"suite": "unit", "status": "passed"}
        self.assertEqual(mutate.verdict(False, []), ("build_failed", None))
        self.assertEqual(mutate.verdict(True, [passed, passed]), ("survived", None))
        self.assertEqual(mutate.verdict(True, [passed, {"suite": "claims", "status": "failed"}]), ("killed", "claims"))
        self.assertEqual(mutate.verdict(True, [{"suite": "cli", "status": "timeout"}]), ("timeout", "cli"))
        # 묶음 실행 오류(결과 파일 없음, 실행 0건 등)는 시험이 변이를 구별한 것이 아니다. 잡힘으로 세면 점수가 부푼다.
        self.assertEqual(mutate.verdict(True, [passed, {"suite": "unit", "status": "error"}]), ("error", "unit"))

    def test_score_leaves_out_build_failures_timeouts_errors_and_equivalents(self):
        # 빌드 실패나 실행 오류를 분모에 넣거나 동치를 잡힘으로 세면 점수가 달라진다. 동치 기록은 생존 변이에만 적용한다.
        mutants = [{"id": "k1", "status": "killed"}, {"id": "k2", "status": "killed"},
                   {"id": "k3", "status": "killed"}, {"id": "s1", "status": "survived"},
                   {"id": "e1", "status": "survived"}, {"id": "b1", "status": "build_failed"},
                   {"id": "t1", "status": "timeout"}, {"id": "x1", "status": "error"}, {"id": "p1", "status": None}]
        summary = mutate.summarize(mutants, {"e1": {}, "k1": {}})
        self.assertEqual(summary["counts"], {"killed": 3, "survived": 1, "build_failed": 1, "timeout": 1,
                                             "error": 1, "equivalent": 1, "pending": 1})
        self.assertEqual((summary["score"], summary["survivors"]), (0.75, ["s1"]))

    def test_score_text_is_rounded_once_from_the_fraction(self):
        # 191/238 = 80.252…%다. 저장한 비율(0.8025)을 다시 소수 첫째 자리로 반올림하면 80.2%가 된다.
        mutants = [{"id": f"k{i}", "status": "killed", "killed_by": "unit"} for i in range(191)] + \
                  [{"id": f"s{i}", "status": "survived", "original": ""} for i in range(47)]
        text = mutate.render({"file": "t.cpp", "plan": [], "mutants": mutants}, {}, [])
        self.assertIn("점수 80.3%", text)

    def test_failed_tests_come_from_the_suite_that_stopped_the_run(self):
        # 잡은 시험 ID가 앞서 통과한 묶음이나 실패 목록 한쪽(errors)을 빠뜨리면 어떤 시험이 변이를 구별했는지 잃는다.
        results = [{"suite": "unit", "status": "passed", "failures": [], "errors": []},
                   {"suite": "cli", "status": "failed", "failures": ["test_b (m.C)"], "errors": ["test_a (m.C)"]}]
        self.assertEqual(mutate.failed_tests(results), ["test_a (m.C)", "test_b (m.C)"])
        self.assertEqual(mutate.failed_tests([]), [])

    def test_exclusions_missing_from_the_suite_are_reported(self):
        # 오타 난 시험 이름을 제외로 주면 아무것도 빠지지 않은 채 사유만 결과 파일에 남는다.
        plan = [{"suite": "cli", "exclude": [{"test": "C.test_pty", "reason": "r"}, {"test": "C.test_typo", "reason": "r"}]},
                {"suite": "unit", "exclude": [{"test": "U.test_x", "reason": "r"}]}]
        results = [{"suite": "cli", "excluded": ["C.test_pty"]}, {"suite": "unit", "excluded": None}]
        self.assertEqual(mutate.missing_exclusions(plan, results), ["cli:C.test_typo"])

    def test_equivalence_records_need_a_reason_and_match_the_source(self):
        # 사유 없는 동치 기록, 소스가 바뀐 뒤의 낡은 기록을 그대로 쓰는 결함을 잡는다.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "equivalent.json"
            entry = {"id": "t.cpp:3:5:eq-ne", "file": "t.cpp", "source_sha256": "aa", "reason": "같은 값이다",
                     "judged_by": "세션 A"}
            path.write_text(json.dumps({"entries": [entry, dict(entry, id="t.cpp:9:1:lt-le", source_sha256="bb"),
                                                    dict(entry, id="u.cpp:1:1:lt-le", file="u.cpp")]}))
            current, stale = mutate.load_equivalents(path, "t.cpp", "aa")
            self.assertEqual((list(current), stale), (["t.cpp:3:5:eq-ne"], ["t.cpp:9:1:lt-le"]))
            path.write_text(json.dumps({"entries": [dict(entry, reason=" ")]}))
            with self.assertRaises(mutate.Infra):
                mutate.load_equivalents(path, "t.cpp", "aa")

    def test_line_range_and_shard_parsers(self):
        self.assertEqual(mutate.parse_line_range("7"), (7, 7))
        self.assertEqual(mutate.parse_line_range("3:12"), (3, 12))
        for bad in ("0", "5:2", "0:4", "-1:5", "1:2:3", "abc"):
            with self.subTest(line=bad), self.assertRaises(mutate.Infra):
                mutate.parse_line_range(bad)
        self.assertEqual(mutate.parse_shard("1/4"), (1, 4))
        self.assertEqual(mutate.parse_shard("4/4"), (4, 4))
        for bad in ("0/4", "5/4", "1/0", "-1/2", "1/2/3", "shard"):
            with self.subTest(shard=bad), self.assertRaises(mutate.Infra):
                mutate.parse_shard(bad)

    def test_changed_lines_from_diff_and_filter_sites(self):
        diff = (
            "diff --git a/compiler/prototype/t.cpp b/compiler/prototype/t.cpp\n"
            "index 1111111..2222222 100644\n"
            "--- a/compiler/prototype/t.cpp\n"
            "+++ b/compiler/prototype/t.cpp\n"
            "@@ -4,2 +4,0 @@ int f() {\n"
            "-    gone1();\n"
            "-    gone2();\n"
            "@@ -10 +8 @@ int f() {\n"
            "+    if (a < b)\n"
            "@@ -20,2 +18,3 @@ int f() {\n"
            "+    x();\n"
            "+    y();\n"
            "+    z();\n"
        )
        # count == 0 삭제 전용 헝크는 건너뛰고, 생략된 count는 1로 본다.
        self.assertEqual(mutate.changed_lines_from_diff(diff), [(8, 8), (18, 20)])
        sample = [{"id": f"t.cpp:{line}:1:stmt-del", "line": line} for line in (2, 8, 15, 19, 20, 25)]
        self.assertEqual(
            [s["line"] for s in mutate.filter_sites(sample, diff_ranges=[(8, 8), (18, 20)])],
            [8, 19, 20],
        )
        self.assertEqual(
            [s["line"] for s in mutate.filter_sites(sample, diff_ranges=[], line_ranges=[(1, 100)])],
            [],
        )
        self.assertEqual(
            [s["line"] for s in mutate.filter_sites(sample, line_ranges=[(8, 20)], shard=(1, 2))],
            [8, 19],
        )
        self.assertEqual(
            [s["line"] for s in mutate.filter_sites(sample, line_ranges=[(8, 20)], shard=(2, 2))],
            [15, 20],
        )


TARGET = """int f(int a, int b) {
    if (a < b) return 1;
    g(a == b);
    h(a && b);
    return 0;
}
"""
# 처리계 대신 소스를 그대로 "실행 파일"로 복사한다. `||`가 든 소스는 빌드 실패로 본다.
MAKEFILE = """BUILD_DIR ?= build
all:
\tmkdir -p $(BUILD_DIR)
\t! grep -q '||' target.cpp
\tcp target.cpp $(BUILD_DIR)/salus
"""
# 실행 파일(=소스 사본)에 `a < b`와 `g(a`가 있어야 통과한다. `==`와 h(...)는 보지 않는다.
FAKE_SUITE = """import sys, unittest
from pathlib import Path
TEXT = ""
class Fake(unittest.TestCase):
    def test_less(self):
        self.assertIn("a < b", TEXT)
    def test_call(self):
        self.assertIn("g(a", TEXT)
if __name__ == "__main__":
    TEXT = Path(sys.argv.pop(1)).read_text()
    unittest.main()
"""


class Workflow(unittest.TestCase):
    """임시 저장소에서 전체 흐름을 돌린다. 판정 결과, 원본 불변, 중단 뒤 재개를 본다."""

    def setUp(self):
        if not (shutil.which("git") and shutil.which("make")):
            self.fail("git과 make가 필요하다")
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.base = Path(scratch.name)
        self.repo = self.base / "repo"
        (self.repo / "compiler/prototype").mkdir(parents=True)
        (self.repo / "tests").mkdir()
        (self.repo / "compiler/prototype/target.cpp").write_text(TARGET)
        (self.repo / "compiler/prototype/Makefile").write_text(MAKEFILE)
        (self.repo / "tests/test_fake.py").write_text(FAKE_SUITE)
        git = ["git", "-C", str(self.repo), "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
        subprocess.run([*git, "init", "-q"], check=True)
        subprocess.run([*git, "add", "."], check=True)
        subprocess.run([*git, "commit", "-q", "-m", "fixture"], check=True)
        self.stderr_buf = io.StringIO()
        patches = [mock.patch.object(mutate, "ROOT", self.repo),
                   mock.patch.object(mutate, "PLANS", {"target.cpp": [("fake", None)]}),
                   mock.patch.dict(runner.SUITES, {"fake": runner.Suite("fake", "tests/test_fake.py")}),
                   mock.patch("sys.stdout", new_callable=io.StringIO),
                   mock.patch("sys.stderr", new=self.stderr_buf)]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)
        self.results = self.base / "results.json"
        self.workspace = self.base / "workspace"

    def main(self, *extra):
        return mutate.main(["--file", "target.cpp", "--results", str(self.results), "--workspace",
                            str(self.workspace), "--jobs", "1", *extra])

    def assert_original_untouched(self):
        self.assertEqual((self.repo / "compiler/prototype/target.cpp").read_text(), TARGET)
        self.assertEqual(subprocess.run(["git", "-C", str(self.repo), "status", "--porcelain"],
                                        capture_output=True, text=True).stdout, "")
        for copy in self.workspace.iterdir():
            self.assertEqual((copy / "compiler/prototype/target.cpp").read_text(), TARGET)
            self.assertFalse((copy / ".salus-mutate-active.json").exists())

    def statuses(self):
        data = json.loads(self.results.read_text())
        return {m["id"].split(":", 1)[1]: m["status"] for m in data["mutants"]}

    def test_full_run_classifies_and_leaves_the_original_alone(self):
        self.assertEqual(self.main(), 0)
        self.assertEqual(self.statuses(), {"2:11:lt-le": "killed", "3:5:stmt-del": "killed",
                                           "3:9:eq-ne": "survived", "4:5:stmt-del": "survived",
                                           "4:9:and-or": "build_failed"})
        # 잡힌 변이마다 그것을 잡은 시험 ID가 남는다. `<`를 바꾸면 test_less만, g(a)를 지우면 test_call만 실패한다.
        tests = {m["id"].split(":", 1)[1]: [name.split()[0] for name in m.get("failed_tests", [])]
                 for m in json.loads(self.results.read_text())["mutants"]}
        self.assertEqual((tests["2:11:lt-le"], tests["3:5:stmt-del"], tests["3:9:eq-ne"]),
                         (["test_less"], ["test_call"], []))
        self.assert_original_untouched()

    def test_interrupt_restores_the_copy_and_resume_skips_judged_mutants(self):
        # 중단(SIGINT) 때 사본에 변이가 남거나, 재개가 판정한 변이를 다시 돌리는 결함을 잡는다.
        real = mutate.run_suites
        calls = []

        def interrupted(plan, workspace, binary, timeouts, stop_on_failure=True):
            calls.append(1)
            if len(calls) == 3:        # 1: 원본 확인, 2: 첫 변이, 3: 둘째 변이에서 주 스레드에 SIGINT와 같은 중단
                _thread.interrupt_main()
                time.sleep(1)
            return real(plan, workspace, binary, timeouts, stop_on_failure)

        before_threads = threading.active_count()
        with mock.patch.object(mutate, "run_suites", interrupted):
            self.assertEqual(self.main(), 130)
        self.assertEqual(threading.active_count(), before_threads)
        self.assert_original_untouched()
        self.assertEqual(sum(status is not None for status in self.statuses().values()), 1)
        calls.clear()
        with mock.patch.object(mutate, "run_suites", lambda *a, **k: (calls.append(1), real(*a, **k))[1]):
            self.assertEqual(self.main(), 0)
        # 원본 확인 1회 + 남은 변이 가운데 빌드가 되는 3건. 빌드 실패 변이는 묶음을 돌리지 않는다.
        self.assertEqual(len(calls), 4)
        self.assertNotIn(None, self.statuses().values())
        self.assert_original_untouched()

    def test_sigterm_restores_the_copy(self):
        # SIGTERM에 처리기가 없으면 프로세스가 finally 없이 끝나 사본에 변이와 표시 파일이 남는다. 시험 프로세스가
        # 죽지 않게 시험용 처리기를 먼저 둔다. 도구가 처리기를 두지 않으면 이 처리기의 예외로 시험이 실패한다.
        def outer(signum, frame):
            raise AssertionError("mutate.py가 SIGTERM 처리기를 두지 않았다")

        before = signal.signal(signal.SIGTERM, outer)
        self.addCleanup(signal.signal, signal.SIGTERM, before)
        real = mutate.run_suites
        calls = []

        def terminated(plan, workspace, binary, timeouts, stop_on_failure=True):
            calls.append(1)
            if len(calls) == 2:
                os.kill(os.getpid(), signal.SIGTERM)
                time.sleep(1)
            return real(plan, workspace, binary, timeouts, stop_on_failure)

        before_threads = threading.active_count()
        with mock.patch.object(mutate, "run_suites", terminated):
            self.assertEqual(self.main(), 143, self.stderr_buf.getvalue())
        self.assertEqual(threading.active_count(), before_threads)
        self.assert_original_untouched()
        self.assertIs(signal.getsignal(signal.SIGTERM), outer)   # 끝나면 앞의 처리기를 되돌린다

    def test_two_workers_give_the_same_verdicts(self):
        # 작업자마다 사본을 따로 두지 않으면 한 사본에 두 변이가 겹쳐 판정이 섞인다.
        self.assertEqual(self.main("--workers", "2", "--jobs", "2"), 0)
        self.assertEqual(self.statuses(), {"2:11:lt-le": "killed", "3:5:stmt-del": "killed",
                                           "3:9:eq-ne": "survived", "4:5:stmt-del": "survived",
                                           "4:9:and-or": "build_failed"})
        self.assertEqual(sorted(p.name for p in self.workspace.iterdir()), ["w0", "w1"])
        self.assert_original_untouched()

    def test_rerun_keeps_the_previous_verdict(self):
        self.assertEqual(self.main("--only", "target.cpp:3:9:eq-ne"), 0, self.stderr_buf.getvalue())
        self.assertEqual(self.main("--rerun", "survived"), 0, self.stderr_buf.getvalue())
        mutant = next(m for m in json.loads(self.results.read_text())["mutants"] if m["id"].endswith("3:9:eq-ne"))
        self.assertEqual(
            (mutant["status"], [p["status"] for p in mutant["previous"]]),
            ("survived", ["survived"]),
            f"mutant={mutant!r}\nstderr={self.stderr_buf.getvalue()}",
        )

    def test_wider_suites_need_their_own_results_file(self):
        # 진단용 --suites 판정이 기준선 결과 파일에 섞이면 등록한 판정 묶음의 점수가 바뀐다.
        self.assertEqual(mutate.main(["--file", "target.cpp", "--suites", "fake", "--workspace", str(self.workspace)]), 2)
        self.assertFalse((self.repo / "review").exists())

    def test_excluded_test_is_recorded_in_the_plan(self):
        # 환경 제한으로 뺀 시험이 결과 파일에 사유 없이 사라지면 판정 범위가 조용히 좁아진다.
        self.assertEqual(self.main("--only", "target.cpp:3:9:eq-ne",
                                   "--exclude-test", "fake:Fake.test_call=시험용 제외"), 0)
        plan = json.loads(self.results.read_text())["plan"]
        self.assertEqual(plan[0]["exclude"], [{"test": "Fake.test_call", "reason": "시험용 제외"}])
        self.assertEqual(self.main("--only", "target.cpp:3:9:eq-ne", "--exclude-test", "fake:Fake.test_call="), 2)

    def test_excluding_a_test_the_suite_does_not_have_is_refused(self):
        # coverage.py와 같이, 묶음에 없는 시험의 제외는 종료 코드 2로 거부한다(판정 범위를 잘못 적은 결과를 남기지 않는다).
        self.assertEqual(self.main("--only", "target.cpp:3:9:eq-ne",
                                   "--exclude-test", "fake:Fake.test_nothing=오타"), 2)
        self.assertFalse(self.results.exists())

    def test_diagnostic_sample_keeps_only_judged_mutants(self):
        # 표본 결과 파일에 미판정 자리를 함께 두면 표본 크기와 판정 범위가 흐려진다.
        self.assertEqual(self.main("--suites", "fake", "--only", "target.cpp:3:9:eq-ne"), 0)
        data = json.loads(self.results.read_text())
        self.assertEqual([m["id"] for m in data["mutants"]], ["target.cpp:3:9:eq-ne"])
        self.assertEqual(data["sample"]["sites_total"], 5)
        self.assertEqual(self.main("--suites", "fake", "--only", "target.cpp:2:11:lt-le"), 0)
        self.assertEqual([m["id"] for m in json.loads(self.results.read_text())["mutants"]],
                         ["target.cpp:2:11:lt-le", "target.cpp:3:9:eq-ne"])

    def test_changed_source_is_not_resumed(self):
        # 소스가 바뀐 뒤 옛 결과를 이어 쓰면 ID가 다른 자리를 가리킨다.
        self.assertEqual(self.main("--limit", "1"), 0)
        (self.repo / "compiler/prototype/target.cpp").write_text(TARGET.replace("return 0;", "return 2;"))
        self.assertEqual(self.main(), 2)

    def test_scoped_runs_require_separate_results_and_list_respects_filters(self):
        for flag in (("--lines", "2"), ("--shard", "1/2"), ("--diff", "HEAD")):
            with self.subTest(flag=flag):
                self.assertEqual(mutate.main(["--file", "target.cpp", "--workspace", str(self.workspace), *flag]), 2)
        self.assertFalse((self.repo / "review").exists())
        buf = io.StringIO()
        with mock.patch("sys.stdout", new=buf):
            self.assertEqual(self.main("--list", "--lines", "3"), 0)
        listed = [line.split()[0] for line in buf.getvalue().splitlines() if line.strip()]
        self.assertEqual(listed, ["target.cpp:3:5:stmt-del", "target.cpp:3:9:eq-ne"])

    def test_lines_and_shards_partition_mutants_cleanly(self):
        self.assertEqual(self.main("--lines", "2:3"), 0, self.stderr_buf.getvalue())
        data = json.loads(self.results.read_text())
        self.assertEqual([m["id"] for m in data["mutants"]],
                         ["target.cpp:2:11:lt-le", "target.cpp:3:5:stmt-del", "target.cpp:3:9:eq-ne"])
        self.assertEqual(data["sample"]["sites_total"], 5)
        self.assertEqual(data["sample"]["scope"], {"lines": ["2:3"]})
        s1_path = self.base / "shard1.json"
        s2_path = self.base / "shard2.json"
        self.assertEqual(mutate.main(["--file", "target.cpp", "--shard", "1/2", "--results", str(s1_path),
                                      "--workspace", str(self.workspace), "--jobs", "1"]), 0)
        self.assertEqual(mutate.main(["--file", "target.cpp", "--shard", "2/2", "--results", str(s2_path),
                                      "--workspace", str(self.workspace), "--jobs", "1"]), 0)
        s1 = {m["id"]: m["status"] for m in json.loads(s1_path.read_text())["mutants"]}
        s2 = {m["id"]: m["status"] for m in json.loads(s2_path.read_text())["mutants"]}
        self.assertTrue(s1.keys().isdisjoint(s2.keys()))
        self.assertEqual({**s1, **s2}, {
            "target.cpp:2:11:lt-le": "killed",
            "target.cpp:3:5:stmt-del": "killed",
            "target.cpp:3:9:eq-ne": "survived",
            "target.cpp:4:5:stmt-del": "survived",
            "target.cpp:4:9:and-or": "build_failed",
        })

    def test_diff_mode_judges_changed_code_and_skips_comment_only_commits(self):
        git = ["git", "-C", str(self.repo), "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
        src = self.repo / "compiler/prototype/target.cpp"
        src.write_text(TARGET.replace("g(a == b);", "g(a != b);"))
        subprocess.run([*git, "add", "compiler/prototype/target.cpp"], check=True)
        subprocess.run([*git, "commit", "-q", "-m", "change eq"], check=True)
        code_res = self.base / "diff-code.json"
        self.assertEqual(mutate.main(["--file", "target.cpp", "--diff", "HEAD~1", "--results", str(code_res),
                                      "--workspace", str(self.workspace), "--jobs", "1"]), 0)
        code_data = json.loads(code_res.read_text())
        self.assertEqual([m["id"] for m in code_data["mutants"]],
                         ["target.cpp:3:5:stmt-del", "target.cpp:3:9:ne-eq"])
        self.assertEqual(code_data["sample"]["scope"], {"diff": "HEAD~1"})

        # 주석만 바꾼 커밋은 변이 자리가 0건이라 묶음 실행 없이 즉시 종료한다.
        src.write_text(src.read_text() + "// comment only\n")
        subprocess.run([*git, "add", "compiler/prototype/target.cpp"], check=True)
        subprocess.run([*git, "commit", "-q", "-m", "comment only"], check=True)
        comment_res = self.base / "diff-comment.json"
        with mock.patch.object(mutate, "run_suites", side_effect=AssertionError("should not run suites")):
            self.assertEqual(mutate.main(["--file", "target.cpp", "--diff", "HEAD~1", "--results", str(comment_res),
                                          "--workspace", str(self.workspace), "--jobs", "1"]), 0)
        comment_data = json.loads(comment_res.read_text())
        self.assertEqual(comment_data["mutants"], [])
        self.assertEqual(comment_data["sample"]["sites_total"], 5)
        self.assertEqual(comment_data["sample"]["scope"], {"diff": "HEAD~1"})
        self.assertEqual(subprocess.run([*git, "status", "--porcelain"], capture_output=True, text=True).stdout, "")


if __name__ == "__main__":
    unittest.main()
