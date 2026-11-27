"""tests/·review/ 아래의 모든 test_*.py가 `tools/verify.py --full`의 단계이거나 사유가 적힌 제외 목록에 있는지 본다.

새 시험 파일을 만들고 full_stages()에 등록하지 않으면 그 파일은 `--full`에서 한 번도 돌지 않는다. 이 시험은 그 누락,
제외 목록과 단계의 중복, 지워진 파일을 가리키는 낡은 항목을 잡는다. 단계를 실행하지 않고 격리된 사본의
full_stages()가 내는 명령만 읽는다(새니타이저 빌드 디렉터리를 저장소 안에 만들지 않게 한다).
"""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SCOPES = ("tests", "review")
PROBE = ("import json, runpy, sys\nfrom pathlib import Path\n"
         "module = runpy.run_path(sys.argv[1])\n"
         "stages = [[stage[0], stage[2]] for stage in module['full_stages'](Path('salus'))]\n"
         "print(json.dumps({'stages': stages, 'excluded': module['UNSTAGED_SUITES']}, ensure_ascii=False))\n")


def suite_files(root):
    """root의 SCOPES 아래에서 test_*.py를 찾아 저장소 기준 상대 경로로 돌려준다."""
    return {path.relative_to(root).as_posix()
            for scope in SCOPES if (root / scope).is_dir()
            for path in (root / scope).rglob("test_*.py") if "__pycache__" not in path.parts}


def staged_files(stages):
    """단계 명령에서 SCOPES 아래의 Python 시험 경로를 모은다."""
    return {arg for _, argv in stages if isinstance(argv, list)
            for arg in argv if arg.endswith(".py") and arg.split("/", 1)[0] in SCOPES}


def registry_problems(found, staged, excluded):
    """(등록 누락, 단계와 제외 목록의 중복, 없는 파일을 가리키는 항목, 사유가 빈 제외 항목)."""
    return (sorted(found - staged - set(excluded)), sorted(staged & set(excluded)),
            sorted((staged | set(excluded)) - found),
            sorted(path for path, reason in excluded.items() if not (isinstance(reason, str) and reason.strip())))


def probe_stages():
    with tempfile.TemporaryDirectory() as tmp:
        checkout = Path(tmp)
        shutil.copytree(ROOT / "tools", checkout / "tools", ignore=shutil.ignore_patterns("__pycache__"))
        (checkout / "compiler/prototype").mkdir(parents=True)
        run = subprocess.run([sys.executable, "-IB", "-c", PROBE, str(checkout / "tools/verify.py")],
                             cwd=checkout, capture_output=True, text=True, timeout=60)
        if run.returncode != 0:
            raise AssertionError(run.stderr)
        return json.loads(run.stdout)


class SuiteRegistry(unittest.TestCase):
    def test_every_suite_is_staged_or_excluded_with_a_reason(self):
        report = probe_stages()
        missing, both, stale, blank = registry_problems(
            suite_files(ROOT), staged_files(report["stages"]), report["excluded"])
        self.assertEqual(missing, [], "tools/verify.py의 full_stages()나 UNSTAGED_SUITES(사유와 함께)에 등록하라")
        self.assertEqual(both, [], "단계로 돌리는 파일은 제외 목록에서 빼라")
        self.assertEqual(stale, [], "지워졌거나 옮겨진 파일을 가리키는 등록이다")
        self.assertEqual(blank, [], "제외 사유가 비었다")

    def test_a_nested_unregistered_file_is_reported(self):
        # 재귀하지 않는 탐색이나 제외 목록을 단계로 잘못 세는 구현을 구별한다. 깊은 하위 디렉터리의 새 파일 하나만
        # 남고, 단계로 돌리는 파일과 제외한 파일은 누락으로 나오지 않아야 한다.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("tests/a/test_staged.py", "tests/a/b/c/test_new.py", "review/x/test_model.py"):
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_text("", encoding="utf-8")
            stages = [["a", ["python3", "-IB", "tests/a/test_staged.py", "salus"]], ["build", "make"]]
            excluded = {"review/x/test_model.py": "검토 기록", "tests/gone/test_old.py": ""}
            self.assertEqual(registry_problems(suite_files(root), staged_files(stages), excluded),
                             (["tests/a/b/c/test_new.py"], [], ["tests/gone/test_old.py"], ["tests/gone/test_old.py"]))


if __name__ == "__main__":
    unittest.main()
