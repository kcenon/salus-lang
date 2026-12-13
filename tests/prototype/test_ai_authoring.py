"""Opus 초안 작성과 검토자 채점 프로토콜의 오프라인 회귀 테스트다."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
STUDY = ROOT / "review/ai-authoring"
sys.path.insert(0, str(STUDY))
import collect
from protocol import Trial, job_events, plan
import replay

COMPILER = ROOT / "compiler/prototype/build/salus"
SAMPLES = STUDY / "observed"


def command(*args):
    return subprocess.run([sys.executable, "-IB", str(STUDY / "replay.py"), *args],
                          text=True, capture_output=True, timeout=90)


class Authoring(unittest.TestCase):
    def test_only_the_recorded_comment_revision_can_replay_the_old_protocol(self):
        # 실제 관측 기록에서 지문을 읽어야 원본이나 현재 파일이 잘못 바뀌었을 때 검출할 수 있다.
        record = SAMPLES / "original" / "latency-while-1" / "call.json"
        archived = json.loads(record.read_text(encoding="utf-8"))["protocol_sha256"]
        source = (STUDY / "protocol.py").read_bytes()
        current = collect.digest(source)
        self.assertNotEqual(archived, current)
        self.assertTrue(collect.matches_protocol(archived))
        self.assertTrue(collect.matches_protocol(current))
        self.assertFalse(collect.matches_protocol("0" * 64))
        with tempfile.TemporaryDirectory() as tmp, patch.object(collect, "HERE", Path(tmp)):
            (Path(tmp) / "protocol.py").write_bytes(source + b"\n")
            self.assertFalse(collect.matches_protocol(archived))
            self.assertFalse(collect.matches_protocol(current))

    def test_offline_replay_preserves_all_first_attempts_and_calculates_matched_differences(self):
        result = command("--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["compiler_sha256"], collect.digest(COMPILER.read_bytes()))
        original, explicit = report["runs"]
        self.assertEqual([original["brief"], explicit["brief"]], ["original", "module-line"])
        names = [t.name for t in plan()]
        for series in (original, explicit):
            self.assertEqual([r["id"] for r in series["trials"]], names)
            self.assertTrue(all(r["review"] is None for r in series["trials"]))
            self.assertEqual(len(series["pairs"]), 4)
        for row in original["trials"]:
            self.assertFalse(row["first"]["compiled"])
            self.assertIn("draft.sal:1:1: [E_SYNTAX]", row["first"]["diagnostic"])
            self.assertIsNone(row["first"]["formatted_bytes"])
        self.assertTrue(all(p["for_minus_while"] is None for p in original["pairs"]))
        for row in explicit["trials"]:
            grade = row["first"]
            self.assertTrue(grade["passed"], row)
            self.assertEqual(grade["engines"], dict(ast="passed", mir="passed", native="passed"))
            self.assertEqual(grade["unit_rejections"], [True, True] if row["case"] == "latency" else [])
        for pair in explicit["pairs"]:
            sides = {r["style"]: r for r in explicit["trials"]
                     if (r["case"], r["repeat"]) == (pair["case"], pair["repeat"])}
            data = pair["for_minus_while"]
            self.assertEqual(data["formatted_bytes"],
                             sides["for"]["first"]["formatted_bytes"] - sides["while"]["first"]["formatted_bytes"])
            self.assertEqual(data["output_tokens"],
                             sides["for"]["tokens"]["outputTokens"] - sides["while"]["tokens"]["outputTokens"])
        a, b = explicit["trials"][:2]
        b["model"] += "-different"
        self.assertIsNone(replay.paired([a, b])[0]["for_minus_while"])

    def test_module_only_repairs_are_separate_from_original_attempts_and_review_can_be_partial(self):
        with tempfile.TemporaryDirectory() as tmp:
            reviewed = Path(tmp)
            for trial in plan():
                draft, _ = collect.read_trial(SAMPLES / "original", trial)
                (reviewed / (trial.name + ".sal")).write_text("module study;\n" + draft, encoding="utf-8")
            args = [SAMPLES / "original", "--reviewed", reviewed, "--require-pass", "--json"]
            complete = command(*args)
            self.assertEqual(complete.returncode, 0, complete.stderr)
            for row in json.loads(complete.stdout)["runs"][0]["trials"]:
                self.assertFalse(row["first"]["passed"])
                self.assertTrue(row["review"]["grade"]["passed"])
                self.assertEqual((row["review"]["basis"], row["review"]["added_lines"],
                                  row["review"]["removed_lines"]), ("raw", 1, 0))
            (reviewed / "latency-while-1.sal").unlink()
            partial = command(*args)
            self.assertEqual(partial.returncode, 1, partial.stderr)
            self.assertIsNone(json.loads(partial.stdout)["runs"][0]["trials"][0]["review"])
            # 공백만 바꾼 수정본은 포매팅 후 변경 사항이 0개다.
            for path in reviewed.glob("*.sal"):
                path.unlink()
            name = "latency-for-1"
            source = (SAMPLES / "module-line" / name / "draft.sal").read_text()
            (reviewed / (name + ".sal")).write_text("\n\n" + source + "\n", encoding="utf-8")
            rows = replay.replay(SAMPLES / "module-line", COMPILER, reviewed)["trials"]
            supplied = next(r["review"] for r in rows if r["id"] == name)
            self.assertEqual((supplied["basis"], supplied["added_lines"], supplied["removed_lines"],
                              supplied["grade"]["passed"]), ("formatted", 0, 0, True))
            self.assertEqual(replay.changes("a\nb\n", "a\nc\nd\n"), {"added_lines": 2, "removed_lines": 1})

    def test_rejects_wrong_boundary_wrong_priority_wrong_module_and_return_type(self):
        latency = Trial("latency", "for", 1)
        source, _ = collect.read_trial(SAMPLES / "module-line", latency)
        wrong = source.replace(">=", ">")
        self.assertNotEqual(source, wrong)
        grade, _ = replay.grade(latency, wrong, COMPILER)
        self.assertTrue(grade["compiled"])
        self.assertEqual(set(grade["engines"].values()), {"unexpected stdout"})
        jobs = Trial("jobs", "for", 1)
        source, _ = collect.read_trial(SAMPLES / "module-line", jobs)
        altered = source.replace("Priority::High", "Priority::Low")
        grade, _ = replay.grade(jobs, altered, COMPILER)
        self.assertFalse(grade["passed"])
        self.assertEqual(set(grade["engines"].values()), {"unexpected trace"})
        altered = source.replace("module study;", "module another;")
        altered = altered.replace("last: i32) {", "last: i32) -> i32 {")
        altered = altered.rstrip()[:-1] + "    7\n}"
        grade, _ = replay.grade(jobs, altered, COMPILER)
        self.assertTrue(grade["compiled"])
        self.assertFalse(grade["module_ok"])
        self.assertFalse(grade["signature_ok"])
        self.assertFalse(grade["passed"])

    # 실행 결과가 맞아도 주석 속 순회 키워드를 실제 루프로 세지 않도록 판정 근거를 구문과 연결한다.
    def test_comments_cannot_fake_loop_style_and_duplicate_starts_fail_even_with_matching_output(self):
        def style(body):
            return replay.source_form("module study; fn main() {" + body + "}", "while")
        self.assertEqual(style('/* for */ io::println("for"); while false {}'), (True, True))
        self.assertEqual(style('// while\n for _ in 0..0 {}'), (True, False))
        order, priorities = job_events()
        lines = [f"task=0 {op} child={child}" for op, child in order]
        lines += [f"task={child} job-start priority={p}" for child, p in priorities.items()]
        self.assertTrue(replay.matches_jobs("\n".join(lines)))
        self.assertFalse(replay.matches_jobs("\n".join(lines + lines[-1:])))
        a, b = lines[:2]
        self.assertFalse(replay.matches_jobs("\n".join([b, a] + lines[2:])))

    # 중단 후 재개해도 통과하지 못한 첫 초안까지 관측 원본으로 보관해야 첫 시도 성공률이 보존된다.
    def test_collection_resumes_after_interruption_without_regenerating_a_failed_draft(self):
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp)
            called = []

            def generate(cli, version, trial, root, brief):
                called.append(trial.name)
                if len(called) == 2:
                    raise RuntimeError("interrupted")
                shutil.copytree(SAMPLES / brief / trial.name, root / trial.name)

            with patch.object(collect, "generate", side_effect=generate):
                with self.assertRaisesRegex(RuntimeError, "interrupted"):
                    collect.collect(dest, sys.executable, "original")
                collect.collect(dest, sys.executable, "original")
            names = [t.name for t in plan()]
            self.assertEqual(called, names[:2] + names[1:])
            collect.collect(dest, "nonexistent-claude", "original")
            with self.assertRaisesRegex(ValueError, "fingerprint"):
                collect.collect(dest, "nonexistent-claude", "module-line")
            (dest / names[-1] / "draft.sal").write_text("// changed\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "fingerprint"):
                collect.collect(dest, "nonexistent-claude", "original")


if __name__ == "__main__":
    unittest.main()
