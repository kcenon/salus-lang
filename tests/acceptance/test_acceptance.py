"""tests/acceptance/*.feature의 수용 시나리오를 처리계에 실행한다(tools/verify.py --full의 acceptance 단계).

첫 인수로 처리계 실행 파일을 받는다(없으면 compiler/prototype/build/salus). 시나리오의 통과만 보지 않고, 기대값을 한 곳 바꾼
사본에서는 모든 시나리오가 실패하는지도 본다. 그래야 그러면 단계가 실제 출력과 무관하게 통과하는 시나리오(헛도는 시나리오)를 잡는다.
"""
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
SALUS = (Path(sys.argv[1]).resolve() if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
         else ROOT / "compiler/prototype/build/salus")
TOOL = ROOT / "tools/acceptance.py"

spec = importlib.util.spec_from_file_location("salus_acceptance_tool", TOOL)
acceptance = importlib.util.module_from_spec(spec)
spec.loader.exec_module(acceptance)


def run(paths):
    done = subprocess.run([sys.executable, "-B", str(TOOL), "--salus", str(SALUS), "--json", "-", *map(str, paths)],
                          cwd=ROOT, capture_output=True, text=True, timeout=600)
    report = json.loads(done.stdout) if done.stdout.strip().startswith("{") else None
    return done.returncode, report, done.stderr


def features():
    return sorted(HERE.glob("*.feature"))


def rewrite_last(feature_path, pattern, change):
    """시나리오마다 pattern에 맞는 마지막 단계 하나의 줄을 change(줄)로 바꾼 텍스트와 바꾼 시나리오 줄 번호를 돌려준다.
    배경 단계는 바꾸지 않는다(한 곳을 바꿔 모든 시나리오가 함께 실패하는 것은 시나리오별 구별력의 근거가 아니다)."""
    text = feature_path.read_text(encoding="utf-8")
    feature = acceptance.parse_feature(text, feature_path.name)
    lines, changed = text.split("\n"), set()
    for scenario in feature["scenarios"]:
        hits = [step for step in scenario["steps"] if re.fullmatch(pattern, step["text"])]
        if hits:
            index = hits[-1]["line"] - 1
            lines[index] = change(lines[index])
            changed.add(scenario["line"])
    return "\n".join(lines), changed


class AcceptanceScenarios(unittest.TestCase):
    def test_all_scenarios_pass_and_every_clause_has_evidence_or_a_reason(self):
        code, report, stderr = run([HERE])
        self.assertIsNotNone(report, stderr)
        failed = [(s["id"], s.get("detail")) for s in report["scenarios"] if s["status"] != "passed"]
        self.assertEqual(failed, [], "실패·정의되지 않음·미실행 시나리오")
        self.assertEqual(code, 0, stderr)
        # 이 디렉터리의 기능은 모두 통제 줄과 구절 기록을 둔다. 구절 상태는 통과이거나 사유가 적힌 근거 없음뿐이어야 한다.
        self.assertEqual(len(report["clauses"]), len(features()))
        for record in report["clauses"]:
            for clause in record["clauses"]:
                self.assertIn(clause["status"], ("passed", "no_evidence"), (record["hazard"], clause))
                if clause["status"] == "no_evidence":
                    self.assertTrue(clause["reason"].strip())

    def test_features_are_korean_and_tagged_with_one_hazard(self):
        for path in features():
            text = path.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("# language: ko\n"), path.name)
            feature = acceptance.parse_feature(text, path.name)
            hazards = [tag for tag in feature["tags"] if tag.startswith("@HZ-P0-")]
            self.assertEqual(len(hazards), 1, path.name)
            self.assertTrue(path.name.startswith(hazards[0][1:].lower() + "-"), "파일 이름은 위해 ID로 시작한다")

    def check_one_change_fails_each_scenario(self, pattern, change):
        with tempfile.TemporaryDirectory(prefix="salus-acceptance-harness-") as tmp:
            expected = set()
            for path in features():
                text, changed = rewrite_last(path, pattern, change)
                (Path(tmp) / path.name).write_text(text, encoding="utf-8")
                expected |= {(path.name, line) for line in changed}
            code, report, stderr = run([tmp])
            self.assertIsNotNone(report, stderr)
            self.assertEqual(code, 1, stderr)
            for scenario in report["scenarios"]:
                key = (scenario["feature"], scenario["line"])
                if key in expected:
                    self.assertEqual(scenario["status"], "failed", f"기대값을 바꿨는데 통과했다: {scenario['id']}")
                else:
                    self.assertEqual(scenario["status"], "passed", scenario["id"])
            return expected

    def test_changing_one_expected_exit_code_fails_every_scenario(self):
        # 시나리오마다 마지막 "종료 코드는 N이다"의 N을 0↔1로 바꾼다. 모든 시나리오가 이 단계를 가지므로 전부 실패해야 한다.
        changed = self.check_one_change_fails_each_scenario(
            r"종료 코드는 \d+이다", lambda line: re.sub(r"(\d+)이다", lambda m: f"{1 - min(int(m.group(1)), 1)}이다", line))
        total = sum(len(acceptance.parse_feature(p.read_text(encoding="utf-8"), p.name)["scenarios"]) for p in features())
        self.assertEqual(len(changed), total, "종료 코드 단계가 없는 시나리오가 있다")

    def test_changing_one_expected_diagnostic_line_fails_those_scenarios(self):
        # 진단 단계가 있는 시나리오마다 마지막 진단의 행 번호를 하나 늘린다. 위치를 보지 않는 단계 정의를 잡는다.
        changed = self.check_one_change_fails_each_scenario(
            r"진단은 \d+행 \S+열의 E_[A-Z_]+이다", lambda line: re.sub(r"(\d+)행", lambda m: f"{int(m.group(1)) + 1}행", line))
        self.assertTrue(changed)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + [argument for argument in sys.argv[1:] if argument.startswith("-")])
