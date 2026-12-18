"""tools/acceptance.py(수용 시나리오 실행기)의 파서, 태그·ID 검사, 집계를 시험한다.

처리계 대신 출력을 정해 둔 가짜 실행 파일을 쓰므로 빌드가 필요 없다. 사례마다 그 사례가 없으면 놓칠 결함을 주석으로 적었다.
"""
import importlib.util
import io
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
import textwrap
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("salus_acceptance_tool_under_test", ROOT / "tools/acceptance.py")
acc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(acc)

# 실제 위해 행렬 대신 쓰는 대장이다. HZ-P0-01은 실행 사례가 있고 HZ-P0-90은 design_only(사례 없음)다.
REGISTRY = {"HZ": {"HZ-P0-01": {"id": "HZ-P0-01", "control": "덧셈을 거부한다. 나눗셈은 받는다.", "cases": ["unit"]},
                   "HZ-P0-90": {"id": "HZ-P0-90", "control": "설계만 있는 통제다.", "cases": []}},
            "RC": None, "REQ": None, "sources": {"HZ": "spec/p0-hazards.md"}}

# 인수를 보고 정해 둔 출력을 내는 가짜 처리계다. check는 E_UNIT 진단, run은 실행기 이름에 따라 출력, build는 실행 파일을 만든다.
# 신호 종료 대역은 SIGKILL로 끝난다. SIGSEGV·SIGABRT처럼 macOS가 크래시 보고(~/Library/Logs/DiagnosticReports)를 만드는
# 신호를 쓰면 시험을 돌릴 때마다 Python·bash 크래시 보고가 쌓인다. 실행기가 보는 것은 음수 종료 코드(신호 종료)뿐이다.
FAKE = r'''import os, signal, sys, time
args = sys.argv[1:]
if os.environ.get("FAKE_SIGNAL") == "salus" and args[0] != "build":
    os.kill(os.getpid(), signal.SIGKILL)
if os.environ.get("FAKE_SLEEP"):
    time.sleep(float(os.environ["FAKE_SLEEP"]))
if args[0] == "check":
    sys.stderr.write("main.sal:3:7: [E_UNIT] cannot add mass and time\n"); sys.exit(1)
if args[0] == "run":
    engine = args[args.index("--engine") + 1]
    data = open("input.txt").read() if "--input" in args else ""
    sys.stdout.write("hello\n" + data)
    sys.stderr.write("audit:first\naudit:second\n")
    sys.exit(0 if os.environ.get("FAKE_MIR_DIFFERS") != "1" or engine != "mir" else 3)
if args[0] == "build":
    release = "--release" in args
    out = args[args.index("-o") + 1]
    with open(out, "w") as f:
        if os.environ.get("FAKE_SIGNAL") == ("release" if release else "native"):
            f.write("#!/bin/sh\nkill -KILL $$\n")
        elif release and os.environ.get("FAKE_RELEASE_DIFFERS") == "1":
            f.write("#!/bin/sh\nprintf 'hello\\n'; cat; printf 'audit:first\\naudit:second\\n' >&2\nexit 4\n")
        else:
            f.write("#!/bin/sh\nprintf 'hello\\n'; cat; printf 'audit:first\\naudit:second\\n' >&2\n")
    os.chmod(out, 0o755)
'''


def feature(text):
    return textwrap.dedent(text).lstrip("\n")


class Fixture(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="salus-acceptance-test-")
        self.dir = Path(self.tmp.name)
        self.salus = self.dir / "salus"
        self.salus.write_text(f"#!{sys.executable}\n" + FAKE, encoding="utf-8")
        self.salus.chmod(self.salus.stat().st_mode | stat.S_IEXEC)

    def tearDown(self):
        self.tmp.cleanup()

    def main(self, text, *argv, env=None):
        path = self.dir / "case.feature"
        path.write_text(feature(text), encoding="utf-8")
        out, err = io.StringIO(), io.StringIO()
        environment = {"SALUS_CLANGXX": sys.executable, **(env or {})}
        with mock.patch.object(acc, "load_registry", return_value=REGISTRY), mock.patch.dict(os.environ, environment), \
                redirect_stdout(out), redirect_stderr(err):
            code = acc.main([str(path), "--salus", str(self.salus), "--json", "-", *argv])
        report = json.loads(out.getvalue()) if out.getvalue().startswith("{") else None
        return code, report, err.getvalue()


KO = """
# language: ko
# 주석 줄은 건너뛴다
@HZ-P0-01 @기능태그
기능: 한국어 키워드
  기능 설명 줄이다

  배경:
    먼저 다음 Salus 소스가 있다
      \"\"\"
      module t;
        들여쓴 줄
      끝 \\\"\\\"\\\"
      \"\"\"

  @시나리오태그
  시나리오: 첫 시나리오
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 3행 7열의 E_UNIT이다
    하지만 진단 설명에 "mass" 문자열이 있다
    단 표준 출력은 비어 있다
    * 진단이 있다고 적은 줄

  시나리오 개요: <이름> 개요
    만약 <실행기> 실행기로 실행하면
    그러면 표준 출력은 다음과 같다
      ```
      <출력>
      ```
    그리고 감사 줄은 차례대로 다음과 같다
      | <감사> |
      | a\\|b  |

    @예태그
    예:
      | 이름 | 실행기 | 출력  | 감사  |
      | 가   | AST    | hello | first |
      | 나   | MIR    | bye   | x     |

    예: 두 번째 표
      | 이름 | 실행기 | 출력 | 감사 |
      | 다   | 네이티브 | z  | y    |
"""

EN = """
# language: en
@HZ-P0-01
Feature: English keywords
  Background:
    Given 다음 Salus 소스가 있다
      \"\"\"
      module t;
      \"\"\"
  Scenario: one
    When 처리계로 검사하면
    Then 종료 코드는 1이다
    And 진단은 3행 7열의 E_UNIT이다
    But 표준 출력은 비어 있다
  Scenario Outline: two <n>
    When 처리계로 검사하면
    Then 종료 코드는 <n>이다
    * 진단은 3행 7열의 E_UNIT이다
    Examples:
      | n |
      | 1 |
"""


class Parser(unittest.TestCase):
    def test_korean_keywords_background_outline_docstring_table_and_tags(self):
        # 키워드 표의 누락(먼저·만약·하지만·단·*), 그리고/하지만이 앞 단계의 종류를 잇지 않는 구현, 개요의 자리 표시자를
        # 단계 본문·문서 문자열·표에서 바꾸지 않는 구현, 여러 예 표와 예 태그의 상속을 놓치는 구현을 구별한다.
        parsed = acc.parse_feature(feature(KO), "ko.feature")
        self.assertEqual(parsed["language"], "ko")
        self.assertEqual(parsed["tags"], ["@HZ-P0-01", "@기능태그"])
        self.assertEqual([d["text"] for d in parsed["description"]], ["기능 설명 줄이다"])
        first = parsed["scenarios"][0]
        self.assertEqual([(s["keyword"], s["kind"]) for s in first["steps"]],
                         [("만일", "when"), ("그러면", "then"), ("그리고", "then"), ("하지만", "then"), ("단", "then"),
                          ("*", "then")])
        # 문서 문자열은 여는 구분자의 들여쓰기만큼 지우고, 안쪽 들여쓰기와 이스케이프한 구분자를 보존한다.
        self.assertEqual(parsed["background"]["steps"][0]["docstring"], 'module t;\n  들여쓴 줄\n끝 """')
        pickles = acc.expand(parsed)
        self.assertEqual([p["name"] for p in pickles], ["첫 시나리오", "가 개요", "나 개요", "다 개요"])
        second = pickles[1]
        self.assertEqual(second["tags"], ["@HZ-P0-01", "@기능태그", "@예태그"])
        self.assertEqual(pickles[3]["tags"], ["@HZ-P0-01", "@기능태그"])  # 두 번째 표에는 태그가 없다
        self.assertEqual(pickles[0]["tags"], ["@HZ-P0-01", "@기능태그", "@시나리오태그"])
        self.assertEqual([s["text"] for s in second["steps"]][:2], ["다음 Salus 소스가 있다", "AST 실행기로 실행하면"])
        self.assertEqual(second["steps"][2]["docstring"], "hello")
        self.assertEqual(second["steps"][3]["table"], [["first"], ["a|b"]])
        self.assertNotEqual(pickles[1]["id"], pickles[2]["id"])
        self.assertTrue(pickles[1]["id"].endswith(f":{pickles[1]['example_line']}"))

    def test_english_keywords(self):
        # 언어 머리 줄에 따라 키워드 표를 고르는지, Scenario Outline이 Scenario보다 먼저 맞는지 본다.
        parsed = acc.parse_feature(feature(EN), "en.feature")
        self.assertEqual([s["kind"] for s in parsed["scenarios"]], ["scenario", "outline"])
        self.assertEqual([s["kind"] for s in parsed["scenarios"][0]["steps"]], ["when", "then", "then", "then"])
        self.assertEqual(acc.expand(parsed)[1]["steps"][2]["text"], "종료 코드는 1이다")

    def test_unsupported_or_misplaced_syntax_is_rejected(self):
        # 조용히 넘기면 그 아래 시나리오의 범위나 단계가 사라지는 구문이다. 각 줄이 오류로 나와야 한다.
        head = "# language: ko\n@HZ-P0-01\n기능: f\n"
        cases = {
            "규칙(Rule)": head + "  규칙: r\n  시나리오: s\n    만일 처리계로 검사하면\n",
            "알 수 없는 줄": head + "  시나리오: s\n    만일 처리계로 검사하면\n    아무 문장\n",
            "닫히지 않은": head + "  시나리오: s\n    조건 다음 Salus 소스가 있다\n      \"\"\"\n      x\n",
            "예 표가 없다": head + "  시나리오 개요: s\n    만일 처리계로 검사하면\n",
            "개요 아래에만": head + "  시나리오: s\n    만일 처리계로 검사하면\n    예:\n      | a |\n      | 1 |\n",
            "배경에는 태그": head + "  @t\n  배경:\n    조건 다음 Salus 소스가 있다\n",
            "하나만": head + "  시나리오: s\n    만일 처리계로 검사하면\n기능: g\n",
            "지원하지 않는 언어": "# language: fr\nFonctionnalité: f\n",
            "첫 단계": head + "  시나리오: s\n    그리고 처리계로 검사하면\n",
            "예 표 뒤에는": head + "  시나리오 개요: s\n    만일 처리계로 검사하면\n    예:\n      | a |\n      | 1 |\n"
                          "    그러면 종료 코드는 1이다\n",
            "칸 수": head + "  시나리오 개요: s\n    만일 처리계로 검사하면\n    예:\n      | a | b |\n      | 1 |\n",
            "단계가 없는": head + "  시나리오: s\n",
            "시나리오가 없는": head,
            "영어 키워드": head + "  Scenario: s\n    When 처리계로 검사하면\n",
        }
        for expected, text in cases.items():
            with self.subTest(expected):
                with self.assertRaises(acc.FeatureError) as raised:
                    acc.parse_feature(text, "bad.feature")
                message = str(raised.exception)
                self.assertTrue(message.startswith("bad.feature:"), message)
                if expected != "영어 키워드":
                    self.assertIn(expected, message)

    def test_scenarios_without_an_outcome_after_the_last_action_are_rejected(self):
        # 단계 종류를 보지 않으면 조건만, 조건 + 만일만 있는 시나리오가 아무것도 단언하지 않고 통과로 집계된다. 그리고는 앞
        # 단계의 종류를 이으므로 만일 뒤의 그리고는 그러면이 아니다. 배경의 그러면은 시나리오의 단언을 대신하지 않는다.
        head = "# language: ko\n@HZ-P0-01\n기능: f\n"
        source = "    조건 다음 Salus 소스가 있다\n      \"\"\"\n      module t;\n      \"\"\"\n"
        rejected = {
            "조건만": (head + "  시나리오: s\n" + source, "만일 단계가 없는"),
            "조건과 만일": (head + "  시나리오: s\n" + source + "    만일 처리계로 검사하면\n", "그러면 단계가 없다"),
            "만일 뒤 그리고": (head + "  시나리오: s\n    만일 처리계로 검사하면\n    그리고 세 실행기로 실행하면\n",
                            "그러면 단계가 없다"),
            "마지막 만일 뒤가 빔": (head + "  시나리오: s\n    만일 처리계로 검사하면\n    그러면 종료 코드는 1이다\n"
                              "    만일 세 실행기로 실행하면\n", "그러면 단계가 없다"),
            "배경의 그러면": (head + "  배경:\n    만일 처리계로 검사하면\n    그러면 종료 코드는 1이다\n"
                          "  시나리오: s\n" + source, "만일 단계가 없는"),
            "개요": (head + "  시나리오 개요: s <n>\n    만일 처리계로 검사하면\n    예:\n      | n |\n      | 1 |\n",
                   "그러면 단계가 없다"),
        }
        for name, (text, expected) in rejected.items():
            with self.subTest(name), self.assertRaises(acc.FeatureError) as raised:
                acc.parse_feature(text, "bad.feature")
            self.assertIn(expected, str(raised.exception))
        # 그러면 뒤의 그리고·하지만은 그러면 종류다. 그러면이 하나라도 마지막 만일 뒤에 있으면 받는다.
        accepted = head + "  시나리오: s\n    만일 처리계로 검사하면\n    그리고 세 실행기로 실행하면\n    그러면 종료 코드는 1이다\n"
        self.assertEqual([s["kind"] for s in acc.parse_feature(accepted, "ok.feature")["scenarios"][0]["steps"]],
                         ["when", "when", "then"])

    def test_outline_placeholders_must_match_the_examples_header(self):
        # 오타 난 자리 표시자는 바뀌지 않고 글자 그대로 소스에 남아 다른 프로그램을 시험하게 된다. 쓰이지 않는 열은 표의
        # 값이 시나리오에 닿지 않는다는 뜻이다. 둘 다 형식 오류여야 한다. 소스의 제네릭 인수(`Phi<str>`)는 자리 표시자가 아니다.
        head = "# language: ko\n@HZ-P0-01\n기능: f\n  시나리오 개요: s <이름>\n"
        steps = ("    조건 다음 Salus 소스가 있다\n      \"\"\"\n      fn f(v: Phi<str>) -> <형식> { v }\n      \"\"\"\n"
                 "    만일 처리계로 검사하면\n    그러면 종료 코드는 <코드>이다\n")
        good = head + steps + "    예:\n      | 이름 | 형식 | 코드 |\n      | 가   | i32  | 1    |\n"
        pickle = acc.expand(acc.parse_feature(good, "ok.feature"))[0]
        self.assertEqual(pickle["steps"][0]["docstring"], "fn f(v: Phi<str>) -> i32 { v }")
        bad = {
            "예 표에 없는 자리 표시자": good.replace("| 이름 | 형식 | 코드 |", "| 이름 | 형식 | 코두 |"),
            "쓰이지 않는 예 표 열": good.replace("| 이름 | 형식 | 코드 |\n      | 가   | i32  | 1    |",
                                          "| 이름 | 형식 | 코드 | 남는 열 |\n      | 가   | i32  | 1    | x |"),
            "문서 문자열의 오타": good.replace("-> <형식>", "-> <형시>"),
        }
        expected = {"예 표에 없는 자리 표시자": "예 표에 없는 자리 표시자가 쓰였다: <코드>",
                    "쓰이지 않는 예 표 열": "쓰이지 않는 예 표 열이 있다: 남는 열",
                    "문서 문자열의 오타": "예 표에 없는 자리 표시자가 쓰였다: <형시>"}
        for name, text in bad.items():
            with self.subTest(name), self.assertRaises(acc.FeatureError) as raised:
                acc.parse_feature(text, "bad.feature")
            self.assertIn(expected[name], str(raised.exception))

    def test_docstring_media_type_is_rejected(self):
        # `"""json`의 json을 버리면 작성자가 기대한 해석과 실제 비교(문자열 전체)가 달라진다.
        text = ("# language: ko\n@HZ-P0-01\n기능: f\n  시나리오: s\n    조건 다음 Salus 소스가 있다\n"
                "      {fence}sal\n      module t;\n      {fence}\n    만일 처리계로 검사하면\n    그러면 종료 코드는 1이다\n")
        for fence in ('"""', "```"):
            with self.subTest(fence), self.assertRaises(acc.FeatureError) as raised:
                acc.parse_feature(text.replace("{fence}", fence), "bad.feature")
            self.assertIn("매체 형식 표기 'sal'", str(raised.exception))

    def test_tag_expressions(self):
        # 우선순위(not > and > or)와 괄호를 틀리게 묶는 구현을 구별한다.
        tags = ["@a", "@b"]
        self.assertTrue(acc.tag_filter("@a and @b")(tags))
        self.assertFalse(acc.tag_filter("@a and not @b")(tags))
        self.assertTrue(acc.tag_filter("@c or @a and @b")(tags))
        self.assertFalse(acc.tag_filter("(@c or @a) and @d")(tags))
        self.assertTrue(acc.tag_filter("not (@c or @d)")(tags))
        for bad in ("", "@a and", "(@a", "a", "@a @b"):
            with self.subTest(bad), self.assertRaises(ValueError):
                acc.tag_filter(bad)


CONTROL = """
# language: ko
@HZ-P0-01
기능: 통제 기록
  통제: 덧셈을 거부한다. 나눗셈은 받는다.
  구절 1: 덧셈을 거부한다
  구절 2: 나눗셈은 받는다
  근거 없음 2: 이 시제품에 없다

  @구절-1
  시나리오: s
    조건 다음 Salus 소스가 있다
      \"\"\"
      module t;
      \"\"\"
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
"""


class Registry(unittest.TestCase):
    def validate(self, text, registry=REGISTRY):
        return acc.validate([acc.parse_feature(feature(text), "c.feature")], registry)

    def test_unknown_or_forbidden_id_tags_are_rejected(self):
        # 없는 위해 ID, 형식이 틀린 ID, 주장 ID, 등록 문서가 없는 RC·REQ ID를 통과시키면 추적표가 가짜 대응을 낸다.
        base = feature(CONTROL)
        for tag, expected in (("@HZ-P0-99", "없는 ID"), ("@HZ-01", "형식"), ("@CL-03", "주장 대장"),
                              ("@RC-CAPACITY", "등록한 문서가 없어"), ("@REQ-BATCH", "등록한 문서가 없어"),
                              ("@hz-p0-01", "형식")):
            with self.subTest(tag):
                text = base.replace("  @구절-1\n", f"  @구절-1 {tag}\n")
                with self.assertRaises(acc.FeatureError) as raised:
                    self.validate(text)
                self.assertIn(expected, str(raised.exception))

    def test_requirement_and_control_ids_are_supported_when_a_registry_exists(self):
        # RC·REQ는 지원만 한다. 대장이 주어지면 같은 규칙으로 받아야 한다(접두어별 처리가 HZ에 묶이지 않았는지).
        registry = {**REGISTRY, "RC": {"RC-CAPACITY"}, "REQ": {"REQ-BATCH"}}
        text = feature(CONTROL).replace("  @구절-1\n", "  @구절-1 @RC-CAPACITY @REQ-BATCH\n")
        records = self.validate(text, registry)
        self.assertEqual(records[0]["hazard"], "HZ-P0-01")

    def test_clause_records(self):
        # 구절마다 시나리오나 근거 없음 사유가 있어야 하고, 통제 문장이 위해 표와 같아야 한다. 하나라도 빠지면 구절별
        # 실행 근거라는 이 도구의 산출물이 조용히 비게 된다.
        record = self.validate(CONTROL)[0]
        self.assertEqual([(c["number"], c.get("no_evidence")) for c in record["clauses"]], [(1, None), (2, "이 시제품에 없다")])
        bad = {
            "다르다": CONTROL.replace("통제: 덧셈을 거부한다.", "통제: 뺄셈을 거부한다."),
            "근거 없음 기록도 없다": CONTROL.replace("  근거 없음 2: 이 시제품에 없다\n", ""),
            "@구절-N 태그": CONTROL.replace("  @구절-1\n", ""),
            "근거 없음으로 기록한": CONTROL.replace("  @구절-1\n", "  @구절-1 @구절-2\n"),
            "선언하지 않은": CONTROL.replace("  @구절-1\n", "  @구절-3\n"),
            "빠짐없이": CONTROL.replace("구절 2: 나눗셈은 받는다", "구절 3: 나눗셈은 받는다").replace("근거 없음 2", "근거 없음 3"),
        }
        for expected, text in bad.items():
            with self.subTest(expected), self.assertRaises(acc.FeatureError) as raised:
                self.validate(text)
            self.assertIn(expected, str(raised.exception))


SCENARIO = """
# language: ko
@HZ-P0-01
기능: 실행
  배경:
    조건 다음 Salus 소스가 있다
      \"\"\"
      module t;
      \"\"\"

{body}
"""


class Running(Fixture):
    def body(self, *scenarios):
        return SCENARIO.replace("{body}", "\n".join(textwrap.indent(feature(s), "  ") for s in scenarios))

    def test_steps_compare_actual_values(self):
        # 각 그러면 단계가 실제 값을 보는지 본다. 같은 시나리오를 기대값만 바꿔 다시 돌리면 실패해야 한다.
        passing = """
            시나리오: 검사와 실행
              조건 표준 입력이 다음과 같다
                \"\"\"
                world
                \"\"\"
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
              그리고 진단은 3행 7열의 E_UNIT이다
              그리고 진단 설명에 "mass" 문자열이 있다
              만일 세 실행기로 실행하면
              그러면 종료 코드는 0이다
              그리고 표준 출력은 다음과 같다
                \"\"\"
                hello
                world
                \"\"\"
              그리고 표준 출력에 "world" 문자열이 있다
              그리고 감사 줄은 차례대로 다음과 같다
                | first  |
                | second |
              그리고 진단이 없다
              그리고 세 실행기의 결과가 같다
              그리고 어느 출력에도 "SECRET" 문자열이 없다
        """
        code, report, err = self.main(self.body(passing))
        self.assertEqual((code, report["status"]), (0, "passed"), (err, report and report["scenarios"]))
        engines = [run["engine"] for run in report["scenarios"][0]["runs"]]
        self.assertEqual(engines, ["check", "ast", "mir", "native"])
        for old, new in (("진단은 3행 7열", "진단은 3행 8열"), ("E_UNIT이다", "E_TYPE이다"), ('"mass"', '"volume"'),
                         ("종료 코드는 0이다", "종료 코드는 2이다"), ("| second |", "| other  |"), ("                hello\n", "                hullo\n"),
                         ('"SECRET"', '"hello"'), ('"world" 문자열이 있다', '"world" 문자열이 없다')):
            with self.subTest(new):
                self.assertEqual(passing.count(old), 1, old)
                code, report, err = self.main(self.body(passing.replace(old, new)))
                self.assertEqual(code, 1, err)
                self.assertEqual(report["scenarios"][0]["status"], "failed")

    def test_engines_that_differ_fail_the_agreement_step_and_name_the_engine(self):
        # 세 실행기를 따로 보지 않고 첫 결과만 보는 구현을 구별한다.
        text = self.body("""
            시나리오: 불일치
              만일 세 실행기로 실행하면
              그러면 세 실행기의 결과가 같다
        """)
        code, report, _ = self.main(text, env={"FAKE_MIR_DIFFERS": "1"})
        self.assertEqual(code, 1)
        failed = [s for s in report["scenarios"][0]["steps"] if s["status"] == "failed"]
        self.assertIn("MIR", failed[0]["message"])

    def test_release_engine_and_four_engine_agreement(self):
        # 단일 릴리스 실행기와 네 실행기(AST/MIR/네이티브/릴리스) 동등성·차이·신호 종료를 구별한다.
        single = self.body("""
            시나리오: 릴리스 단독
              만일 릴리스 실행기로 실행하면
              그러면 종료 코드는 0이다
              그리고 표준 출력은 다음과 같다
                \"\"\"
                hello
                \"\"\"
        """)
        code, report, err = self.main(single)
        self.assertEqual((code, report["status"]), (0, "passed"), err)
        self.assertEqual([run["engine"] for run in report["scenarios"][0]["runs"]], ["release"])

        four = self.body("""
            시나리오: 네 실행기 동등
              만일 네 실행기로 실행하면
              그러면 종료 코드는 0이다
              그리고 네 실행기의 결과가 같다
        """)
        code, report, err = self.main(four)
        self.assertEqual((code, report["status"]), (0, "passed"), err)
        self.assertEqual([run["engine"] for run in report["scenarios"][0]["runs"]],
                         ["ast", "mir", "native", "release"])

        code, report, _ = self.main(four, env={"FAKE_RELEASE_DIFFERS": "1"})
        self.assertEqual(code, 1)
        failed = [s for s in report["scenarios"][0]["steps"] if s["status"] == "failed"]
        self.assertIn("릴리스", failed[0]["message"])

        sig_text = self.body("""
            시나리오: 릴리스 신호 종료
              만일 네 실행기로 실행하면
              그러면 표준 출력은 비어 있다
              그리고 네 실행기의 결과가 같다
        """)
        code, report, err = self.main(sig_text, env={"FAKE_SIGNAL": "release"})
        self.assertEqual(code, 2, err)
        scenario = report["scenarios"][0]
        self.assertEqual((report["status"], scenario["status"], scenario.get("error_kind")),
                         ("error", "error", "signal"))
        self.assertIn("SIGKILL", scenario["detail"])

    def test_three_vs_four_engine_agreement_mismatch(self):
        # 세 실행기 단계 뒤에 네 실행기 동등성 단언(및 반대)을 쓰면 실패한다.
        for when_word, then_word, expected in (
            ("세", "네", "네 실행기 실행이 아니다"),
            ("네", "세", "세 실행기 실행이 아니다"),
        ):
            with self.subTest(when_word=when_word, then_word=then_word):
                text = self.body(f"""
                    시나리오: 실행기 수 불일치
                      만일 {when_word} 실행기로 실행하면
                      그러면 {then_word} 실행기의 결과가 같다
                """)
                code, report, _ = self.main(text)
                self.assertEqual(code, 1)
                failed = [s for s in report["scenarios"][0]["steps"] if s["status"] == "failed"]
                self.assertIn(expected, failed[0]["message"])

    def test_undefined_steps_fail_and_skip_the_rest(self):
        # 정의되지 않은 단계를 건너뛰고 통과로 세면 문장만 그럴듯한 시나리오가 근거로 집계된다.
        text = self.body("""
            시나리오: 정의 없음
              만일 처리계로 검사하면
              그러면 처리계가 알아서 잘 거부한다
              그리고 종료 코드는 1이다
        """, """
            시나리오: 인수 모양이 다름
              만일 처리계로 검사하면
              그러면 표준 출력은 다음과 같다
        """)
        code, report, _ = self.main(text)
        self.assertEqual(code, 1)
        self.assertEqual(report["status"], "failed")
        first, second = report["scenarios"]
        self.assertEqual(first["status"], "undefined")
        self.assertEqual([s["status"] for s in first["steps"]], ["passed", "passed", "undefined", "skipped"])
        self.assertEqual(second["status"], "undefined")
        self.assertIn("문서 문자열", second["steps"][-1]["message"])
        self.assertEqual(report["counts"]["undefined"], 2)

    def test_zero_executed_scenarios_is_not_success(self):
        # 태그로 하나도 고르지 않았거나 모든 시나리오가 design_only 통제라 미실행이면 성공(0)으로 끝나지 않는다.
        text = self.body("""
            시나리오: s
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
        """)
        code, report, _ = self.main(text, "--tags", "@없는태그")
        self.assertEqual((code, report["counts"]["executed"], report["status"]), (2, 0, "error"))
        code, report, _ = self.main(text.replace("@HZ-P0-01", "@HZ-P0-90"))
        self.assertEqual(code, 2)
        self.assertEqual(report["scenarios"][0]["status"], "not_run")
        self.assertEqual(report["counts"]["executed"], 0)

    def test_report_maps_ids_to_scenarios_and_lists_controls_without_scenarios(self):
        text = self.body("""
            시나리오: s
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
        """)
        code, report, _ = self.main(text)
        self.assertEqual(code, 0)
        self.assertEqual(list(report["ids"]), ["HZ-P0-01"])
        self.assertEqual(report["controls_without_scenarios"], ["HZ-P0-90"])
        self.assertEqual(report["salus"], "salus")  # 저장소 밖의 경로는 이름만 남긴다(기계 고유 경로를 남기지 않는다)

    def test_processor_killed_by_a_signal_is_an_error_not_a_pass(self):
        # 신호로 죽은 실행은 출력이 비어 있어 "비어 있다"·"없다" 단언이 모두 맞는다. 종료 코드를 따로 보지 않으면 통과로
        # 집계된다. 처리계(check·run·build)와 빌드한 실행 파일 양쪽에서 실행 오류(종료 코드 2)여야 한다.
        text = self.body("""
            시나리오: 비어 있음만 본다
              만일 세 실행기로 실행하면
              그러면 표준 출력은 비어 있다
              그리고 진단이 없다
              그리고 감사 줄이 없다
              그리고 어느 출력에도 "SECRET" 문자열이 없다
        """)
        for where, engine in (("salus", "AST"), ("native", "네이티브")):
            with self.subTest(where):
                code, report, err = self.main(text, env={"FAKE_SIGNAL": where})
                self.assertEqual(code, 2, err)
                scenario = report["scenarios"][0]
                self.assertEqual((report["status"], scenario["status"], scenario.get("error_kind")),
                                 ("error", "error", "signal"))
                self.assertEqual(report["counts"]["passed"], 0)
                self.assertIn("SIGKILL", scenario["detail"])
                self.assertNotIn(str(self.dir), json.dumps(report, ensure_ascii=False))  # 기계 고유 경로를 남기지 않는다
        # 신호가 없으면 같은 시나리오는 표준 출력 단언에서 실패한다(위의 오류가 단언의 결과가 아니라는 대조).
        code, report, _ = self.main(text)
        self.assertEqual((code, report["scenarios"][0]["status"]), (1, "failed"))

    def test_timeout_is_an_error(self):
        # 시간 초과도 신호 종료와 같은 실행 오류로 분류한다(실패와 섞이지 않는다).
        text = self.body("""
            시나리오: 느린 처리계
              만일 처리계로 검사하면
              그러면 표준 출력은 비어 있다
        """)
        code, report, err = self.main(text, "--timeout", "0.5", env={"FAKE_SLEEP": "5"})
        self.assertEqual(code, 2, err)
        self.assertEqual((report["scenarios"][0]["status"], report["scenarios"][0].get("error_kind")), ("error", "timeout"))

    def test_step_used_with_the_wrong_kind_is_rejected(self):
        # `그러면 처리계로 검사하면`은 그러면 자리의 행동이라 단언이 있는 것처럼 보이지만 아무것도 단언하지 않는다.
        code, report, err = self.main(self.body("""
            시나리오: 그러면 자리의 행동
              만일 처리계로 검사하면
              그러면 세 실행기로 실행하면
        """))
        self.assertEqual((code, report), (2, None))
        self.assertIn("만일 단계의 정의인데 그러면 종류로 쓰였다", err)

    def test_partial_run_does_not_list_controls_without_scenarios(self):
        # --tags로 일부만 고르면 고르지 않은 통제가 "시나리오 없음"에 섞인다. 부분 실행이면 목록을 내지 않는다.
        text = self.body("""
            @골라
            시나리오: s
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
        """)
        code, report, _ = self.main(text, "--tags", "@골라")
        self.assertEqual((code, report["partial"], report["controls_without_scenarios"]), (0, True, None))
        path = self.dir / "case.feature"
        out = io.StringIO()
        with mock.patch.object(acc, "load_registry", return_value=REGISTRY), \
                mock.patch.dict(os.environ, {"SALUS_CLANGXX": sys.executable}), redirect_stdout(out):
            acc.main([str(path), "--salus", str(self.salus), "--tags", "@골라"])
        self.assertIn("부분 실행(--tags)", out.getvalue())
        self.assertNotRegex(out.getvalue(), r"시나리오가 없는 위해 통제 \d+건")
        code, report, _ = self.main(text)
        self.assertEqual((report["partial"], report["controls_without_scenarios"]), (False, ["HZ-P0-90"]))

    def test_input_problems_exit_with_2(self):
        code, report, err = self.main(self.body("""
            @CL-03
            시나리오: s
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
        """))
        self.assertEqual((code, report), (2, None))
        self.assertIn("주장 대장", err)
        code, _, err = self.main(self.body("""
            시나리오: s
              만일 처리계로 검사하면
              그러면 종료 코드는 1이다
        """).replace("@HZ-P0-01\n", ""))
        self.assertEqual(code, 2)
        self.assertIn("ID 태그가 없다", err)


class RealFeatures(unittest.TestCase):
    def test_real_feature_without_then_steps_is_rejected(self):
        # 교차 검증의 재현: tests/acceptance의 HZ-P0-07 시나리오에서 그러면 종류 단계(그러면과 그에 이어진 그리고)를 모두
        # 지운 사본이 통과(종료 코드 0)로 나왔다. 이제 실행 전에 형식 오류여야 한다.
        path = ROOT / "tests/acceptance/hz-p0-07-arrays.feature"
        text = path.read_text(encoding="utf-8")
        parsed = acc.parse_feature(text, path.name)
        drop = set()
        for scenario in parsed["scenarios"]:
            for item in scenario["steps"]:
                if item["kind"] == "then":
                    drop.add(item["line"])
                    if "docstring" in item:  # 문서 문자열 줄(여는 구분자부터 닫는 구분자까지)도 지운다
                        drop.update(range(item["line"] + 1, item["line"] + 3 + item["docstring"].count("\n") + 1))
        self.assertTrue(drop)
        lines = [line for no, line in enumerate(text.split("\n"), 1) if no not in drop]
        with self.assertRaises(acc.FeatureError) as raised:
            acc.parse_feature("\n".join(lines), path.name)
        self.assertIn("그러면 단계가 없다", str(raised.exception))


class RealRegistry(unittest.TestCase):
    def test_hazard_ids_come_from_the_hazard_matrix(self):
        # 실제 spec/p0-hazards.md를 tools/doccheck/hazards.py의 검사로 읽는지 본다(행 수와 design_only 판정).
        registry = acc.load_registry()
        self.assertIn("HZ-P0-01", registry["HZ"])
        self.assertTrue(registry["HZ"]["HZ-P0-01"]["cases"])
        self.assertIsNone(registry["RC"])
        self.assertIsNone(registry["REQ"])


if __name__ == "__main__":
    unittest.main()
