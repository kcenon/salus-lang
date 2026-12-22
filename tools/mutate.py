#!/usr/bin/env python3
"""처리계 소스에 변이를 하나씩 넣고, 그 파일에 대응하는 시험 묶음이 잡는지 본다(소스 변이 시험).

연산자 집합과 점수 정의는 docs/prereg/toolchain-quality.md의 "변이 시험"을 따른다.

- 연산자: `<`↔`<=`, `>`↔`>=`, `==`↔`!=`, `&&`↔`||`, 식 문장 삭제(선언, return, break·continue 등 제어 문장은 지우지 않는다).
- 분류: killed(묶음 하나에서 시험이 실패), survived(모두 통과), build_failed, timeout, error(시험 실패가 아니라 묶음
  실행 오류: 결과 파일 없음, 실행 0건, 시험은 통과했는데 0이 아닌 종료 코드), equivalent(동치 기록이 있는 생존 변이).
- 점수: killed ÷ (killed + survived). build_failed는 분모·분자에서 빼고, timeout·error·equivalent는 따로 센다.
- 판정 기록: 잡힘이면 잡은 묶음(killed_by)과 그 묶음에서 실패한 시험 ID(failed_tests)를 남긴다.

작업 트리의 파일은 고치지 않는다. 저장소의 추적 파일과 추적하지 않는 새 파일(.gitignore 제외)을 작업 공간(기본:
임시 디렉터리 아래 salus-mutate-…)에 복사하고, 그 사본의 소스를 바꿔 사본의 compiler/prototype/build에서 다시 빌드한다.
시험도 사본에서 돌리므로 compiler/prototype/build/salus를 쓰는 시험(tests/m1 등)도 변이 처리계를 본다.

    python3 -B tools/mutate.py --file ownership.cpp --list
    python3 -B tools/mutate.py --file ownership.cpp                 # 전수. 결과는 review/mutation/ownership.json
    python3 -B tools/mutate.py --file ownership.cpp --only ownership.cpp:38:9:stmt-del
    python3 -B tools/mutate.py --file ownership.cpp --rerun survived  # 시험을 더한 뒤 생존 변이만 다시 판정
    python3 -B tools/mutate.py --file ownership.cpp --summary         # 결과 파일만 읽어 요약

이미 판정한 변이는 결과 파일에서 읽어 건너뛴다(재개). 결과는 변이 하나를 판정할 때마다 저장한다.
종료 코드: 0 실행 완료(생존 변이가 있어도 0), 1 원본에서 판정 묶음이 실패, 2 도구·환경 문제(묶음에 없는 시험을
--exclude-test로 준 경우 포함), 130 중단(SIGINT), 143 종료 요청(SIGTERM). 중단·종료 요청에서도 사본을 원래대로 돌린다.
tools/verify.py의 단계가 아닌 별도 명령이다.

변이 처리계는 일부러 고장 낸 프로그램이라 시험 중 SIGSEGV·SIGABRT로 죽을 수 있다. macOS에서는 그때마다 크래시 보고
(~/Library/Logs/DiagnosticReports의 .ips, 설정에 따라 대화 상자)가 생긴다. 판정은 시험 결과로 하므로 보고와 무관하다.
이 도구는 자식 프로세스의 예외 포트를 비우는 방법을 쓰지 않는다. 끄는 설정은 docs/usage.md의 "처리계 소스에 변이
넣어 보기"에 있다.
"""
import argparse
import ast
from datetime import date
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import suite_runner  # noqa: E402

ROOT = suite_runner.ROOT
PROTO_REL = "compiler/prototype"
LAYER_DIRS = ("frontend", "typeck", "mir", "codegen", "runtime", "cli")
BUILD = "build"                      # 작업 공간 사본 안의 빌드 디렉터리다(저장소의 build와는 다른 디렉터리).
RESULTS_DIR = "review/mutation"
EQUIVALENT = "review/mutation/equivalent.json"
SCHEMA = 1
OPERATOR_SET = "toolchain-quality.md 2026-11-27: lt-le, le-lt, gt-ge, ge-gt, eq-ne, ne-eq, and-or, or-and, stmt-del"
REPLACE = {"<": ("lt-le", "<="), "<=": ("le-lt", "<"), ">": ("gt-ge", ">="), ">=": ("ge-gt", ">"),
           "==": ("eq-ne", "!="), "!=": ("ne-eq", "=="), "&&": ("and-or", "||"), "||": ("or-and", "&&")}
BUILD_TIMEOUT = 900
TIMEOUT_FACTOR = 3
TIMEOUT_SLACK = 60
SAMPLE_NOTE = ("진단용 --suites 실행의 결과다. 판정한 변이만 담고, 판정 묶음이 등록한 것과 달라 기준선 점수에 넣지 않는다")
SCOPED_NOTE = ("범위 제한(--diff·--lines·--shard) 실행의 결과다. 전체 기준선 점수에 넣지 않는다")
FAILED_TESTS_KEPT = 20               # 판정 기록에 남기는 실패 시험 ID의 상한(넘으면 failed_tests_total로 전체 수를 남긴다)


# ---------------------------------------------------------------- 판정 묶음 대응(문서에 등록한 선택)

def tests_mentioning(path, needles):
    """시험 파일에서 본문(데코레이터 제외)에 needles 가운데 하나가 든 시험 메서드의 `클래스.메서드` 목록이다."""
    source = Path(path).read_text(encoding="utf-8")
    lines = source.splitlines()
    chosen = []
    for node in ast.parse(source).body:
        if not isinstance(node, ast.ClassDef):
            continue
        for item in node.body:
            if isinstance(item, ast.FunctionDef) and item.name.startswith("test"):
                body = "\n".join(lines[item.lineno - 1:item.end_lineno])
                if any(needle in body for needle in needles):
                    chosen.append(f"{node.name}.{item.name}")
    return sorted(chosen)


# 파일마다 판정에 쓰는 묶음이다. 빠른 묶음부터 돌리고 하나가 실패하면 멈춘다. (묶음, 선택 방법) 목록이다.
# 선택 방법이 None이면 묶음 전체, ("mentions", [...])면 본문에 그 문자열이 든 시험만 돌린다.
# 근거는 docs/prereg/toolchain-quality.md의 "판정 묶음 대응"에 적었다.
PLANS = {
    "spatial.cpp": [("unit", None), ("claims", None),
                    ("cli", ("mentions", ["Point3", "E_SPACE", "Affine"]))],
    "i32.cpp": [("unit", None), ("integer-unit-convert", None), ("i64-arithmetic", None),
                ("u32-bitwise", None), ("claims", None)],
    "units.cpp": [("unit", None), ("semantic-units", None), ("units-display", None),
                  ("integer-unit-convert", None), ("claims", None), ("m1-units", None),
                  ("cli", ("mentions", ["E_UNIT", "[Cel]", "[degF]", "[mg]", "[mL]", "[kg]", "[mm]"]))],
    "ownership.cpp": [("unit", None), ("scoped-async-borrow", None), ("local-disjoint-borrows", None),
                      ("mut-borrow-params", None), ("nll-cross-feature", None), ("ref-returns", None),
                      ("claims", None), ("cli", ("mentions", ["E_MOVE", "E_BORROW"]))],
    "cli_pkg.cpp": [("cli-pkg-lock", None), ("cli-extern-bindgen", None), ("cli-lint-safety-class", None),
                    ("pkg-lock-imports", None), ("safety-class-phi-map", None), ("opus55-soundness", None)],
    "engine_checker_calls.cpp": [("unit", None), ("diagnostics", None), ("safety-class-phi-map", None),
                                 ("nll-cross-feature", None), ("mut-borrow-params", None), ("claims", None),
                                 ("cli-contract", None), ("declarative-sal-runner", None)],
    "mir_lower.cpp": [("unit", None), ("claims", None), ("g2-parity", None)],
    "mir_llvm.cpp": [("unit", None), ("release-security", None), ("claims", None), ("g2-parity", None)],
}


def resolve_plan(plan, root, exclusions=()):
    """선택 방법을 실제 시험 이름 목록으로 바꾼다. 결과는 결과 파일에 남겨 어떤 시험으로 판정했는지 드러낸다.
    exclusions는 (묶음, 클래스.메서드, 사유)이며 그 묶음에서 그 시험을 돌리지 않는다(사유는 결과 파일에 남는다)."""
    resolved = []
    for suite, selection in plan:
        include = []
        if selection is not None:
            kind, needles = selection
            assert kind == "mentions", kind
            include = tests_mentioning(root / suite_runner.SUITES[suite].path, needles)
            if not include:
                raise Infra(f"{suite}: 선택 조건 {needles}에 맞는 시험이 없다")
        excluded = [{"test": test, "reason": reason} for name, test, reason in exclusions if name == suite]
        resolved.append({"suite": suite, "selection": None if selection is None else list(selection[1]),
                         "include": include, "exclude": excluded})
    unused = sorted({name for name, _, _ in exclusions} - {suite for suite, _ in plan})
    if unused:
        raise Infra(f"--exclude-test의 묶음이 판정 묶음에 없다: {', '.join(unused)}")
    return resolved


def parse_exclusion(text):
    """`묶음:클래스.메서드=사유`를 (묶음, 시험, 사유)로 읽는다(tools/coverage.py와 같은 형식). 사유는 비울 수 없다."""
    head, sep, reason = text.partition("=")
    suite, colon, test = head.partition(":")
    if not (sep and colon and reason.strip() and suite.strip() and re.fullmatch(r"\w+\.\w+", test.strip())):
        raise Infra(f"--exclude-test 형식은 묶음:클래스.메서드=사유 이다: {text!r}")
    return suite.strip(), test.strip(), reason.strip()


class Infra(Exception):
    """도구·환경 문제(종료 코드 2)."""


def parse_line_range(text):
    """`N` 또는 `START:END`를 1-기반 닫힌 구간 (start, end)로 읽는다."""
    m = re.fullmatch(r"(\d+)(?::(\d+))?", text.strip())
    if not m:
        raise Infra(f"--lines 형식은 N 또는 START:END 이다: {text!r}")
    start = int(m.group(1))
    end = int(m.group(2)) if m.group(2) is not None else start
    if start < 1 or start > end:
        raise Infra(f"--lines 범위가 잘못됐다(1 <= START <= END): {text!r}")
    return start, end


def parse_shard(text):
    """`K/N`을 (k, n)으로 읽는다(1 <= K <= N)."""
    m = re.fullmatch(r"(\d+)/(\d+)", text.strip())
    if not m:
        raise Infra(f"--shard 형식은 K/N 이다: {text!r}")
    k, n = int(m.group(1)), int(m.group(2))
    if k < 1 or k > n:
        raise Infra(f"--shard 범위가 잘못됐다(1 <= K <= N): {text!r}")
    return k, n


def changed_lines_from_diff(diff_text):
    """`git diff -U0` 출력의 새 파일 쪽 헝크(count > 0)에서 (start, end) 닫힌 구간 목록을 뽑는다."""
    ranges = []
    for line in diff_text.splitlines():
        m = re.match(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", line)
        if not m:
            continue
        start = int(m.group(1))
        count = int(m.group(2)) if m.group(2) is not None else 1
        if count == 0:
            continue
        ranges.append((start, start + count - 1))
    return sorted(ranges)


def diff_line_ranges(root, ref, file):
    done = git(root, "diff", "-U0", "--no-color", ref, "--", f"{PROTO_REL}/{file}")
    if done.returncode != 0:
        detail = (done.stderr or done.stdout).strip()
        raise Infra(f"git diff {ref} -- {PROTO_REL}/{file} 실패: {detail}")
    return changed_lines_from_diff(done.stdout)


def filter_sites(sites, *, diff_ranges=None, line_ranges=None, shard=None):
    """diff_ranges, line_ranges, shard 순으로 변이 자리를 좁힌다. shard는 결정적 라운드 로빈이다."""
    selected = list(sites)
    if diff_ranges is not None:
        selected = [s for s in selected if any(lo <= s["line"] <= hi for lo, hi in diff_ranges)]
    if line_ranges:
        selected = [s for s in selected if any(lo <= s["line"] <= hi for lo, hi in line_ranges)]
    if shard is not None:
        k, n = shard
        selected = [s for idx, s in enumerate(selected) if idx % n == (k - 1)]
    return selected


# ---------------------------------------------------------------- 자리 찾기

PUNCT = sorted("""<<= >>= <=> ->* ... :: -> ++ -- << >> <= >= == != && || += -= *= /= %= &= |= ^= ## { } [ ] ( ) ;
: , . ? ~ ! + - * / % ^ & | = < > #""".split(), key=len, reverse=True)
CONTROL = {"if", "for", "while", "switch", "catch"}
NOT_EXPRESSION = {"return", "co_return", "co_yield", "break", "continue", "goto", "using", "typedef", "namespace",
                  "template", "static_assert", "case", "default", "if", "for", "while", "do", "switch", "else",
                  "try", "catch", "struct", "class", "enum", "union", "public", "private", "protected", "friend",
                  "extern", "operator", "const", "constexpr", "consteval", "constinit", "static", "auto",
                  "inline", "volatile", "mutable", "unsigned", "signed", "int", "long", "short", "char", "bool",
                  "float", "double", "void", "explicit", "virtual", "typename", "thread_local", "register",
                  "decltype"}
BLOCK_HEADS = {"if", "for", "while", "switch", "else", "do", "try", "catch", "namespace", "struct", "class",
               "enum", "union", "extern"}
TYPE_HEADS = {"namespace", "struct", "class", "enum", "union", "extern"}
TEMPLATE_INNER = {"::", ",", "*", "&", "...", "const", "typename"}


class Token:
    __slots__ = ("kind", "text", "start", "end", "line", "col")

    def __init__(self, kind, text, start, end, line, col):
        self.kind, self.text, self.start, self.end, self.line, self.col = kind, text, start, end, line, col

    def __repr__(self):
        return f"{self.kind}:{self.text}@{self.line}:{self.col}"


def tokenize(text):
    """C++ 소스를 토큰으로 나눈다. 주석, 전처리 줄(줄 잇기 포함), 문자열·문자 리터럴(원시 문자열 포함)은 각각
    건너뛰거나 한 토큰으로 묶는다. 숫자의 자리 구분자(1'000)는 숫자 토큰 안에 둔다."""
    tokens, i, n = [], 0, len(text)
    line_starts = [0] + [m.end() for m in re.finditer("\n", text)]

    def position(offset):
        lo, hi = 0, len(line_starts) - 1
        while lo < hi:
            mid = (lo + hi + 1) // 2
            if line_starts[mid] <= offset:
                lo = mid
            else:
                hi = mid - 1
        return lo + 1, offset - line_starts[lo] + 1

    at_line_start = True
    while i < n:
        ch = text[i]
        if ch == "\n":
            at_line_start = True
            i += 1
            continue
        if ch in " \t\r\f\v":
            i += 1
            continue
        if ch == "\\" and text.startswith("\n", i + 1):
            i += 2
            continue
        if at_line_start and ch == "#":
            while i < n and text[i] != "\n":
                if text[i] == "\\" and i + 1 < n and text[i + 1] == "\n":
                    i += 2
                    continue
                if text.startswith("//", i):
                    while i < n and text[i] != "\n":
                        i += 1
                    break
                if text.startswith("/*", i):
                    close = text.find("*/", i + 2)
                    i = n if close < 0 else close + 2
                    continue
                i += 1
            continue
        at_line_start = False
        if text.startswith("//", i):
            while i < n and text[i] != "\n":
                i += 1
            continue
        if text.startswith("/*", i):
            close = text.find("*/", i + 2)
            i = n if close < 0 else close + 2
            continue
        start = i
        raw = re.match(r'(?:u8|u|U|L)?R"([^()\\\s]{0,16})\(', text[i:i + 40])
        if raw:
            close = text.find(")" + raw.group(1) + '"', i + raw.end())
            i = n if close < 0 else close + len(raw.group(1)) + 2
            tokens.append(Token("string", text[start:i], start, i, *position(start)))
            continue
        prefixed = re.match(r"(?:u8|u|U|L)?(['\"])", text[i:i + 3])
        if prefixed:
            quote = prefixed.group(1)
            i += prefixed.end()
            while i < n and text[i] != quote and text[i] != "\n":
                i += 2 if text[i] == "\\" else 1
            i += 1
            tokens.append(Token("string" if quote == '"' else "char", text[start:i], start, i, *position(start)))
            continue
        if ch.isdigit() or (ch == "." and i + 1 < n and text[i + 1].isdigit()):
            i += 1
            while i < n and (text[i].isalnum() or text[i] in "._" or
                             (text[i] == "'" and i + 1 < n and text[i + 1].isalnum()) or
                             (text[i] in "+-" and text[i - 1] in "eEpP" and not text[start:i].startswith(("0x", "0X"))
                              or text[i] in "+-" and text[i - 1] in "pP")):
                i += 1
            tokens.append(Token("number", text[start:i], start, i, *position(start)))
            continue
        if ch.isalpha() or ch == "_" or ord(ch) > 127:
            while i < n and (text[i].isalnum() or text[i] == "_" or ord(text[i]) > 127):
                i += 1
            tokens.append(Token("ident", text[start:i], start, i, *position(start)))
            continue
        for p in PUNCT:
            if text.startswith(p, i):
                i += len(p)
                tokens.append(Token("punct", p, start, i, *position(start)))
                break
        else:
            i += 1
    return tokens


def template_closer(tokens, index):
    """tokens[index]가 `<`일 때 템플릿 인수 목록을 여는 것이면 닫는 토큰의 위치 목록을, 비교면 None을 돌려준다.

    앞 토큰이 이름(또는 template·operator)이어야 하고, 앞으로 훑어 만나는 토큰이 이름·숫자·`::`·`,`·`*`·`&`·
    `const` 같은 형식 표기와 짝이 맞는 괄호뿐인 채로 `>`(또는 `>>`)에서 닫혀야 한다. `;`·`{`·`}`·`=`·`&&`·`||`·`?`,
    짝이 없는 `)`를 먼저 만나면 비교로 본다. 비교식 `f(a < b, c > d)`처럼 형식 표기와 모양이 같은 비교는 템플릿으로
    잘못 보아 변이하지 않는다(놓친 자리). 반대로 잘못 고른 자리는 대개 빌드 실패로 걸러진다."""
    if index == 0 or tokens[index - 1].kind != "ident":
        return None
    depth, parens, closers, j = 1, 0, [], index + 1
    while j < len(tokens):
        t = tokens[j]
        if t.kind in ("ident", "number") or (t.kind == "punct" and t.text in TEMPLATE_INNER):
            j += 1
            continue
        if t.text in ("(", "["):
            parens += 1
        elif t.text in (")", "]"):
            if parens == 0:
                return None
            parens -= 1
        elif parens:
            if t.text in (";", "{", "}"):
                return None
        elif t.text == "<":
            depth += 1
        elif t.text in (">", ">>"):
            depth -= len(t.text)
            closers.append(j)
            if depth <= 0:
                return closers
        else:
            return None
        j += 1
    return None


def statement_is_expression(tokens):
    """식 문장인지 본다. 제어 문장·return·선언(형식 이름 뒤에 이름이 오는 모양)·속성으로 시작하는 문장은 아니다."""
    first = tokens[0]
    if first.kind == "ident" and first.text in NOT_EXPRESSION:
        return False
    if first.text == "[" and len(tokens) > 1 and tokens[1].text == "[":
        return False
    if first.text in ("{", "}", ":", "#"):
        return False
    j = 0
    if first.text == "::":
        j = 1
    if j < len(tokens) and tokens[j].kind == "ident":
        j += 1
        while True:
            if j < len(tokens) and tokens[j].text == "<":
                closers = template_closer(tokens, j)
                if closers is None:
                    break
                j = closers[-1] + 1
            if j + 1 < len(tokens) and tokens[j].text == "::" and tokens[j + 1].kind == "ident":
                j += 2
                continue
            break
        while j < len(tokens) and tokens[j].text in ("*", "&", "&&", "const"):
            j += 1
        if j < len(tokens) and tokens[j].kind == "ident" and j > 0:
            return False   # `Path p`, `std::vector<int> v`, `const Foo& x` 같은 선언
    return True


def assigns(head):
    """문장 머리의 괄호 바깥에 `=`나 return이 있는지 본다. 있으면 뒤의 `{`는 람다 본문이나 초기화 목록이다.
    기본 인수(`bool x = false`)처럼 괄호 안의 `=`는 세지 않는다."""
    depth = 0
    for token in head:
        if token.text in ("(", "[", "{"):
            depth += 1
        elif token.text in (")", "]", "}"):
            depth -= 1
        elif depth == 0 and token.text in ("=", "return"):
            return True
    return False


class Frame:
    __slots__ = ("kind", "start", "code", "statement", "control")

    def __init__(self, kind, code, statement=False, control=False):
        self.kind, self.code, self.statement, self.control = kind, code, statement, control
        self.start = None


def find_sites(text, file):
    """변이 자리 목록이다. 같은 텍스트에서 같은 목록(ID, 순서)이 나온다. 함수 본문(람다 포함) 안만 본다."""
    tokens = tokenize(text)
    sites, closers = [], set()
    stack = [Frame("block", code=False)]

    def add(op, start, end, replacement, line, col, snippet):
        sites.append({"id": f"{file}:{line}:{col}:{op}", "file": file, "line": line, "column": col, "operator": op,
                      "start": start, "end": end, "replacement": replacement, "original": snippet})

    for i, t in enumerate(tokens):
        top = stack[-1]
        if top.kind == "block" and top.start is None and t.text not in (";", "}"):
            top.start = i
        prev = tokens[i - 1] if i else None
        if t.text == "<" and template_closer(tokens, i) is not None:
            closers.update(template_closer(tokens, i))
        if t.text in ("(", "["):
            control = top.kind == "block" and prev is not None and prev.text in CONTROL and t.text == "("
            stack.append(Frame("paren", top.code, control=control))
        elif t.text in (")", "]"):
            if len(stack) > 1 and stack[-1].kind == "paren":
                frame = stack.pop()
                if frame.control and stack[-1].kind == "block":
                    stack[-1].start = None   # `if (…) 문장;`의 문장은 여기서 시작한다
        elif t.text == "{":
            head = tokens[top.start:i] if top.kind == "block" and top.start is not None else []
            statement = top.kind == "block" and (
                not head or head[0].text in BLOCK_HEADS or
                (prev.text in (")", "const", "override", "noexcept", "final", "}") and
                 not assigns(head)) or
                (head[0].text in TYPE_HEADS))
            lambda_body = prev is not None and prev.text in (")", "]", "mutable") and not statement
            function_body = statement and bool(head) and head[0].text not in TYPE_HEADS and \
                prev.text in (")", "const", "override", "noexcept", "final", "}")
            code = top.code or function_body or lambda_body
            if head and head[0].text in TYPE_HEADS:
                code = False
            stack.append(Frame("block", code=code, statement=statement))
        elif t.text == "}":
            if len(stack) > 1:
                frame = stack.pop()
                if frame.statement and stack[-1].kind == "block":
                    stack[-1].start = None
        elif t.text == ";":
            if top.kind == "block":
                if top.start is not None and top.code:
                    body = tokens[top.start:i]
                    if body and statement_is_expression(body):
                        first = body[0]
                        snippet = " ".join(text[first.start:t.end].split())
                        add("stmt-del", first.start, t.start, "", first.line, first.col,
                            snippet if len(snippet) <= 160 else snippet[:157] + "...")
                top.start = None
        elif t.text == ":" and top.kind == "block" and top.start is not None and \
                tokens[top.start].text in ("case", "default", "public", "private", "protected"):
            top.start = None
        elif t.kind == "ident" and t.text in ("else", "do") and top.kind == "block":
            nxt = tokens[i + 1] if i + 1 < len(tokens) else None
            if nxt is not None and nxt.text not in ("{", "if"):
                top.start = None   # `else 문장;`
        if t.text in REPLACE and top.code and not (prev is not None and prev.text == "operator"):
            if t.text == "<" and template_closer(tokens, i) is not None:
                continue
            if t.text == ">" and i in closers:
                continue
            if t.text == "&&" and prev is not None and (prev.text in ("auto", "const") or
                                                        (prev.text == ">" and i - 1 in closers)):
                continue
            op, replacement = REPLACE[t.text]
            line_text = text.splitlines()[t.line - 1].strip()
            add(op, t.start, t.end, replacement, t.line, t.col,
                line_text if len(line_text) <= 160 else line_text[:157] + "...")
    sites.sort(key=lambda s: (s["start"], s["operator"]))
    ids = [s["id"] for s in sites]
    if len(ids) != len(set(ids)):
        raise Infra(f"{file}: 변이 ID가 겹친다")
    return sites


def apply(text, site):
    return text[:site["start"]] + site["replacement"] + text[site["end"]:]


# ---------------------------------------------------------------- 분류와 요약(가짜 입력으로 시험한다)

def verdict(build_ok, suite_results):
    """(status, killed_by). 묶음 결과는 실행한 순서대로 준다. 첫 실패에서 멈춘 결과라고 본다. 묶음의 error(시험 결과를
    얻지 못한 실행 오류)는 시험이 변이를 잡은 것이 아니므로 잡힘으로 세지 않고 error로 둔다."""
    if not build_ok:
        return "build_failed", None
    for result in suite_results:
        if result["status"] in ("timeout", "error"):
            return result["status"], result["suite"]
        if result["status"] != "passed":
            return "killed", result["suite"]
    return "survived", None


def failed_tests(suite_results):
    """마지막 묶음(첫 실패에서 멈춘 묶음)에서 실패·오류로 끝난 시험 ID 목록이다."""
    if not suite_results:
        return []
    last = suite_results[-1]
    return sorted((last.get("failures") or []) + (last.get("errors") or []))


def missing_exclusions(plan, results):
    """--exclude-test로 준 시험 가운데 원본 실행에서 그 묶음에 없던 것(묶음:시험)이다. 결과를 얻지 못한 묶음은 보지 않는다."""
    found = {r["suite"]: set(r.get("excluded") or []) for r in results if r.get("excluded") is not None}
    return [f"{step['suite']}:{item['test']}" for step in plan if step["suite"] in found
            for item in step.get("exclude", []) if item["test"] not in found[step["suite"]]]


def load_equivalents(path, file, source_hash):
    """동치 기록 가운데 이 파일의 것을 {ID: 기록}으로 읽는다. 사유·판정자가 비었으면 오류다. 소스 해시가 다른 기록은
    낡은 기록으로 따로 돌려준다(소스가 바뀌면 다시 확인해야 한다)."""
    if not Path(path).is_file():
        return {}, []
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    current, stale = {}, []
    for entry in data.get("entries", []):
        missing = [key for key in ("id", "file", "source_sha256", "reason", "judged_by")
                   if not (isinstance(entry.get(key), str) and entry[key].strip())]
        if missing:
            raise Infra(f"{path}: 동치 기록 {entry.get('id')!r}에 {', '.join(missing)}이(가) 없다")
        if entry["file"] != file:
            continue
        if entry["source_sha256"] == source_hash:
            current[entry["id"]] = entry
        else:
            stale.append(entry["id"])
    return current, stale


def summarize(mutants, equivalents):
    counts = {key: 0 for key in ("killed", "survived", "build_failed", "timeout", "error", "equivalent", "pending")}
    survivors = []
    for item in mutants:
        status = item.get("status") or "pending"
        if status == "survived" and item["id"] in equivalents:
            status = "equivalent"
        counts[status] += 1
        if status == "survived":
            survivors.append(item["id"])
    judged = counts["killed"] + counts["survived"]
    score = round(counts["killed"] / judged, 4) if judged else None
    return {"counts": counts, "score": score, "survivors": survivors}


def render(results, equivalents, stale):
    s = summarize(results["mutants"], equivalents)
    c = s["counts"]
    score = suite_runner.percent_text(c["killed"], c["killed"] + c["survived"])   # 분수에서 한 번만 반올림한다
    sample = results.get("sample")
    size = (f"표본 {len(results['mutants'])}건(자리 {sample['sites_total']}건 가운데)" if sample
            else f"변이 {len(results['mutants'])}건")
    out = [f"{results['file']} {size} · 커밋 {results.get('commit') or '알 수 없음'}",
           "판정 묶음: " + " → ".join(p["suite"] + (f"({len(p['include'])}건 선택)" if p["include"] else "")
                                  for p in results["plan"]),
           f"잡힘 {c['killed']} · 생존 {c['survived']} · 빌드 실패 {c['build_failed']} · 시간 초과 {c['timeout']} · "
           f"실행 오류 {c['error']} · 동치 {c['equivalent']} · 미판정 {c['pending']} · 점수 {score}"]
    for step in results["plan"]:
        for item in step.get("exclude", []):
            out.append(f"제외한 시험: {step['suite']}:{item['test']} ({item['reason']})")
    by_suite = {}
    for item in results["mutants"]:
        if item.get("status") == "killed":
            by_suite[item["killed_by"]] = by_suite.get(item["killed_by"], 0) + 1
    if by_suite:
        out.append("잡은 묶음: " + ", ".join(f"{k} {v}" for k, v in by_suite.items()))
    if stale:
        out.append(f"소스가 바뀌어 다시 확인할 동치 기록: {', '.join(stale)}")
    if s["survivors"]:
        out.append("생존 변이")
        index = {item["id"]: item for item in results["mutants"]}
        for mutant_id in s["survivors"]:
            out.append(f"  {mutant_id}  {index[mutant_id]['original']}")
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------- 작업 공간

def sha256(data):
    return hashlib.sha256(data).hexdigest()


def repository_files(root):
    """작업 공간에 복사할 파일(저장소 기준 상대 경로)이다. 추적 파일과 .gitignore에 걸리지 않은 새 파일이다."""
    done = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "-co", "--exclude-standard"],
                          capture_output=True, timeout=60)
    if done.returncode != 0:
        raise Infra("git ls-files가 실패했다. 작업 공간에 복사할 파일 목록을 Git에서 얻는다")
    names = [name for name in done.stdout.decode("utf-8").split("\0") if name]
    return sorted(name for name in names if not name.startswith(".vscode/") and (root / name).is_file())


def sync_workspace(root, workspace, files):
    """작업 공간을 저장소 내용과 맞춘다. 내용이 다른 파일만 새로 쓰고(수정 시각이 바뀌어 make가 다시 빌드한다),
    지난번에 복사했으나 이제 없는 파일은 지운다. 바뀐 파일 수를 돌려준다."""
    manifest = workspace / ".salus-mutate-files.json"
    previous = set(json.loads(manifest.read_text(encoding="utf-8"))) if manifest.is_file() else set()
    changed = 0
    for name in files:
        source, target = root / name, workspace / name
        data = source.read_bytes()
        if not target.is_file() or target.read_bytes() != data:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            shutil.copymode(source, target)
            changed += 1
    for name in sorted(previous - set(files)):
        (workspace / name).unlink(missing_ok=True)
        changed += 1
    manifest.write_text(json.dumps(files), encoding="utf-8")
    return changed


def invalidate(workspace, file):
    """file에서 만든 목적 파일과 실행 파일을 지운다. 다음 make가 지금 소스로 다시 만들게 한다(수정 시각의 해상도에
    기대지 않는다)."""
    build = workspace / PROTO_REL / BUILD
    stem = Path(file).stem
    for name in (f"{stem}.o", "salus"):
        (build / name).unlink(missing_ok=True)
    if (build / f"rt-{stem}.o").exists():
        (build / f"rt-{stem}.o").unlink()
        (build / "libsalus_rt.a").unlink(missing_ok=True)


def make(workspace, jobs, timeout=BUILD_TIMEOUT):
    argv = ["make", "-C", str(workspace / PROTO_REL), f"BUILD_DIR={BUILD}", f"-j{jobs}", "all"]
    env = {k: v for k, v in os.environ.items() if k not in ("CXXFLAGS", "LDFLAGS", "MAKEFLAGS", "MFLAGS")}
    try:
        done = subprocess.run(argv, capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return False, "빌드 시간 초과"
    if done.returncode == 0 and (workspace / PROTO_REL / BUILD / "salus").is_file():
        return True, ""
    errors = [line for line in (done.stdout + done.stderr).splitlines() if "error:" in line]
    return False, (errors[0] if errors else (done.stdout + done.stderr)[-400:]).strip()


# ---------------------------------------------------------------- 실행

def git(root, *argv):
    done = subprocess.run(["git", "-C", str(root), *argv], capture_output=True, text=True, timeout=60)
    return done


def save(path, results):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(results, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    os.replace(tmp, path)


def default_workspace(root):
    return Path(tempfile.gettempdir()) / f"salus-mutate-{sha256(str(root).encode())[:10]}"


def run_suites(plan, workspace, binary, timeouts, stop_on_failure=True):
    results = []
    for step in plan:
        suite = suite_runner.SUITES[step["suite"]]
        result = suite_runner.run_suite(suite, binary, root=workspace, include=step["include"],
                                        exclude=[item["test"] for item in step.get("exclude", [])],
                                        timeout=timeouts.get(step["suite"]), env=suite_env())
        results.append({key: result.get(key) for key in ("suite", "status", "seconds", "tests_run", "failures",
                                                          "errors", "excluded", "detail")})
        if stop_on_failure and result["status"] != "passed":
            break
    return results


def suite_env():
    # 작업 공간 빌드는 기본 CXXFLAGS로 만든다. 호출자의 CXXFLAGS가 단위 시험 링크에 섞이지 않게 지운다.
    return {k: v for k, v in os.environ.items() if k not in ("CXXFLAGS", "LDFLAGS", "MAKEFLAGS", "MFLAGS")}


def main(argv=None):
    ap = argparse.ArgumentParser(description="처리계 소스 변이 시험. 종료 코드: 0 완료, 1 원본에서 판정 묶음 실패, "
                                 "2 도구·환경 문제, 130 중단.",
                                 epilog="변이 처리계가 SIGSEGV·SIGABRT로 죽으면 macOS는 크래시 보고(~/Library/Logs/"
                                 "DiagnosticReports의 .ips)를 남긴다. 판정과는 무관하다. docs/usage.md 참고.")
    ap.add_argument("--file", required=True, help=f"{PROTO_REL} 아래 파일 이름. 판정 묶음이 등록된 파일: "
                    + ", ".join(PLANS))
    ap.add_argument("--list", action="store_true", help="변이 목록만 보여 준다")
    ap.add_argument("--only", action="append", default=[], metavar="ID", help="이 변이만 판정한다(여러 번 줄 수 있다)")
    ap.add_argument("--limit", type=int, help="이번 실행에서 판정할 변이 수의 상한")
    ap.add_argument("--rerun", choices=("survived", "timeout", "build_failed", "killed"),
                    help="이 상태로 판정한 변이를 다시 판정한다. 이전 판정은 previous에 남는다")
    ap.add_argument("--results", help=f"결과 파일. 기본: {RESULTS_DIR}/<파일 이름>.json")
    ap.add_argument("--workspace", help="작업 공간 디렉터리(기본: 임시 디렉터리 아래)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="make -j 값(작업자들이 나눠 쓴다)")
    ap.add_argument("--workers", type=int, default=1, help="동시에 판정할 변이 수. 작업자마다 작업 공간 사본을 둔다")
    ap.add_argument("--summary", action="store_true", help="결과 파일만 읽어 요약한다")
    ap.add_argument("--fresh", action="store_true", help="결과 파일을 무시하고 새로 시작한다")
    ap.add_argument("--exclude-test", action="append", default=[], metavar="묶음:클래스.메서드=사유",
                    help="알려진 환경 제한으로 판정 묶음에서 뺄 시험. 결과 파일의 plan에 사유와 함께 남는다")
    ap.add_argument("--suites", type=lambda text: [x for x in text.split(",") if x],
                    help="등록한 판정 묶음 대신 이 묶음 전체로 판정한다(진단용, --results 필수)")
    ap.add_argument("--diff", metavar="REF", help="git diff REF 이후 바뀐 줄의 변이만 고른다(실행 시 --results 필수)")
    ap.add_argument("--lines", action="append", default=[], metavar="START:END",
                    help="이 행 범위(1-기반 N 또는 START:END)의 변이만 고른다(여러 번 가능, 실행 시 --results 필수)")
    ap.add_argument("--shard", metavar="K/N", help="고른 변이 가운데 N등분의 K번째 조각만 판정한다(실행 시 --results 필수)")
    args = ap.parse_args(argv)
    try:
        return run(args)
    except Infra as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2


def resolve_proto_rel(root, file):
    parts = Path(file).parts
    if not file or Path(file).is_absolute() or ".." in parts:
        raise Infra(f"{PROTO_REL}/{file}이(가) 없다")
    base = root / PROTO_REL
    direct = base / file
    if direct.is_file():
        return Path(file).as_posix()
    if "/" not in file and "\\" not in file:
        for layer in LAYER_DIRS:
            cand = base / layer / file
            if cand.is_file():
                return f"{layer}/{file}"
    raise Infra(f"{PROTO_REL}/{file}이(가) 없다")


def run(args):
    file_rel = resolve_proto_rel(ROOT, args.file)
    file = Path(file_rel).name
    source_path = ROOT / PROTO_REL / file_rel
    text = source_path.read_text(encoding="utf-8")
    source_hash = sha256(text.encode("utf-8"))
    sites = find_sites(text, file)
    line_ranges = [parse_line_range(item) for item in args.lines]
    shard = parse_shard(args.shard) if args.shard is not None else None
    diff_ranges = diff_line_ranges(ROOT, args.diff, file_rel) if args.diff is not None else None
    scoped = bool(args.diff is not None or line_ranges or shard is not None)
    selected_sites = filter_sites(sites, diff_ranges=diff_ranges, line_ranges=line_ranges, shard=shard)
    if args.list:
        for site in selected_sites:
            print(f"{site['id']}  {site['original']}")
        print(f"{len(selected_sites)}건", file=sys.stderr)
        return 0
    if scoped and not args.summary and not args.results:
        raise Infra("--diff·--lines·--shard 실행은 별도의 --results를 함께 주어야 한다(기준선 파일을 덮어쓰지 않는다)")
    if args.suites:
        # 등록한 판정 묶음보다 넓은 묶음으로 생존 변이를 다시 보는 진단용이다. 기준선 결과와 섞이지 않게 결과 파일을 따로 받는다.
        unknown_suites = [name for name in args.suites if name not in suite_runner.SUITES]
        if unknown_suites or not args.results:
            raise Infra("--suites는 알려진 묶음 이름과 별도의 --results를 함께 준다: " + ", ".join(unknown_suites))
        chosen_plan = [(name, None) for name in args.suites]
    elif file not in PLANS:
        raise Infra(f"{file}의 판정 묶음이 등록되지 않았다(tools/mutate.py의 PLANS와 docs/prereg/toolchain-quality.md)")
    else:
        chosen_plan = PLANS[file]
    results_path = Path(args.results) if args.results else ROOT / RESULTS_DIR / f"{Path(file).stem}.json"
    equivalents, stale = load_equivalents(ROOT / EQUIVALENT, file, source_hash)
    existing = None
    if results_path.is_file() and not args.fresh:
        existing = json.loads(results_path.read_text(encoding="utf-8"))
        if existing.get("source_sha256") != source_hash:
            if args.summary:
                print("결과 파일의 소스 해시가 지금 소스와 다르다(요약은 기록 당시의 것이다)", file=sys.stderr)
            else:
                raise Infra(f"{results_path}는 다른 소스로 만든 결과다. --fresh로 새로 시작하거나 결과 파일을 옮긴다")
    if args.summary:
        if existing is None:
            raise Infra(f"결과 파일이 없다: {results_path}")
        sys.stdout.write(render(existing, equivalents, stale))
        return 0
    unknown = [mutant_id for mutant_id in args.only if mutant_id not in {s["id"] for s in selected_sites}]
    if unknown:
        raise Infra(f"없는 변이 ID: {', '.join(unknown)} (--list로 확인한다)")
    scope_meta = {}
    if args.diff is not None:
        scope_meta["diff"] = args.diff
    if line_ranges:
        scope_meta["lines"] = [f"{lo}:{hi}" for lo, hi in line_ranges]
    if shard is not None:
        scope_meta["shard"] = f"{shard[0]}/{shard[1]}"
    if scoped and not selected_sites:
        head = (git(ROOT, "rev-parse", "HEAD").stdout or "").strip() or None
        tests_dirty = sorted({line[3:] for line in git(ROOT, "status", "--porcelain", "--", "tests").stdout.splitlines()})
        if existing is None:
            existing = {"schema": SCHEMA, "tool": "tools/mutate.py", "file": file, "source_sha256": source_hash,
                        "operators": OPERATOR_SET, "mutants": [], "plan": []}
        existing.update(commit=head, tests_dirty=tests_dirty, updated=date.today().isoformat(),
                        sample={"sites_total": len(sites), "scope": scope_meta, "note": SCOPED_NOTE})
        save(results_path, existing)
        progress("고른 변이 0건(작업 공간 빌드·묶음 실행을 건너뛴다)")
        sys.stdout.write(render(existing, equivalents, stale))
        return 0
    for tool in ("make", "git"):
        if not shutil.which(tool):
            raise Infra(f"{tool}을(를) 찾지 못했다")

    base = Path(args.workspace) if args.workspace else default_workspace(ROOT)
    workers = max(1, args.workers)
    jobs = max(1, args.jobs // workers)
    workspaces = [base / f"w{i}" for i in range(workers)]
    before_clean = git(ROOT, "diff", "--quiet", "--", PROTO_REL).returncode == 0
    files = repository_files(ROOT)
    for workspace in workspaces:
        prepare(workspace, files, args.jobs)   # 차례로 빌드하므로 make -j 전체를 쓴다
    binary = workspaces[0] / PROTO_REL / BUILD / "salus"
    plan = resolve_plan(chosen_plan, workspaces[0], [parse_exclusion(text) for text in args.exclude_test])
    progress("원본에서 판정 묶음 실행 중: " + ", ".join(p["suite"] for p in plan))
    baseline = run_suites(plan, workspaces[0], binary, timeouts={}, stop_on_failure=False)
    missing = missing_exclusions(plan, baseline)
    if missing:
        raise Infra(f"--exclude-test로 지정한 시험이 묶음에 없다: {', '.join(missing)}")
    failing = [r for r in baseline if r["status"] != "passed"]
    if failing:
        for r in failing:
            print(f"원본에서 실패: {r['suite']} {r['status']} {r.get('detail') or ''} "
                  f"{(r.get('failures') or []) + (r.get('errors') or [])}", file=sys.stderr)
        return 1
    timeouts = {r["suite"]: TIMEOUT_FACTOR * r["seconds"] + TIMEOUT_SLACK for r in baseline}

    head = (git(ROOT, "rev-parse", "HEAD").stdout or "").strip() or None
    tests_dirty = sorted({line[3:] for line in git(ROOT, "status", "--porcelain", "--", "tests").stdout.splitlines()})
    sample_run = bool(args.suites or scoped)
    if existing is None:
        # 진단용 --suites 및 범위 제한(--diff·--lines·--shard) 실행은 판정한 변이만 담는다(미판정 자리를 표본에 섞지 않는다).
        existing = {"schema": SCHEMA, "tool": "tools/mutate.py", "file": file, "source_sha256": source_hash,
                    "operators": OPERATOR_SET,
                    "mutants": [] if sample_run else [dict(site_record(s), status=None) for s in sites]}
        if sample_run:
            sample_obj = {"sites_total": len(sites), "note": SAMPLE_NOTE if args.suites else SCOPED_NOTE}
            if scoped:
                sample_obj["scope"] = scope_meta
            existing["sample"] = sample_obj
    existing.update(commit=head, tests_dirty=tests_dirty, plan=plan, workers=workers, baseline=[
        {"suite": r["suite"], "seconds": r["seconds"], "tests_run": r["tests_run"]} for r in baseline],
        timeouts=timeouts, updated=date.today().isoformat())
    by_id = {item["id"]: item for item in existing["mutants"]}
    site_by_id = {s["id"]: s for s in selected_sites}
    order = {s["id"]: index for index, s in enumerate(sites)}
    if args.only:
        queue = list(args.only)
    elif args.rerun:
        queue = [s["id"] for s in selected_sites if by_id.get(s["id"], {}).get("status") == args.rerun]
    else:
        queue = [s["id"] for s in selected_sites if by_id.get(s["id"], {}).get("status") is None]
    if args.limit is not None:
        queue = queue[:args.limit]
    progress(f"판정할 변이 {len(queue)}건, 작업자 {workers}명")
    started_all = time.monotonic()
    lock = threading.Lock()
    stop = threading.Event()
    pending = list(reversed(queue))
    done_count = [0]

    def record_verdict(mutant_id, outcome):
        status, killed_by, suites, error, seconds = outcome
        if mutant_id not in by_id:   # 표본 결과 파일은 판정할 때 기록을 만든다
            by_id[mutant_id] = dict(site_record(site_by_id[mutant_id]), status=None)
            existing["mutants"].append(by_id[mutant_id])
            existing["mutants"].sort(key=lambda item: order.get(item["id"], len(order)))
        record = by_id[mutant_id]
        if record.get("status") is not None:
            previous = {k: record.get(k) for k in ("status", "killed_by", "failed_tests", "judged", "commit",
                                                   "tests_dirty") if k in record}
            record.setdefault("previous", []).append(previous)
        record.update(status=status, killed_by=killed_by, seconds=seconds, judged=date.today().isoformat(),
                      commit=head, tests_dirty=tests_dirty,
                      suites=[{"suite": r["suite"], "status": r["status"], "seconds": r["seconds"]} for r in suites])
        for key in ("failed_tests", "failed_tests_total", "suite_error", "build_error"):
            record.pop(key, None)
        tests = failed_tests(suites) if status == "killed" else []
        if tests:
            record["failed_tests"] = tests[:FAILED_TESTS_KEPT]
            if len(tests) > FAILED_TESTS_KEPT:
                record["failed_tests_total"] = len(tests)
        if status == "error" and suites[-1].get("detail"):
            record["suite_error"] = suites[-1]["detail"][:300]
        if error:
            record["build_error"] = error[:300]
        save(results_path, existing)
        done_count[0] += 1
        progress(f"[{done_count[0]}/{len(queue)}] {mutant_id} {status}{' ' + killed_by if killed_by else ''} "
                 f"({seconds}s)")

    failures = []
    done_events = [threading.Event() for _ in workspaces]

    def worker(workspace, done):
        try:
            while not stop.is_set():
                with lock:
                    if not pending:
                        return
                    mutant_id = pending.pop()
                outcome = judge(site_by_id[mutant_id], text, file_rel, workspace, plan, timeouts, jobs)
                if stop.is_set():
                    return   # 중단 중에 끝난 판정은 묶음을 강제로 끝낸 결과일 수 있어 남기지 않는다
                with lock:
                    record_verdict(mutant_id, outcome)
        except BaseException as exc:  # 작업자의 예외를 삼키지 않고 주 스레드에서 보고한다
            failures.append(exc)
            stop.set()
            suite_runner.kill_all()
        finally:
            done.set()

    threads = [threading.Thread(target=worker, args=(w, done), daemon=True)
               for w, done in zip(workspaces, done_events)]
    started = []
    interrupted = None
    previous_handler = signal.signal(signal.SIGTERM, terminate) \
        if threading.current_thread() is threading.main_thread() else None
    try:
        for thread, done in zip(threads, done_events):
            thread.start()
            started.append((thread, done))
        # Wait on Event rather than Thread.join() while interruptible: on CPython 3.12.3
        # (bpo-45274 / gh-116893) interrupting join() can mark a live worker stopped early.
        for _, done in started:
            while not done.is_set():
                done.wait(timeout=0.5)
        for thread, _ in started:
            thread.join()
    except (KeyboardInterrupt, Terminated) as exc:
        interrupted = 143 if isinstance(exc, Terminated) else 130
        stop.set()
        suite_runner.kill_all()
        for _, done in started:
            while not done.is_set():
                done.wait(timeout=0.5)
        for thread, _ in started:
            thread.join()
    finally:
        if previous_handler is not None:
            signal.signal(signal.SIGTERM, previous_handler)
        for workspace in workspaces:
            restore(workspace, file_rel, text)
        after_clean = git(ROOT, "diff", "--quiet", "--", PROTO_REL).returncode == 0
        if sha256(source_path.read_bytes()) != source_hash or (before_clean and not after_clean):
            print(f"경고: 작업 트리의 {PROTO_REL}가 바뀌었다. git diff -- {PROTO_REL}로 확인한다", file=sys.stderr)
    with lock:
        save(results_path, existing)
    if interrupted:
        print("중단했다. 다시 실행하면 판정한 변이를 건너뛴다", file=sys.stderr)
        return interrupted
    if failures:
        raise Infra(f"작업자가 멈췄다: {failures[0]!r}")
    existing["elapsed_last_run_seconds"] = round(time.monotonic() - started_all, 1)
    save(results_path, existing)
    sys.stdout.write(render(existing, equivalents, stale))
    return 0


MARKER = ".salus-mutate-active.json"


class Terminated(BaseException):
    """SIGTERM을 받았다. KeyboardInterrupt와 같이 주 스레드에서 판정을 멈추고 사본을 원래대로 돌린다."""


def terminate(signum, frame):
    raise Terminated()


def prepare(workspace, files, jobs):
    """작업 공간을 저장소와 맞추고 원본을 빌드한다. 지난 실행이 변이를 넣은 채 끝났으면 그 목적 파일을 지운다."""
    workspace.mkdir(parents=True, exist_ok=True)
    changed = sync_workspace(ROOT, workspace, files)
    marker = workspace / MARKER
    if marker.is_file():
        invalidate(workspace, json.loads(marker.read_text(encoding="utf-8"))["file"])
        marker.unlink()
    progress(f"작업 공간 {workspace} (바뀐 파일 {changed}개), 원본 빌드 중")
    ok, error = make(workspace, jobs)
    if not ok:
        raise Infra(f"원본 소스의 빌드가 실패했다({workspace}): {error}")


def restore(workspace, file, text):
    target = workspace / PROTO_REL / file
    if target.read_text(encoding="utf-8") != text:
        target.write_text(text, encoding="utf-8")
        invalidate(workspace, file)
    (workspace / MARKER).unlink(missing_ok=True)


def judge(site, text, file, workspace, plan, timeouts, jobs):
    """변이 하나를 사본에 넣고 빌드·판정한 뒤 사본을 원래대로 돌린다. (status, killed_by, 묶음 결과, 빌드 오류, 초)."""
    started = time.monotonic()
    source = workspace / PROTO_REL / file
    (workspace / MARKER).write_text(json.dumps({"file": file, "id": site["id"]}), encoding="utf-8")
    try:
        source.write_text(apply(text, site), encoding="utf-8")
        invalidate(workspace, file)
        ok, error = make(workspace, jobs)
        suites = run_suites(plan, workspace, workspace / PROTO_REL / BUILD / "salus", timeouts) if ok else []
    finally:
        source.write_text(text, encoding="utf-8")
        invalidate(workspace, file)
        (workspace / MARKER).unlink(missing_ok=True)
    status, killed_by = verdict(ok, suites)
    return status, killed_by, suites, (error if not ok else ""), round(time.monotonic() - started, 1)


def site_record(site):
    return {key: site[key] for key in ("id", "line", "column", "operator", "original")}


def progress(message):
    print(message, file=sys.stderr, flush=True)


if __name__ == "__main__":
    sys.exit(main())
