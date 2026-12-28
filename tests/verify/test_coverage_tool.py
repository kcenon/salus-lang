"""tools/coverage.py와 tools/suite_runner.py의 요약·분류·판정 로직을 가짜 입력으로 시험한다.

실제 계측 빌드나 llvm-cov를 요구하지 않는다. 가짜 `llvm-cov export` JSON, 가짜 도구 탐색 함수, 임시 디렉터리의
작은 unittest 파일을 쓴다. 사례마다 그 사례가 없으면 놓칠 결함을 주석으로 적었다.
"""
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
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


coverage = load("salus_coverage_tool", ROOT / "tools/coverage.py")
runner = coverage.suite_runner
PROTO = "/repo/compiler/prototype"


def entry(name, lines, branches):
    return {"filename": name, "summary": {"lines": {"count": lines[1], "covered": lines[0]},
                                          "branches": {"count": branches[1], "covered": branches[0]}}}


def export(*files):
    return {"type": "llvm.coverage.json.export", "data": [{"files": list(files), "totals": {}}]}


class Summaries(unittest.TestCase):
    def test_only_project_sources_outside_third_party_are_counted(self):
        # 시스템 헤더나 third_party(picosha2.h)를 처리계 수치에 섞는 결함을 잡는다.
        data = export(entry(f"{PROTO}/ownership.cpp", (5, 10), (1, 4)),
                      entry(f"{PROTO}/third_party/picosha2.h", (9, 9), (0, 0)),
                      entry("/usr/include/c++/v1/vector", (3, 3), (1, 1)),
                      entry("/repo/compiler/prototype-old/units.cpp", (1, 1), (0, 0)))
        self.assertEqual(coverage.file_counts(data, PROTO),
                         {"ownership.cpp": {"lines": {"count": 10, "covered": 5},
                                            "branches": {"count": 4, "covered": 1}}})

    def test_unmeasured_files_are_listed_with_reasons_and_left_out_of_totals(self):
        # 측정하지 못한 파일을 0%로 합계에 섞어 평균을 깎거나, 목록에서 빼 숨기는 결함을 잡는다.
        merged = {"ownership.cpp": {"lines": {"count": 10, "covered": 5}, "branches": {"count": 4, "covered": 1}},
                  "scheduler.cpp": {"lines": {"count": 10, "covered": 10}, "branches": {"count": 2, "covered": 2}},
                  "cpu_job_pool.cpp": {"lines": {"count": 100, "covered": 0}, "branches": {"count": 50, "covered": 0}}}
        per_suite = {"unit": {"ownership.cpp": merged["ownership.cpp"]}, "claims": merged}
        all_files = ["cpu_job_pool.cpp", "native_runtime.cpp", "ownership.cpp", "ownership.hpp", "scheduler.cpp",
                     "stray.cpp"]
        files, totals, not_measured = coverage.summarize(
            merged, per_suite, all_files, sources=["ownership.cpp", "scheduler.cpp", "cpu_job_pool.cpp"],
            rt_sources=["native_runtime.cpp", "scheduler.cpp", "cpu_job_pool.cpp"],
            not_measured={"cpu_job_pool.cpp": "별도 실행 파일이 시험한다"})
        self.assertEqual([row["file"] for row in files], ["ownership.cpp", "scheduler.cpp"])
        self.assertEqual(totals, {"lines": {"count": 20, "covered": 15, "percent": 75.0},
                                  "branches": {"count": 6, "covered": 3, "percent": 50.0}})
        reasons = {item["file"]: item["reason"] for item in not_measured}
        self.assertEqual(reasons, {"cpu_job_pool.cpp": "별도 실행 파일이 시험한다",
                                   "native_runtime.cpp": coverage.RUNTIME_ONLY,
                                   "ownership.hpp": coverage.NO_REGIONS, "stray.cpp": coverage.UNLISTED})
        # 측정 대상에서 뺀 파일도 처리계 실행 파일 안의 값을 숨기지 않고 남긴다.
        self.assertEqual(next(i for i in not_measured if i["file"] == "cpu_job_pool.cpp")["lines"],
                         {"count": 100, "covered": 0})
        # 런타임과 함께 쓰는 파일에는 집계 범위를 적는다. 처리계 전용 파일에는 붙이지 않는다.
        self.assertEqual([row.get("note") for row in files], [None, coverage.SHARED_NOTE])
        # 묶음별 값: 그 묶음에서 파일이 나오지 않으면 0이고, 다른 묶음의 값을 빌려 오지 않는다.
        self.assertEqual(files[1]["by_suite"], {"unit": {"lines_covered": 0, "branches_covered": 0},
                                                "claims": {"lines_covered": 10, "branches_covered": 2}})

    def test_suite_totals_leave_out_unmeasured_files(self):
        data = {"a.cpp": {"lines": {"count": 4, "covered": 2}, "branches": {"count": 0, "covered": 0}},
                "cpu_job_pool.cpp": {"lines": {"count": 4, "covered": 0}, "branches": {"count": 2, "covered": 0}}}
        self.assertEqual(coverage.suite_totals(data, {"cpu_job_pool.cpp"}),
                         {"lines": {"count": 4, "covered": 2, "percent": 50.0},
                          "branches": {"count": 0, "covered": 0, "percent": None}})

    def test_percentages_are_rounded_once_from_the_fraction(self):
        # 191/238 = 80.252…%다. JSON의 percent(80.25)를 다시 소수 첫째 자리로 반올림하면 80.2%가 된다(20247/23749도
        # 85.25 → 85.2). 표의 값은 분수에서 바로 구해야 한다. 정확히 반인 값(1/16 = 6.25%)은 사사오입으로 올린다.
        part = {"count": 238, "covered": 191}
        self.assertEqual(coverage.percent(part), 80.25)
        self.assertTrue(coverage.fmt(part).strip().startswith("80.3%"), coverage.fmt(part))
        self.assertTrue(coverage.fmt({"count": 23749, "covered": 20247}).strip().startswith("85.3%"))
        self.assertEqual(runner.percent_text(1, 16), "6.3%")
        self.assertEqual((runner.percent_text(0, 0), runner.percent_value(0, 0)), ("-", None))

    def test_makefile_lists(self):
        text = "BUILD_DIR ?= build\nSOURCES := a.cpp b.cpp\nOBJECTS := $(SOURCES)\nRT_SOURCES := b.cpp rt.cpp\n"
        self.assertEqual(coverage.makefile_lists(text), (["a.cpp", "b.cpp"], ["b.cpp", "rt.cpp"]))

    def test_compare_reports_a_single_changed_count(self):
        # 재실행 대조가 합계만 보면 파일 사이에서 상쇄된 차이를 놓친다. 파일별 차이 한 건을 그 파일 이름으로 낸다.
        row = {"file": "a.cpp", "lines": {"count": 4, "covered": 2}, "branches": {"count": 2, "covered": 1},
               "by_suite": {"unit": {"lines_covered": 2, "branches_covered": 1}}}
        old = {"suites_run": ["unit"], "totals": {"x": 1}, "files": [row], "suites": []}
        self.assertEqual(coverage.compare(old, json.loads(json.dumps(old))), [])
        changed = json.loads(json.dumps(old))
        changed["files"][0]["by_suite"]["unit"]["lines_covered"] = 3
        problems = coverage.compare(old, changed)
        self.assertEqual(len(problems), 1)
        self.assertTrue(problems[0].startswith("a.cpp: by_suite"))

    def test_exclusion_needs_a_suite_an_exact_test_and_a_reason(self):
        # 사유 없는 제외(조용한 무시)와 부분 문자열 제외(여러 시험을 한꺼번에 빼는 것)를 받지 않는다.
        self.assertEqual(coverage.parse_exclusion("cli:PrototypeCLI.test_pty=샌드박스의 os.openpty 권한 오류"),
                         ("cli", "PrototypeCLI.test_pty", "샌드박스의 os.openpty 권한 오류"))
        for bad in ("cli:PrototypeCLI.test_pty=", "cli:PrototypeCLI.test_pty", "PrototypeCLI.test_pty=사유",
                    "cli:test_pty=사유", "cli:PrototypeCLI.test_*=사유"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                coverage.parse_exclusion(bad)


class ToolLookup(unittest.TestCase):
    def setUp(self):
        patcher = mock.patch.dict(os.environ)
        patcher.start()
        self.addCleanup(patcher.stop)
        os.environ.pop("LLVM_COV", None)

    def test_path_wins_over_xcrun(self):
        calls = []
        found = coverage.find_tool("llvm-cov", "LLVM_COV", which=lambda name: f"/path/{name}",
                                   run=lambda *a, **k: calls.append(a))
        self.assertEqual((found, calls), ("/path/llvm-cov", []))

    def test_xcrun_stdout_is_used_despite_cache_errors_on_stderr(self):
        # 샌드박스의 xcrun은 표준 오류에 캐시 오류를 내면서 표준 출력에 경로를 준다. 오류 문구를 경로로 쓰거나
        # 표준 오류가 있다고 버리는 결함을 잡는다.
        with tempfile.TemporaryDirectory() as tmp:
            tool = Path(tmp) / "llvm-cov"
            tool.write_text("#!/bin/sh\n")
            tool.chmod(0o755)
            done = subprocess.CompletedProcess([], 0, stdout=f"{tool}\n",
                                               stderr="xcrun: error: couldn't create cache file\n")
            found = coverage.find_tool("llvm-cov", "LLVM_COV",
                                       which=lambda name: "/usr/bin/xcrun" if name == "xcrun" else None,
                                       run=lambda *a, **k: done, dirs=())
            self.assertEqual(found, str(tool))

    def test_known_directory_is_the_last_resort_and_absence_is_none(self):
        with tempfile.TemporaryDirectory() as tmp:
            failing = subprocess.CompletedProcess([], 1, stdout="", stderr="not found")
            self.assertIsNone(coverage.find_tool("llvm-cov", "LLVM_COV", which=lambda name: None,
                                                 run=lambda *a, **k: failing, dirs=(tmp,)))
            (Path(tmp) / "llvm-cov").write_text("")
            (Path(tmp) / "llvm-cov").chmod(0o755)
            self.assertEqual(coverage.find_tool("llvm-cov", "LLVM_COV", which=lambda name: None,
                                                run=lambda *a, **k: failing, dirs=(tmp,)),
                             os.path.join(tmp, "llvm-cov"))

    def test_missing_tools_exit_with_code_2(self):
        with mock.patch.object(coverage, "find_tool", return_value=None), \
                mock.patch("sys.stderr", new_callable=io.StringIO):
            self.assertEqual(coverage.main([]), 2)


FAKE_SUITE = """import sys, unittest
TARGET = None
class Fake(unittest.TestCase):
    def test_ok(self):
        self.assertTrue(TARGET.endswith("salus"))
    def test_broken(self):
        self.fail("environment limit")
    @unittest.skip("no peer")
    def test_skipped(self):
        pass
if __name__ == "__main__":
    TARGET = sys.argv.pop(1)
    unittest.main()
"""


class OutsideRepository(unittest.TestCase):
    def test_ignored_and_empty_directories_are_listed_once(self):
        # 무시된 빈 디렉터리(examples/.claude/)는 git status --ignored에도 나오지 않는다. 디렉터리를 훑는 시험의
        # 커버리지를 바꾸므로 보고서에 남아야 하고, 계측 빌드 디렉터리와 저장소 내용은 섞이지 않아야 한다.
        if not shutil.which("git"):
            self.fail("git이 필요하다")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("examples/a.sal", ".gitignore", "compiler/prototype/build-coverage/x.o",
                         "compiler/prototype/build/salus", "notes.txt"):
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_text("x")
            (root / ".gitignore").write_text(".claude/\nbuild*/\n")
            (root / "examples/.claude").mkdir()
            subprocess.run(["git", "-C", tmp, "init", "-q"], check=True)
            subprocess.run(["git", "-C", tmp, "add", "examples/a.sal", ".gitignore"], check=True)
            with mock.patch.object(coverage, "ROOT", root):
                found = coverage.outside_repository(root, "build-coverage")
        self.assertEqual(found, ["compiler/prototype/build/", "examples/.claude/"])

    def test_worktree_git_file_is_ignored(self):
        if not shutil.which("git"):
            self.fail("git이 필요하다")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a.txt").write_text("x")
            (root / ".git").write_text("gitdir: /somewhere/else\n")
            with mock.patch.object(coverage, "git", return_value="a.txt\0"):
                found = coverage.outside_repository(root, "build-coverage")
        self.assertEqual(found, [])


class Runner(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        (self.root / "tests").mkdir()
        (self.root / "tests/test_fake.py").write_text(FAKE_SUITE, encoding="utf-8")
        self.suite = runner.Suite("fake", "tests/test_fake.py")

    def run_fake(self, **options):
        return runner.run_suite(self.suite, Path("/nowhere/salus"), root=self.root, timeout=60, **options)

    def test_failure_is_reported_by_test_id(self):
        result = self.run_fake()
        self.assertEqual((result["status"], result["tests_run"]), ("failed", 3))
        # unittest의 str(case)는 Python 버전에 따라 괄호 안에 메서드 이름까지 쓴다.
        self.assertIn((result["failures"], result["skipped"]), (
            (["test_broken (__main__.Fake)"], [["test_skipped (__main__.Fake)", "no peer"]]),
            (["test_broken (__main__.Fake.test_broken)"], [["test_skipped (__main__.Fake.test_skipped)", "no peer"]]),
        ))

    def test_excluded_test_does_not_run_and_is_recorded(self):
        # 제외한 시험을 실행한 뒤 실패만 무시하면 그 시험의 커버리지가 섞인다. 실행 수에서 빠지고 이름이 남아야 한다.
        result = self.run_fake(exclude=["Fake.test_broken"])
        self.assertEqual((result["status"], result["tests_run"], result["excluded"]),
                         ("passed", 2, ["Fake.test_broken"]))

    def test_include_selects_by_name_and_empty_selection_is_an_error(self):
        self.assertEqual(self.run_fake(include=["test_ok"])["tests_run"], 1)
        empty = self.run_fake(include=["no_such_test"])
        self.assertEqual((empty["status"], empty["tests_run"]), ("error", 0))

    def test_env_arg_suite_sets_salus_bin_without_argv(self):
        env_suite = """import os, sys, unittest
class EnvCheck(unittest.TestCase):
    def test_env(self):
        self.assertEqual(len(sys.argv), 1)
        self.assertEqual(os.environ.get("SALUS_BIN"), "/custom/salus")
        self.assertEqual(os.environ.get("KEEP"), "yes")
if __name__ == "__main__":
    unittest.main()
"""
        (self.root / "tests/test_env.py").write_text(env_suite, encoding="utf-8")
        suite = runner.Suite("env_check", "tests/test_env.py", arg="env")
        caller_env = {**os.environ, "KEEP": "yes"}
        result = runner.run_suite(suite, Path("/custom/salus"), root=self.root, env=caller_env, timeout=60)
        self.assertEqual((result["status"], result["tests_run"]), ("passed", 1))
        self.assertNotIn("SALUS_BIN", caller_env)

    def test_classify(self):
        report = {"tests_run": 2, "failures": [], "errors": [], "unexpected_successes": [], "was_successful": True}
        self.assertEqual(runner.classify(0, report, False), ("passed", None))
        self.assertEqual(runner.classify(1, report, False)[0], "error")
        self.assertEqual(runner.classify(0, dict(report, errors=["x"], was_successful=False), False)[0], "failed")
        self.assertEqual(runner.classify(-9, None, True)[0], "timeout")
        self.assertEqual(runner.classify(1, None, False)[0], "error")


class Gate(unittest.TestCase):
    def test_failed_suite_produces_no_numbers(self):
        # "묶음이 실패하면 수치를 내지 않는다"를 어기고 앞 묶음까지의 수치를 내는 결함을 잡는다.
        failed = {"suite": "unit", "path": "tests/unit/test_frontend.py", "status": "failed", "returncode": 1,
                  "seconds": 1.0, "failures": ["test_frontend_tables (__main__.FrontendUnit)"], "errors": [],
                  "excluded": []}
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "report.json"
            with mock.patch.object(coverage, "find_tool", return_value="/opt/machine-specific/llvm-cov"), \
                    mock.patch.object(coverage, "build", return_value=(Path("/x/salus"), 1.0, "make")), \
                    mock.patch.object(coverage, "export", side_effect=AssertionError("수치를 모으면 안 된다")), \
                    mock.patch.object(coverage.suite_runner, "run_suite", return_value=failed), \
                    mock.patch.object(coverage, "stray_profiles", return_value=set()), \
                    mock.patch("sys.stdout", new_callable=io.StringIO), \
                    mock.patch("sys.stderr", new_callable=io.StringIO):
                code = coverage.main(["--suites", "unit,claims", "--json", str(out)])
            report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "failed")
        # 도구는 판으로만 적는다. 설치 경로(기계마다 다르다)가 보고서에 들어가면 안 된다.
        self.assertNotIn("/opt/machine-specific", json.dumps(report["environment"]))
        self.assertNotIn("totals", report)
        self.assertEqual([s["suite"] for s in report["suites"]], ["unit"])
        text = coverage.render(report)
        self.assertIn("수치를 내지 않는다", text)
        self.assertIn("test_frontend_tables", text)


class ShimCoverage(unittest.TestCase):
    def test_shim_file_counts_and_summarize_shims_filter_non_shims(self):
        root = Path("/repo")
        data = export(
            entry("/repo/stdlib/salus/framing_shim.c", (8, 10), (3, 4)),
            entry("/repo/stdlib/salus/sqlite_shim.c", (12, 20), (2, 6)),
            entry("/repo/tests/prototype/shim_sanitizer_harness.c", (50, 50), (10, 10)),
            entry("/repo/runtime/abi/salus_rt_db.h", (1, 1), (0, 0)),
        )
        found = coverage.shim_file_counts(data, root=root)
        self.assertEqual(set(found), {"stdlib/salus/framing_shim.c", "stdlib/salus/sqlite_shim.c"})
        files, totals = coverage.summarize_shims(found)
        self.assertEqual([f["file"] for f in files], ["stdlib/salus/framing_shim.c", "stdlib/salus/sqlite_shim.c"])
        self.assertEqual(totals, {
            "lines": {"count": 30, "covered": 20, "percent": 66.67},
            "branches": {"count": 10, "covered": 5, "percent": 50.0},
        })

    def test_shims_only_skips_compiler_build_and_writes_shim_report(self):
        fake_shims = {
            "status": "passed",
            "harness": coverage.SHIM_HARNESS,
            "command": "clang ...",
            "seconds": 0.4,
            "files": [{"file": "stdlib/salus/framing_shim.c",
                       "lines": {"count": 10, "covered": 8, "percent": 80.0},
                       "branches": {"count": 4, "covered": 3, "percent": 75.0}}],
            "totals": {"lines": {"count": 10, "covered": 8, "percent": 80.0},
                       "branches": {"count": 4, "covered": 3, "percent": 75.0}},
            "warnings": [],
        }
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "shims.json"
            stdout = io.StringIO()
            with mock.patch.object(coverage, "find_tool", return_value="/usr/bin/llvm-cov"), \
                    mock.patch.object(coverage, "build", side_effect=AssertionError("compiler build must be skipped")), \
                    mock.patch.object(coverage, "measure_shims", return_value=fake_shims) as m_shims, \
                    mock.patch("sys.stdout", stdout), \
                    mock.patch("sys.stderr", new_callable=io.StringIO):
                code = coverage.main(["--shims-only", "--json", str(out)])
            self.assertEqual(code, 0)
            m_shims.assert_called_once()
            report = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(report["mode"], "shims-only")
            self.assertEqual(report["suites_run"], [])
            self.assertEqual(report["shims"]["totals"]["lines"]["covered"], 8)
            self.assertIn("합계(C99 심)", stdout.getvalue())

    def test_default_vs_with_shims_report_contract(self):
        passed = {"suite": "unit", "path": "tests/unit/test_frontend.py", "status": "passed", "returncode": 0,
                  "seconds": 0.5, "failures": [], "errors": [], "excluded": []}
        def fake_run_suite(suite, binary, **kwargs):
            prof_pattern = kwargs["env"]["LLVM_PROFILE_FILE"]
            self.assertIn("%p", prof_pattern)
            self.assertNotIn("%4m", prof_pattern)
            Path(prof_pattern.replace("%p", "0001")).write_bytes(b"fake")
            return dict(passed)
        fake_export = export(entry(str(coverage.PROTO / "frontend.cpp"), (4, 8), (2, 4)))
        fake_shims = {
            "status": "passed",
            "harness": coverage.SHIM_HARNESS,
            "command": "clang ...",
            "seconds": 0.3,
            "files": [],
            "totals": {"lines": {"count": 0, "covered": 0, "percent": None},
                       "branches": {"count": 0, "covered": 0, "percent": None}},
            "warnings": [],
        }
        with tempfile.TemporaryDirectory() as tmp:
            out_default = Path(tmp) / "default.json"
            out_with = Path(tmp) / "with_shims.json"
            with mock.patch.object(coverage, "find_tool", return_value="/usr/bin/llvm-cov"), \
                    mock.patch.object(coverage, "build", return_value=(Path("/x/salus"), 0.5, "make")), \
                    mock.patch.object(coverage.suite_runner, "run_suite", side_effect=fake_run_suite), \
                    mock.patch.object(coverage, "stray_profiles", return_value=set()), \
                    mock.patch.object(coverage, "outside_repository", return_value=[]), \
                    mock.patch.object(coverage, "export", return_value=(fake_export, [])), \
                    mock.patch.object(coverage, "source_files", return_value=["frontend.cpp"]), \
                    mock.patch.object(coverage, "makefile_lists", return_value=(["frontend.cpp"], [])), \
                    mock.patch.object(coverage, "measure_shims", return_value=fake_shims) as m_shims, \
                    mock.patch("sys.stdout", new_callable=io.StringIO), \
                    mock.patch("sys.stderr", new_callable=io.StringIO):
                code_def = coverage.main(["--suites", "unit", "--json", str(out_default)])
                self.assertEqual(code_def, 0)
                m_shims.assert_not_called()
                code_with = coverage.main(["--suites", "unit", "--with-shims", "--json", str(out_with)])
                self.assertEqual(code_with, 0)
                m_shims.assert_called_once()
            self.assertNotIn("shims", json.loads(out_default.read_text(encoding="utf-8")))
            self.assertIn("shims", json.loads(out_with.read_text(encoding="utf-8")))

    def test_shim_file_counts_includes_split_stdlib_c_units_and_skips_empty_wrappers(self):
        root = Path("/repo")
        data = export(
            entry("/repo/stdlib/salus/pacs_bridge_shim.c", (0, 0), (0, 0)),
            entry("/repo/stdlib/salus/pacs_part10.c", (15, 20), (4, 8)),
            entry("/repo/stdlib/salus/obs_audit_chain.c", (10, 10), (2, 4)),
            entry("/repo/stdlib/salus/framing_shim.c", (5, 10), (1, 2)),
        )
        found = coverage.shim_file_counts(data, root=root)
        self.assertEqual(
            set(found),
            {
                "stdlib/salus/framing_shim.c",
                "stdlib/salus/obs_audit_chain.c",
                "stdlib/salus/pacs_part10.c",
            },
        )
        files, totals = coverage.summarize_shims(found)
        self.assertEqual(
            [f["file"] for f in files],
            [
                "stdlib/salus/framing_shim.c",
                "stdlib/salus/obs_audit_chain.c",
                "stdlib/salus/pacs_part10.c",
            ],
        )
        self.assertEqual(totals["lines"], {"count": 40, "covered": 30, "percent": 75.0})
        self.assertEqual(totals["branches"], {"count": 14, "covered": 7, "percent": 50.0})

    def test_with_shims_folds_shims_into_unified_files_and_totals(self):
        passed = {"suite": "unit", "path": "tests/unit/test_frontend.py", "status": "passed", "returncode": 0,
                  "seconds": 0.5, "failures": [], "errors": [], "excluded": []}
        def fake_run_suite(suite, binary, **kwargs):
            prof_pattern = kwargs["env"]["LLVM_PROFILE_FILE"]
            self.assertIn("%p", prof_pattern)
            self.assertNotIn("%4m", prof_pattern)
            Path(prof_pattern.replace("%p", "0001")).write_bytes(b"fake")
            return dict(passed)
        fake_export = export(entry(str(coverage.PROTO / "frontend.cpp"), (4, 8), (2, 4)))
        fake_shims = {
            "status": "passed",
            "harness": coverage.SHIM_HARNESS,
            "command": "clang ...",
            "seconds": 0.3,
            "files": [{"file": "stdlib/salus/framing_shim.c",
                       "lines": {"count": 12, "covered": 6, "percent": 50.0},
                       "branches": {"count": 6, "covered": 3, "percent": 50.0}}],
            "totals": {"lines": {"count": 12, "covered": 6, "percent": 50.0},
                       "branches": {"count": 6, "covered": 3, "percent": 50.0}},
            "warnings": [],
        }
        with tempfile.TemporaryDirectory() as tmp:
            out_with = Path(tmp) / "with_shims.json"
            with mock.patch.object(coverage, "find_tool", return_value="/usr/bin/llvm-cov"), \
                    mock.patch.object(coverage, "build", return_value=(Path("/x/salus"), 0.5, "make")), \
                    mock.patch.object(coverage.suite_runner, "run_suite", side_effect=fake_run_suite), \
                    mock.patch.object(coverage, "stray_profiles", return_value=set()), \
                    mock.patch.object(coverage, "outside_repository", return_value=[]), \
                    mock.patch.object(coverage, "export", return_value=(fake_export, [])), \
                    mock.patch.object(coverage, "source_files", return_value=["frontend.cpp"]), \
                    mock.patch.object(coverage, "makefile_lists", return_value=(["frontend.cpp"], [])), \
                    mock.patch.object(coverage, "measure_shims", return_value=fake_shims), \
                    mock.patch("sys.stdout", new_callable=io.StringIO), \
                    mock.patch("sys.stderr", new_callable=io.StringIO):
                code = coverage.main(["--suites", "unit", "--with-shims", "--json", str(out_with)])
            self.assertEqual(code, 0)
            report = json.loads(out_with.read_text(encoding="utf-8"))
        self.assertEqual([f["file"] for f in report["files"]], ["frontend.cpp", "stdlib/salus/framing_shim.c"])
        self.assertEqual(report["totals"]["lines"], {"count": 20, "covered": 10, "percent": 50.0})
        self.assertEqual(report["totals"]["branches"], {"count": 10, "covered": 5, "percent": 50.0})

    def test_cov_runtime_objects_selects_runtime_only_cpp_objects(self):
        with tempfile.TemporaryDirectory() as tmp:
            proto = Path(tmp)
            bdir = proto / "build-coverage"
            bdir.mkdir()
            (bdir / "cov-rt-native_runtime.o").write_bytes(b"obj")
            (bdir / "cov-rt-scheduler.o").write_bytes(b"obj")
            (bdir / "cov-rt-monocypher.o").write_bytes(b"obj")
            with mock.patch.object(coverage, "PROTO", proto):
                objs = coverage.cov_runtime_objects(
                    "build-coverage",
                    sources=["runtime/scheduler.cpp", "cli/main.cpp"],
                    rt_sources=[
                        "runtime/scheduler.cpp",
                        "runtime/native_runtime.cpp",
                        "runtime/missing.cpp",
                        "third_party/monocypher/monocypher.c",
                    ],
                )
        self.assertEqual([p.name for p in objs], ["cov-rt-native_runtime.o"])

    def test_export_uses_input_files_manifest_for_large_raw_sets(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            raws = [work / f"p-{i}.profraw" for i in range(70)]
            seen = []

            def fake_run(cmd, **kwargs):
                seen.append(cmd)
                if "export" in cmd:
                    return subprocess.CompletedProcess(cmd, 0, stdout='{"data": []}', stderr="")
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

            with mock.patch.object(coverage.subprocess, "run", side_effect=fake_run):
                data, warnings = coverage.export("llvm-profdata", "llvm-cov", raws, work / "salus", work, "big")
            self.assertEqual(data, {"data": []})
            self.assertEqual(warnings, [])
            merge_cmd = seen[0]
            self.assertTrue(any(arg.startswith("--input-files=") for arg in merge_cmd), merge_cmd)
            manifest = work / "big.proflist"
            self.assertEqual(len(manifest.read_text(encoding="utf-8").splitlines()), 70)


if __name__ == "__main__":
    unittest.main()
