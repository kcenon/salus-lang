"""사용자 안내서(docs/guide)의 예제가 문서에 적은 대로 동작하는지 실제 시제품으로 검증한다.

문법·표지와 진단의 행·ID는 tools/doccheck가 본다. 이 시험은 그 위에 다음을 더한다.

- 실행 예제는 AST·MIR·네이티브에서 실행해 종료 코드와 출력(표준 출력과 표준 오류를 합친 것)을 대조한다.
  기대 출력은 예제 바로 뒤(빈 줄만 사이에 둔)의 text 펜스이고, 없으면 빈 출력이다.
- 오류 예제는 `// expect-error:`를 단 줄에서만 그 진단이 나는지 보고, 바로 뒤에 text 펜스가 있으면
  그 진단 줄(파일 이름 뒤의 행·열·코드·문구)이 실제 출력과 같은지 대조한다.

예제의 주석으로 실행 조건을 적는다. `// stdin: 문자열`은 표준 입력(\\n, \\r, \\t, \\\\만 해석한다),
`// exit: N`은 기대 종료 코드(기본 0)다. 기대 진단의 표지는 tools/doccheck의 문법으로 읽는다.

안내서의 펜스는 들여쓰지 않은 삼중 백틱만 쓴다. 다른 모양의 펜스는 이 시험이 기대 출력을 놓치게 하므로 거부한다.
"""

from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
GUIDE = "docs/guide/"
sys.path.insert(0, str(ROOT / "tools/doccheck"))

import markers
from scan import scan, split_lines

DIAGNOSTIC = re.compile(r"^(?P<path>.*?):(?P<line>\d+):(?P<column>\d+): \[(?P<code>E_[A-Z_]+)\] ")
STDIN = re.compile(r"//\s*stdin\s*:\s?(.*)$")
EXIT = re.compile(r"//\s*exit\s*:\s*(\d+)\s*$")
FENCE = re.compile(r"^```(\w*)\s*$")
# 이 시험이 읽지 못하는 펜스: 물결표, 네 개 이상의 백틱, 들여쓴 펜스.
OTHER_FENCE = re.compile(r"^(?:\s+(?:`{3,}|~{3,})|~{3,}|`{4,})")
ESCAPES = {"n": "\n", "r": "\r", "t": "\t", "\\": "\\"}
COUNTS = {
    "total": r"(?:예제 (\d+)건은|all (\d+) Salus examples)",
    "runnable": r"(?:실행 예제 (\d+)건|all (\d+) runnable examples)",
    "errors": r"(?:오류 예제 (\d+)건|all (\d+) error examples)",
}
TIMEOUT = 60


def following_text(rows, closing):
    """닫는 펜스(1부터 센 행) 바로 뒤의 text 펜스 내용을 돌려준다. 빈 줄 말고 다른 것이 끼면 None이다."""
    index = closing  # rows[closing]은 닫는 펜스의 다음 줄이다
    while index < len(rows) and rows[index].strip() == "":
        index += 1
    if index >= len(rows) or FENCE.match(rows[index]) is None or FENCE.match(rows[index]).group(1) != "text":
        return None
    body = []
    for row in rows[index + 1:]:
        if row.rstrip() == "```":
            return "".join(line + "\n" for line in body)
        body.append(row)
    raise AssertionError("text 펜스가 닫히지 않았다")


def marker(pattern, lines):
    for line in lines:
        found = pattern.search(line)
        if found:
            return found.group(1)
    return None


def unescape(text):
    return re.sub(r"\\(.)", lambda found: ESCAPES.get(found.group(1), found.group(0)), text)


def native_compiler():
    return os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")


@unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
class GuideExamples(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        _, snippets, scan_issues = scan(ROOT)
        stats, marker_issues = markers.check(ROOT, snippets)
        in_guide = lambda record: record["path"].startswith(GUIDE)
        cls.issues = [issue for issue in scan_issues + marker_issues if in_guide(issue)]
        cls.snippets = [s for s in snippets if s.path.startswith(GUIDE) and s.kind == "block"]
        # 기대 진단은 doccheck가 읽은 물리적 행을 예제 안의 행으로 옮겨 둔다.
        cls.expectations = {
            (item["path"], item["line"]): {(e["line"] - item["line"] + 1, e["code"]) for e in item["expectations"]}
            for item in stats["items"] if in_guide(item)}
        cls.rows = {path.relative_to(ROOT).as_posix(): split_lines(path.read_text(encoding="utf-8"))
                    for path in sorted((ROOT / GUIDE).glob("*.md")) if not path.name.endswith(".ko.md")}

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name).resolve()

    def run_tool(self, command, stdin=b""):
        done = subprocess.run([str(part) for part in command], input=stdin, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=TIMEOUT)
        return done.returncode, done.stdout.decode("utf-8")

    def source_of(self, snippet, index):
        text = "".join(line + "\n" for line in snippet.lines)
        first = next((line for line in snippet.lines if line.strip()), "")
        self.assertTrue(first.startswith("module "), "안내서 예제는 module 선언부터 시작하는 완전한 파일이어야 한다")
        folder = self.work / str(index)
        folder.mkdir()
        path = folder / "example.sal"
        path.write_text(text, encoding="utf-8")
        return path

    def expected_output(self, snippet):
        return following_text(self.rows[snippet.path], snippet.line + len(snippet.lines))

    def expected(self, snippet):
        return self.expectations[(snippet.path, snippet.line)]

    def test_every_example_is_collected(self):
        # 수집에서 빠진 예제는 검사 없이 통과하므로, 수집 오류와 읽지 못하는 펜스, 건수의 변동을 여기서 막는다.
        self.assertEqual(self.issues, [])
        for path, rows in self.rows.items():
            odd = [number for number, row in enumerate(rows, 1) if OTHER_FENCE.match(row)]
            self.assertEqual(odd, [], f"{path}: 들여쓰지 않은 삼중 백틱 펜스만 쓴다")
        errors = sum(1 for s in self.snippets if self.expected(s))
        actual = {"total": len(self.snippets), "runnable": len(self.snippets) - errors, "errors": errors}
        index = "\n".join(self.rows[GUIDE + "README.md"])
        stated = {
            name: int(next(g for g in re.search(pattern, index, re.IGNORECASE).groups() if g is not None))
            for name, pattern in COUNTS.items()
        }
        self.assertEqual(stated, actual, "docs/guide/README.md 첫 문단의 건수를 실제 예제 수에 맞춘다")
        self.assertGreaterEqual(errors, 1)
        self.assertGreaterEqual(actual["runnable"], 1)

    def test_error_examples_report_the_marked_diagnostics(self):
        for index, snippet in enumerate(self.snippets):
            expected = self.expected(snippet)
            if not expected:
                continue
            with self.subTest(path=snippet.path, line=snippet.line):
                source = self.source_of(snippet, index)
                code, output = self.run_tool([SALUS, "check", "--max-errors", "50", source])
                self.assertEqual(code, 1, output)
                records = [DIAGNOSTIC.match(row) for row in output.splitlines()]
                self.assertTrue(all(records), output)
                self.assertEqual({(int(r["line"]), r["code"]) for r in records}, expected, output)
                shown = self.expected_output(snippet)
                if shown is not None:
                    # 문서는 독자가 만든 파일 이름을 쓰므로 경로만 빼고 행·열·코드·문구를 대조한다.
                    strip = lambda text: [row[DIAGNOSTIC.match(row).end("path"):] for row in text.splitlines()]
                    self.assertTrue(all(DIAGNOSTIC.match(row) for row in shown.splitlines()), shown)
                    self.assertEqual(strip(shown), strip(output))

    def test_runnable_examples_match_the_documented_output_on_every_engine(self):
        clang = native_compiler()
        ran = 0
        for index, snippet in enumerate(self.snippets):
            if self.expected(snippet):
                continue
            with self.subTest(path=snippet.path, line=snippet.line):
                source = self.source_of(snippet, index)
                text = source.read_text(encoding="utf-8")
                self.assertRegex(text, r"\bfn main\(", "실행 예제에는 main이 있어야 한다")
                given = marker(STDIN, snippet.lines)
                stdin = unescape(given).encode("utf-8") if given else b""
                want_code = int(marker(EXIT, snippet.lines) or 0)
                shown = self.expected_output(snippet)
                want_output = "" if shown is None else shown
                engines = {"ast": [SALUS, "run", "--engine", "ast", source], "mir": [SALUS, "run", "--engine", "mir", source]}
                if clang:
                    binary = source.with_suffix("")
                    code, output = self.run_tool([SALUS, "build", "-o", binary, source])
                    self.assertEqual(code, 0, output)
                    engines["native"] = [binary]
                for engine, command in engines.items():
                    code, output = self.run_tool(command, stdin)
                    output = output.replace(str(source), "example.sal")
                    self.assertEqual((code, output), (want_code, want_output), f"{engine} 실행")
                ran += 1
        self.assertGreaterEqual(ran, 1)
        if not clang:
            self.skipTest("clang++ is not available: AST and MIR were compared, native was not")


if __name__ == "__main__":
    unittest.main()
