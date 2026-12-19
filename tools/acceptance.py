#!/usr/bin/env python3
"""위해 통제 ID에 묶인 수용 시나리오(.feature)를 처리계에 실행한다.

spec/p0-hazards.md의 "통제" 열은 서술이고, `tools/verify.py --hazard`는 그 행에 연결한 사례의 통과만 센다. 이 도구는
통제 문장을 구절로 나눠 구절마다 "이 상황에서 처리계가 이렇게 거부·동작한다"는 시나리오를 실행하고, 실행 근거가 없는
구절은 기록된 사유와 함께 따로 보고한다. 범위, 태그 규칙, 단계 정의 목록은 docs/prereg/toolchain-quality.md의
"수용 시나리오"에 있다. 표준 라이브러리만 쓴다.

    python3 -B tools/acceptance.py                           # tests/acceptance/*.feature 전부
    python3 -B tools/acceptance.py --tags "@HZ-P0-04"        # 태그 식으로 고르기(and, or, not, 괄호)
    python3 -B tools/acceptance.py --list                    # 실행하지 않고 시나리오 목록
    python3 -B tools/acceptance.py --json 결과.json          # JSON 보고서(경로 대신 -면 표준 출력)
    python3 -B tools/acceptance.py --salus 다른/salus        # 다른 빌드(변이 처리계 등)에 실행

종료 코드: 0 실행한 시나리오가 모두 통과, 1 실패하거나 정의되지 않은 단계가 있는 시나리오가 있음, 2 도구·입력 문제
(.feature 형식 오류, 없는 ID 태그, 처리계·clang++ 없음, 시간 초과, 처리계나 빌드한 실행 파일이 신호로 끝남, 실행한
시나리오 0건). 시간 초과와 신호 종료는 기대값과의 불일치(1)가 아니라 실행 오류로 분류한다. 그 실행의 출력은 단언할 대상이
되지 못하기 때문이다.
tools/verify.py의 단계가 아닌 별도 명령이며, 이 실행기를 돌리는 시험(tests/acceptance/test_acceptance.py)이 단계다.
"""
import argparse
from datetime import date
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DIR = "tests/acceptance"
DEFAULT_SALUS = "compiler/prototype/build/salus"
TIMEOUT = 30

# ---------------------------------------------------------------- 키워드

# Gherkin의 언어별 키워드 가운데 이 실행기가 지원하는 것이다. 머리 키워드는 뒤에 `:`가, 단계 키워드는 뒤에 공백이 온다.
# rule은 지원하지 않는 구문으로, 만나면 오류로 거부한다(조용히 넘기면 그 아래 시나리오의 범위가 달라진다).
KEYWORDS = {
    "ko": {"feature": ("기능",), "background": ("배경",), "scenario": ("시나리오",),
           "outline": ("시나리오 개요",), "examples": ("예",), "rule": ("규칙", "Rule"),
           "given": ("조건", "먼저"), "when": ("만일", "만약"), "then": ("그러면",),
           "and": ("그리고",), "but": ("하지만", "단")},
    "en": {"feature": ("Feature", "Business Need", "Ability"), "background": ("Background",),
           "scenario": ("Scenario", "Example"), "outline": ("Scenario Outline", "Scenario Template"),
           "examples": ("Examples", "Scenarios"), "rule": ("Rule",),
           "given": ("Given",), "when": ("When",), "then": ("Then",), "and": ("And",), "but": ("But",)},
}
HEADS = ("feature", "background", "outline", "scenario", "examples", "rule")
STEP_KINDS = ("given", "when", "then", "and", "but")
LANGUAGE_RE = re.compile(r"^\s*#\s*language\s*:\s*(\S+)\s*$")

# 기능 설명 안의 통제·구절 기록이다. 통제 문장을 구절로 나누고, 구절마다 시나리오(@구절-N 태그)가 있거나 실행 근거를
# 만들 수 없는 사유(근거 없음 N)가 있어야 한다.
RECORDS = {
    "ko": {"control": re.compile(r"^통제\s*:\s*(.+)$"), "clause": re.compile(r"^구절\s*(\d+)\s*:\s*(.+)$"),
           "no_evidence": re.compile(r"^근거 없음\s*(\d+)\s*:\s*(.+)$")},
    "en": {"control": re.compile(r"^Control\s*:\s*(.+)$"), "clause": re.compile(r"^Clause\s*(\d+)\s*:\s*(.+)$"),
           "no_evidence": re.compile(r"^No evidence\s*(\d+)\s*:\s*(.+)$")},
}
CLAUSE_TAG_RE = re.compile(r"^@(?:구절|clause)-(\d+)$")
ID_TAG_RE = re.compile(r"^@(HZ|RC|REQ|CL)-", re.IGNORECASE)
ID_FORMS = {"HZ": re.compile(r"^HZ-P0-[0-9]{2,}$"), "RC": re.compile(r"^RC-[A-Z0-9][A-Z0-9-]*$"),
            "REQ": re.compile(r"^REQ-[A-Z0-9][A-Z0-9-]*$")}


class FeatureError(ValueError):
    """`.feature` 파일의 형식 문제다(경로와 줄 번호를 붙인다)."""

    def __init__(self, path, line, message):
        super().__init__(f"{path}:{line}: {message}")
        self.path, self.line, self.message = path, line, message


class Infra(Exception):
    """처리계·도구·환경 문제다. 시나리오의 실패와 구별한다. kind는 보고서에 남기는 분류(timeout, signal 등)다."""

    def __init__(self, message, kind=None):
        super().__init__(message)
        self.kind = kind


# ---------------------------------------------------------------- 파서

def _keyword(text, words):
    """text가 words 가운데 하나로 시작하면 (키워드, 나머지)를, 아니면 None을 돌려준다. 긴 키워드부터 본다."""
    for word in sorted(words, key=len, reverse=True):
        if text.startswith(word):
            return word, text[len(word):]
    return None


def _head(text, lang):
    """`키워드:` 줄이면 (종류, 이름)이다. 시나리오 개요가 시나리오보다 먼저 맞도록 모든 키워드를 길이순으로 본다."""
    candidates = sorted(((word, kind) for kind in HEADS for word in KEYWORDS[lang][kind]),
                        key=lambda item: len(item[0]), reverse=True)
    for word, kind in candidates:
        if text.startswith(word) and text[len(word):].lstrip().startswith(":"):
            return kind, text[len(word):].lstrip()[1:].strip()
    return None


def _step(text, lang):
    """단계 줄이면 (종류, 키워드, 본문)이다. `*`는 앞 단계의 종류를 잇는다."""
    if text.startswith("* "):
        return "star", "*", text[2:].strip()
    candidates = sorted(((word, kind) for kind in STEP_KINDS for word in KEYWORDS[lang][kind]),
                        key=lambda item: len(item[0]), reverse=True)
    for word, kind in candidates:
        if text.startswith(word + " ") and text[len(word):].strip():
            return kind, word, text[len(word):].strip()
    return None


def _table_cells(text, path, line):
    """`| a | b |` 줄의 칸이다. `\\|`, `\\\\`, `\\n` 이스케이프를 푼다."""
    body = text.strip()
    if not body.endswith("|") or len(body) < 2:
        raise FeatureError(path, line, "표의 줄은 `|`로 시작하고 끝나야 한다")
    cells, buf, i = [], [], 1
    while i < len(body):
        ch = body[i]
        if ch == "\\" and i + 1 < len(body):
            nxt = body[i + 1]
            buf.append({"|": "|", "\\": "\\", "n": "\n"}.get(nxt, "\\" + nxt))
            i += 2
            continue
        if ch == "|":
            cells.append("".join(buf).strip())
            buf = []
        else:
            buf.append(ch)
        i += 1
    return cells


def _tags(text, path, line):
    body = text.split(" #", 1)[0].strip()
    tags = body.split()
    for tag in tags:
        if not tag.startswith("@") or len(tag) == 1:
            raise FeatureError(path, line, f"태그 줄에 `@`로 시작하지 않는 낱말 {tag!r}가 있다")
    return tags


def parse_feature(text, path):
    """`.feature` 텍스트를 사전으로 바꾼다. 지원하지 않는 구문과 놓인 자리가 틀린 줄은 FeatureError다."""
    if text.startswith("﻿"):
        text = text[1:]
    lines = text.split("\n")
    lang, feature = "en", None
    pending_tags, pending_line = [], None
    container = None      # 단계를 담는 곳: 배경 또는 시나리오
    scenario = None       # 지금 시나리오(개요 포함)
    examples = None       # 지금 예 표
    last_step = None
    can_describe = False  # 머리 줄 바로 뒤의 설명 줄을 받는 중인가
    seen_content = False
    i = 0
    while i < len(lines):
        no, raw = i + 1, lines[i].rstrip("\r")
        stripped = raw.strip()
        i += 1
        if not stripped:
            continue
        if not seen_content:
            match = LANGUAGE_RE.match(raw)
            if match:
                lang = match.group(1)
                if lang not in KEYWORDS:
                    raise FeatureError(path, no, f"지원하지 않는 언어 {lang!r}(ko, en만 받는다)")
                seen_content = True
                continue
        if stripped.startswith("#"):
            if LANGUAGE_RE.match(raw):
                raise FeatureError(path, no, "`# language:`는 파일의 첫 내용 줄에만 쓴다")
            continue
        seen_content = True
        if stripped.startswith('"""') or stripped.startswith("```"):
            delim = stripped[:3]
            if last_step is None or "docstring" in last_step or "table" in last_step:
                raise FeatureError(path, no, "문서 문자열은 인수가 없는 단계 바로 뒤에만 온다")
            if stripped[3:].strip():
                # 매체 형식 표기(`"""json` 등)를 버리면 작성자가 기대한 해석(JSON 비교 등)과 실제 비교(문자열 전체)가
                # 달라진다. 지원하는 형식이 없으므로 받지 않는다.
                raise FeatureError(path, no, f"문서 문자열의 매체 형식 표기 {stripped[3:].strip()!r}는 지원하지 않는다"
                                   f"(구분자 {delim}만 쓴다)")
            indent = len(raw) - len(raw.lstrip(" "))
            body, closed = [], False
            while i < len(lines):
                inner = lines[i].rstrip("\r")
                i += 1
                if inner.strip() == delim:
                    closed = True
                    break
                cut = 0
                while cut < indent and cut < len(inner) and inner[cut] == " ":
                    cut += 1
                body.append(inner[cut:].replace(("\\" + delim[0]) * 3, delim))  # 이스케이프한 구분자(\"\"\")
            if not closed:
                raise FeatureError(path, no, f"닫히지 않은 문서 문자열({delim})")
            last_step["docstring"] = "\n".join(body)
            can_describe = False
            continue
        if stripped.startswith("|"):
            cells = _table_cells(stripped, path, no)
            if examples is not None:
                if examples["header"] is None:
                    if len(set(cells)) != len(cells) or not all(cells):
                        raise FeatureError(path, no, "예 표의 머리 칸은 비지 않고 서로 달라야 한다")
                    examples["header"] = cells
                else:
                    if len(cells) != len(examples["header"]):
                        raise FeatureError(path, no, f"예 표의 칸 수가 머리({len(examples['header'])})와 다르다")
                    examples["rows"].append({"line": no, "cells": cells})
                can_describe = False
                continue
            if last_step is None or "docstring" in last_step:
                raise FeatureError(path, no, "데이터 표는 단계 바로 뒤에만 온다")
            table = last_step.setdefault("table", [])
            if table and len(cells) != len(table[0]):
                raise FeatureError(path, no, "데이터 표의 칸 수가 앞 줄과 다르다")
            table.append(cells)
            can_describe = False
            continue
        if stripped.startswith("@"):
            if not pending_tags:
                pending_line = no
            pending_tags.extend(_tags(stripped, path, no))
            can_describe = False
            continue
        head = _head(stripped, lang)
        if head:
            kind, name = head
            if kind == "rule":
                raise FeatureError(path, no, "규칙(Rule)은 지원하지 않는다. 시나리오를 기능 바로 아래에 둔다")
            if kind == "feature":
                if feature is not None:
                    raise FeatureError(path, no, "파일 하나에 기능은 하나만 둔다")
                feature = {"path": path, "line": no, "name": name, "language": lang, "tags": pending_tags,
                           "description": [], "background": None, "scenarios": []}
                pending_tags, can_describe = [], True
                container = scenario = examples = last_step = None
                continue
            if feature is None:
                raise FeatureError(path, no, "기능 머리 줄보다 앞에 올 수 없는 줄이다")
            if kind == "background":
                if pending_tags:
                    raise FeatureError(path, pending_line, "배경에는 태그를 달 수 없다")
                if feature["background"] is not None or feature["scenarios"]:
                    raise FeatureError(path, no, "배경은 기능마다 하나이고 첫 시나리오보다 앞에 둔다")
                feature["background"] = {"line": no, "name": name, "steps": []}
                container, scenario, examples, last_step, can_describe = feature["background"], None, None, None, True
                continue
            if kind in ("scenario", "outline"):
                close_scenario(scenario, path)
                scenario = {"kind": kind, "line": no, "name": name, "tags": pending_tags, "steps": [],
                            "examples": [], "description": []}
                feature["scenarios"].append(scenario)
                pending_tags, container, examples, last_step, can_describe = [], scenario, None, None, True
                continue
            if kind == "examples":
                if scenario is None or scenario["kind"] != "outline":
                    raise FeatureError(path, no, "예 표는 시나리오 개요 아래에만 둔다")
                examples = {"line": no, "name": name, "tags": pending_tags, "header": None, "rows": []}
                scenario["examples"].append(examples)
                pending_tags, last_step, can_describe = [], None, True
                continue
        step = _step(stripped, lang)
        if step and container is not None and examples is None:
            if pending_tags:
                raise FeatureError(path, pending_line, "태그는 기능·시나리오·예 머리 줄 앞에만 온다")
            kind, word, body = step
            if kind in ("and", "but", "star"):
                if not container["steps"] and kind != "star":
                    raise FeatureError(path, no, f"`{word}`는 앞 단계를 잇는 키워드여서 첫 단계에 쓸 수 없다")
                # `*`는 종류가 없는 단계다. 첫 단계면 조건으로, 아니면 앞 단계의 종류로 둔다.
                kind = container["steps"][-1]["kind"] if container["steps"] else "given"
            last_step = {"keyword": word, "kind": kind, "text": body, "line": no}
            container["steps"].append(last_step)
            can_describe = False
            continue
        if step and examples is not None:
            raise FeatureError(path, no, "예 표 뒤에는 단계를 둘 수 없다")
        if can_describe and not pending_tags:
            target = feature if container is None else container
            target.setdefault("description", []).append({"line": no, "text": stripped})
            continue
        raise FeatureError(path, no, f"알 수 없는 줄이다(지원하지 않는 키워드이거나 놓인 자리가 틀렸다): {stripped!r}")
    if feature is None:
        raise FeatureError(path, 1, "기능 머리 줄이 없다")
    if pending_tags:
        raise FeatureError(path, pending_line, "태그 뒤에 머리 줄이 없다")
    close_scenario(scenario, path)
    if not feature["scenarios"]:
        raise FeatureError(path, feature["line"], "시나리오가 없는 기능이다")
    return feature


def close_scenario(scenario, path):
    if scenario is None:
        return
    if not scenario["steps"]:
        raise FeatureError(path, scenario["line"], "단계가 없는 시나리오다")
    if scenario["kind"] == "outline":
        if not scenario["examples"]:
            raise FeatureError(path, scenario["line"], "시나리오 개요에 예 표가 없다")
        for table in scenario["examples"]:
            if table["header"] is None or not table["rows"]:
                raise FeatureError(path, table["line"], "예 표에 머리 줄과 한 줄 이상의 값이 있어야 한다")
    _check_outcome_steps(scenario, path)
    if scenario["kind"] == "outline":
        _check_placeholders(scenario, path)


def _check_outcome_steps(scenario, path):
    """시나리오 자신의 단계(배경 제외)에서 마지막 만일 뒤에 그러면 종류의 단계가 하나 이상 있는지 본다.

    그리고·하지만·`*`의 종류는 파서가 앞 단계에서 이어받은 값이다. 개요를 펼쳐도 단계의 종류는 바뀌지 않으므로 펼친 각
    건도 이 검사로 함께 판단된다. 만일이 없으면 확인할 행동(검사·실행)이 없어 단언이 무엇을 보는지 정해지지 않으므로 받지
    않는다. 배경의 만일·그러면은 세지 않는다(배경만으로 시나리오의 단언을 대신하면 시나리오마다의 판단이 사라진다)."""
    kinds = [s["kind"] for s in scenario["steps"]]
    if "when" not in kinds:
        raise FeatureError(path, scenario["line"], "만일 단계가 없는 시나리오다. 확인할 행동(검사·실행)이 없어 받지 않는다")
    last_when = len(kinds) - 1 - kinds[::-1].index("when")
    if "then" not in kinds[last_when + 1:]:
        raise FeatureError(path, scenario["steps"][last_when]["line"],
                           "마지막 만일 단계 뒤에 그러면 단계가 없다. 결과를 단언하지 않는 시나리오는 통과로 셀 수 없다")


PLACEHOLDER_RE = re.compile(r"<([^<>\s](?:[^<>\n]*[^<>\s])?)>")
CODE_ARGUMENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


def _check_placeholders(scenario, path):
    """개요의 자리 표시자가 모든 예 표의 머리에 있고, 예 표의 열이 단계(또는 시나리오 이름)에서 쓰이는지 본다.

    자리 표시자는 앞뒤에 공백이 없는 `<이름>`만 센다. 소스 안의 비교식(`a < b && c > d`)을 자리 표시자로 잘못 읽지 않기
    위해서다. 문서 문자열(Salus 소스) 안의 `<str>`처럼 ASCII 식별자 하나인 것은 제네릭 인수일 수 있어, 예 표에 없으면
    자리 표시자로 보지 않는다(그런 이름의 오타는 이 검사로 잡지 못하고, 쓰이지 않게 된 열로만 드러난다). 시나리오 이름에만
    쓰인 열은 펼친 건을 구별하는 이름표로 보아 받는다."""
    plain, code = [scenario["name"]], []
    for item in scenario["steps"]:
        plain.append(item["text"])
        code.append(item.get("docstring", ""))
        plain.extend(cell for row in item.get("table", []) for cell in row)
    headers = {name for table in scenario["examples"] for name in table["header"]}
    used = {name for text in plain for name in PLACEHOLDER_RE.findall(text)}
    used |= {name for text in code for name in PLACEHOLDER_RE.findall(text)
             if name in headers or not CODE_ARGUMENT_RE.fullmatch(name)}
    for table in scenario["examples"]:
        header = set(table["header"])
        unknown = sorted(used - header)
        if unknown:
            raise FeatureError(path, table["line"], "예 표에 없는 자리 표시자가 쓰였다: "
                               + ", ".join(f"<{name}>" for name in unknown))
        unused = [name for name in table["header"] if name not in used]
        if unused:
            raise FeatureError(path, table["line"], "단계와 시나리오 이름 어디에서도 쓰이지 않는 예 표 열이 있다: "
                               + ", ".join(unused))


def _substitute(text, values):
    for key, value in values.items():
        text = text.replace(f"<{key}>", value)
    return text


def expand(feature):
    """시나리오 개요를 예 표의 줄마다 펼치고, 배경 단계와 상속 태그를 붙인 실행 단위(피클)의 목록을 돌려준다."""
    background = feature["background"]["steps"] if feature["background"] else []
    pickles = []
    for scenario in feature["scenarios"]:
        rows = [(None, {}, [])]
        if scenario["kind"] == "outline":
            rows = [(row["line"], dict(zip(table["header"], row["cells"])), table["tags"])
                    for table in scenario["examples"] for row in table["rows"]]
        for row_line, values, example_tags in rows:
            steps = []
            for step in [*background, *scenario["steps"]]:
                item = {key: step[key] for key in ("keyword", "kind", "line")}
                item["text"] = _substitute(step["text"], values)
                if "docstring" in step:
                    item["docstring"] = _substitute(step["docstring"], values)
                if "table" in step:
                    item["table"] = [[_substitute(cell, values) for cell in row] for row in step["table"]]
                steps.append(item)
            tags = list(dict.fromkeys([*feature["tags"], *scenario["tags"], *example_tags]))
            name = _substitute(scenario["name"], values)
            sid = f"{feature['path']}:{scenario['line']}" + (f":{row_line}" if row_line else "")
            pickles.append({"id": sid, "feature": feature["path"], "name": name, "line": scenario["line"],
                            "example_line": row_line, "tags": tags, "steps": steps})
    return pickles


# ---------------------------------------------------------------- 태그 식

def tag_filter(expression):
    """`@a and not (@b or @c)` 꼴의 식을 술어로 바꾼다. 잘못된 식은 ValueError다."""
    tokens = re.findall(r"\(|\)|[^\s()]+", expression)
    pos = 0

    def peek():
        return tokens[pos] if pos < len(tokens) else None

    def take():
        nonlocal pos
        pos += 1
        return tokens[pos - 1]

    def or_expr():
        left = and_expr()
        while peek() == "or":
            take()
            right = and_expr()
            left = (lambda a, b: lambda tags: a(tags) or b(tags))(left, right)
        return left

    def and_expr():
        left = not_expr()
        while peek() == "and":
            take()
            right = not_expr()
            left = (lambda a, b: lambda tags: a(tags) and b(tags))(left, right)
        return left

    def not_expr():
        token = peek()
        if token == "not":
            take()
            inner = not_expr()
            return lambda tags: not inner(tags)
        if token == "(":
            take()
            inner = or_expr()
            if peek() != ")":
                raise ValueError(f"태그 식 {expression!r}: 닫는 괄호가 없다")
            take()
            return inner
        if token is None or not token.startswith("@"):
            raise ValueError(f"태그 식 {expression!r}: `@태그`, not, 괄호가 올 자리에 {token!r}")
        take()
        return lambda tags: token in tags

    if not tokens:
        raise ValueError("빈 태그 식")
    result = or_expr()
    if pos != len(tokens):
        raise ValueError(f"태그 식 {expression!r}: 남은 낱말 {tokens[pos]!r}")
    return result


# ---------------------------------------------------------------- ID 대장

def load_registry(root=ROOT):
    """태그로 쓸 수 있는 ID다. HZ는 spec/p0-hazards.md의 행에서 읽는다(tools/doccheck/hazards.py와 같은 검사).
    RC·REQ는 이 저장소에 처리계 자체의 요구사항·위험 통제 ID를 등록한 문서가 없어 None이다(태그를 쓰면 오류)."""
    try:
        # 검수 사례 ID를 얻어 위해 행의 `case:` 참조를 tools/verify.py와 같은 규칙으로 검사한다.
        spec = importlib.util.spec_from_file_location("salus_verify_for_acceptance", ROOT / "tools/verify.py")
        verify = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(verify)
        case_ids = {case.id for case in verify.CASES}
        rows = verify.hazards.load(root, case_ids)
        ko_rel = "spec/p0-hazards.ko.md"
        if (Path(root) / ko_rel).is_file():
            ko_rows = verify.hazards.load(root, case_ids, hazards_rel=ko_rel)
            ko_by_id = {r["id"]: r["control"] for r in ko_rows}
            for row in rows:
                if row["id"] in ko_by_id:
                    row["control_ko"] = ko_by_id[row["id"]]
    except Exception as exc:  # 행렬 형식 오류(MatrixError)와 읽기 오류를 모두 도구 문제로 올린다
        raise Infra(f"spec/p0-hazards.md를 읽을 수 없다: {exc}") from None
    return {"HZ": {row["id"]: row for row in rows}, "RC": None, "REQ": None,
            "sources": {"HZ": "spec/p0-hazards.md"}}


def id_of(tag):
    """ID 태그면 (접두어, ID)를, 아니면 None을 돌려준다."""
    match = ID_TAG_RE.match(tag)
    return (match.group(1).upper(), tag[1:]) if match else None


def validate(features, registry):
    """태그의 ID와 통제·구절 기록을 검사하고, 기능별 통제 기록을 돌려준다. 문제는 FeatureError다."""
    controls = []
    for feature in features:
        path = feature["path"]
        tag_lines = [(feature["line"], feature["tags"])] + [(s["line"], s["tags"]) for s in feature["scenarios"]] + [
            (t["line"], t["tags"]) for s in feature["scenarios"] for t in s["examples"]]
        for line, tags in tag_lines:
            for tag in tags:
                found = id_of(tag)
                if not found:
                    continue
                prefix, ident = found
                if prefix == "CL":
                    raise FeatureError(path, line, f"{tag}: 주장 대장의 ID는 태그로 쓰지 않는다(tests/claims의 규약을 따른다)")
                if not ID_FORMS[prefix].match(ident):
                    raise FeatureError(path, line, f"{tag}: ID 형식이 틀렸다")
                known = registry.get(prefix)
                if known is None:
                    raise FeatureError(path, line, f"{tag}: 이 저장소에는 {prefix}- ID를 등록한 문서가 없어 쓸 수 없다")
                if ident not in known:
                    source = registry.get("sources", {}).get(prefix, prefix)
                    raise FeatureError(path, line, f"{tag}: {source}에 없는 ID다")
        controls.append(_control_record(feature, registry))
    return controls


def _control_record(feature, registry):
    path, lang = feature["path"], feature["language"]
    patterns = RECORDS[lang]
    control, clauses, no_evidence = None, {}, {}
    for item in feature["description"]:
        text, line = item["text"], item["line"]
        for kind, pattern in patterns.items():
            match = pattern.match(text)
            if not match:
                continue
            if kind == "control":
                if control is not None:
                    raise FeatureError(path, line, "통제 줄은 기능마다 하나다")
                control = {"text": match.group(1).strip(), "line": line}
            else:
                number, body = int(match.group(1)), match.group(2).strip()
                target = clauses if kind == "clause" else no_evidence
                if number in target:
                    raise FeatureError(path, line, f"구절 {number}의 기록이 두 번 있다")
                target[number] = {"text": body, "line": line}
    scenario_clauses = {}
    for scenario in feature["scenarios"]:
        numbers = [int(m.group(1)) for m in map(CLAUSE_TAG_RE.match, scenario["tags"]) if m]
        scenario_clauses[scenario["line"]] = numbers
    if control is None:
        if clauses or no_evidence or any(scenario_clauses.values()):
            raise FeatureError(path, feature["line"], "구절 기록과 구절 태그는 통제 줄이 있는 기능에만 쓴다")
        return None
    hazards = [ident for prefix, ident in filter(None, map(id_of, feature["tags"])) if prefix == "HZ"]
    if len(hazards) != 1:
        raise FeatureError(path, feature["line"], "통제 줄이 있는 기능에는 기능 머리에 위해 ID 태그가 하나만 있어야 한다")
    row = registry["HZ"][hazards[0]]
    valid_controls = {row["control"]}
    if "control_ko" in row:
        valid_controls.add(row["control_ko"])
    if control["text"] not in valid_controls:
        raise FeatureError(path, control["line"], f"통제 문장이 spec/p0-hazards.md의 {hazards[0]} 통제 열과 다르다. "
                           f"표의 문장: {row['control']!r}")
    if sorted(clauses) != list(range(1, len(clauses) + 1)):
        raise FeatureError(path, control["line"], "구절 번호는 1부터 빠짐없이 매긴다")
    for number, item in no_evidence.items():
        if number not in clauses:
            raise FeatureError(path, item["line"], f"근거 없음 {number}: 선언하지 않은 구절이다")
    covered = {}
    for scenario in feature["scenarios"]:
        numbers = scenario_clauses[scenario["line"]]
        if not numbers:
            raise FeatureError(path, scenario["line"], "통제 줄이 있는 기능의 시나리오에는 @구절-N 태그가 하나 이상 있어야 한다")
        for number in numbers:
            if number not in clauses:
                raise FeatureError(path, scenario["line"], f"@구절-{number}: 선언하지 않은 구절이다")
            if number in no_evidence:
                raise FeatureError(path, scenario["line"], f"@구절-{number}: 근거 없음으로 기록한 구절에 시나리오를 달았다. "
                                   "근거가 생겼으면 근거 없음 기록을 지운다")
            covered.setdefault(number, []).append(scenario["line"])
    for number, item in clauses.items():
        if number not in covered and number not in no_evidence:
            raise FeatureError(path, item["line"], f"구절 {number}에 시나리오도 근거 없음 기록도 없다")
    return {"feature": path, "hazard": hazards[0], "control": row["control"], "design_only": not row["cases"],
            "clauses": [{"number": n, "text": clauses[n]["text"], "scenario_lines": covered.get(n, []),
                         **({"no_evidence": no_evidence[n]["text"]} if n in no_evidence else {})}
                        for n in sorted(clauses)]}


# ---------------------------------------------------------------- 단계 정의

STEPS = []
ENGINES = {"AST": "ast", "MIR": "mir", "네이티브": "native", "릴리스": "release"}
ENGINE_LABEL = {"check": "검사", "ast": "AST", "mir": "MIR", "native": "네이티브", "release": "릴리스"}
DIAGNOSTIC_RE = re.compile(r"^(?P<path>[^\n:]+):(?P<line>\d+):(?P<column>\d+): \[(?P<code>E_[A-Z_]+)\] (?P<message>.*)$")
AUDIT_PREFIX = "audit:"


class StepFailed(AssertionError):
    """단계의 기대가 맞지 않았다(시나리오 실패)."""


def step(pattern, argument=None):
    """단계 정의를 등록한다. argument는 None(인수 없음), "docstring", "table" 가운데 하나다. 정의의 종류(given·when·
    then)는 함수 이름의 앞머리에서 읽는다. 종류가 다른 키워드로 쓴 단계(`그러면 처리계로 검사하면`)는 형식 오류다."""
    def register(function):
        kind = function.__name__.split("_", 1)[0]
        assert kind in ("given", "when", "then"), function.__name__
        STEPS.append({"pattern": re.compile(pattern), "source": pattern, "argument": argument, "kind": kind,
                      "function": function, "doc": (function.__doc__ or "").strip()})
        return function
    return register


class Context:
    """시나리오 하나의 상태다. 소스와 입력은 임시 디렉터리에 쓰고, 처리계는 그 디렉터리에서 상대 경로로 부른다."""

    def __init__(self, salus, workdir, timeout):
        self.salus, self.workdir, self.timeout = salus, Path(workdir), timeout
        self.source, self.stdin = None, None
        self.last = None       # 가장 최근 검사·실행: [(실행기, 결과)]
        self.history = []      # 모든 검사·실행의 결과

    def call(self, argv, stdin=None):
        # 보고서에 기계 고유 경로를 남기지 않도록 실행 파일은 이름만 적는다.
        shown = " ".join([Path(argv[0]).name, *map(str, argv[1:])])
        try:
            done = subprocess.run(argv, cwd=self.workdir, input=stdin if stdin is not None else b"",
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=self.timeout)
        except subprocess.TimeoutExpired:
            raise Infra(f"{self.timeout}초 시간 초과: {shown}", "timeout") from None
        except OSError as exc:
            raise Infra(f"실행 실패: {shown}: {exc}", "exec") from None

        def text(data):
            return data.decode("utf-8", "replace").replace("\r\n", "\n")
        if done.returncode < 0:
            # 신호로 끝난 실행은 출력이 중간에 끊겼을 수 있어, "비어 있다"·"없다" 같은 단언이 우연히 맞는다. 기대값
            # 불일치(실패)와 구별해 실행 오류로 올린다.
            number = -done.returncode
            try:
                name = signal.Signals(number).name
            except ValueError:
                name = f"신호 {number}"
            tail = text(done.stderr)[-300:]
            raise Infra(f"{name}({number})로 끝났다: {shown}" + (f"\n표준 오류 끝부분: {tail}" if tail else ""),
                        "signal") from None
        return {"returncode": done.returncode, "stdout": text(done.stdout), "stderr": text(done.stderr)}

    def execute(self, engine):
        if self.source is None:
            raise StepFailed("앞 단계에 Salus 소스가 없다")
        salus = str(self.salus)
        if engine == "check":
            return self.call([salus, "check", "main.sal"])
        if engine in ("ast", "mir"):
            options = ["--input", "input.txt"] if self.stdin is not None else []
            return self.call([salus, "run", "--engine", engine, *options, "main.sal"])
        compiler = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(compiler):
            raise Infra("네이티브 실행기에는 clang++가 필요하다. SALUS_CLANGXX로 경로를 지정할 수 있다")
        release = engine == "release"
        out_name = "main.release.out" if release else "main.out"
        build_args = [salus, "build", *(["--release"] if release else []), "-o", out_name, "main.sal"]
        build = self.call(build_args)
        if build["returncode"] != 0:
            return {**build, "phase": "build"}
        return {**self.call([str(self.workdir / out_name)], self.stdin), "phase": "executable",
                **({"build_output": build["stdout"] + build["stderr"]} if build["stdout"] or build["stderr"] else {})}

    def results(self):
        if not self.last:
            raise StepFailed("앞 단계에 검사나 실행이 없다")
        return self.last


def diagnostics(stderr):
    return [m.groupdict() for m in map(DIAGNOSTIC_RE.match, stderr.splitlines()) if m]


def each(context, check):
    """가장 최근 실행의 실행기마다 check(결과)를 부르고, 어긋난 실행기를 모아 실패로 올린다."""
    problems = []
    for engine, result in context.results():
        problem = check(result)
        if problem:
            problems.append(f"{ENGINE_LABEL[engine]}: {problem}")
    if problems:
        raise StepFailed("\n".join(problems))


def show(text):
    return "(비어 있음)" if text == "" else repr(text)


@step(r"다음 Salus 소스가 있다", "docstring")
def given_source(context, docstring):
    """문서 문자열을 main.sal로 쓴다. 진단 위치는 이 문서 문자열의 줄·열이다."""
    context.source = docstring + "\n"
    (context.workdir / "main.sal").write_text(context.source, encoding="utf-8")


@step(r"표준 입력이 다음과 같다", "docstring")
def given_stdin(context, docstring):
    """실행기의 표준 입력이다(AST·MIR은 `--input`, 네이티브·릴리스는 실행 파일의 표준 입력). 끝에 줄바꿈 하나를 붙인다."""
    context.stdin = (docstring + "\n").encode("utf-8")
    (context.workdir / "input.txt").write_bytes(context.stdin)


@step(r"처리계로 검사하면")
def when_check(context):
    """`salus check main.sal`."""
    context.last = [("check", context.execute("check"))]
    context.history.extend(context.last)


@step(r"(AST|MIR|네이티브|릴리스) 실행기로 실행하면")
def when_run(context, engine):
    """`salus run --engine ast|mir main.sal`, 또는 `salus build [--release] -o ... main.sal` 뒤 실행. 빌드가
    거부하면 그 빌드의 결과가 해당 실행기의 결과다."""
    key = ENGINES[engine]
    context.last = [(key, context.execute(key))]
    context.history.extend(context.last)


@step(r"세 실행기로 실행하면")
def when_run_all(context):
    """AST·MIR·네이티브로 차례로 실행한다. 뒤의 그러면 단계는 세 결과 각각에 적용한다."""
    context.last = [(key, context.execute(key)) for key in ("ast", "mir", "native")]
    context.history.extend(context.last)


@step(r"네 실행기로 실행하면")
def when_run_all_four(context):
    """AST·MIR·네이티브·릴리스로 차례로 실행한다. 뒤의 그러면 단계는 네 결과 각각에 적용한다."""
    context.last = [(key, context.execute(key)) for key in ("ast", "mir", "native", "release")]
    context.history.extend(context.last)


@step(r"종료 코드는 (\d+)이다")
def then_returncode(context, code):
    """종료 코드를 대조한다."""
    each(context, lambda r: None if r["returncode"] == int(code) else f"종료 코드 기대 {code}, 실제 {r['returncode']}")


@step(r"표준 출력은 다음과 같다", "docstring")
def then_stdout(context, docstring):
    """표준 출력 전체를 대조한다(문서 문자열의 끝에 줄바꿈 하나를 붙인 값)."""
    want = docstring + "\n"
    each(context, lambda r: None if r["stdout"] == want else f"표준 출력 기대 {show(want)}, 실제 {show(r['stdout'])}")


@step(r"표준 출력은 비어 있다")
def then_stdout_empty(context):
    """표준 출력이 빈 문자열인지 본다."""
    each(context, lambda r: None if r["stdout"] == "" else f"표준 출력 기대 (비어 있음), 실제 {show(r['stdout'])}")


@step(r'표준 출력에 "(.*)" 문자열이 (있다|없다)')
def then_stdout_contains(context, needle, presence):
    """표준 출력에 문자열이 들어 있는지(또는 없는지) 본다."""
    want = presence == "있다"
    each(context, lambda r: None if (needle in r["stdout"]) == want else
         f"표준 출력에 {needle!r}가 {'없다' if want else '있다'}: {show(r['stdout'])}")


@step(r"감사 줄은 차례대로 다음과 같다", "table")
def then_audit(context, table):
    """표준 오류에서 `audit:`로 시작하는 줄의 나머지를 차례대로 대조한다. 표는 한 칸짜리이고 한 줄이 감사 줄 하나다."""
    if any(len(row) != 1 for row in table):
        raise StepFailed("감사 줄 표는 한 칸짜리여야 한다")
    want = [row[0] for row in table]
    each(context, lambda r: None if audits(r) == want else f"감사 줄 기대 {want}, 실제 {audits(r)}")


def audits(result):
    return [line[len(AUDIT_PREFIX):] for line in result["stderr"].splitlines() if line.startswith(AUDIT_PREFIX)]


@step(r"감사 줄이 없다")
def then_no_audit(context):
    """표준 오류에 `audit:` 줄이 없는지 본다."""
    each(context, lambda r: None if not audits(r) else f"감사 줄 기대 없음, 실제 {audits(r)}")


@step(r"진단은 (\d+)행 (\d+)열의 (E_[A-Z_]+)이다")
def then_diagnostic(context, line, column, code):
    """표준 오류의 진단 줄(`main.sal:행:열: [코드] 설명`)이 정확히 하나이고 위치와 코드가 같은지 본다. 설명 문구 전체는
    대조하지 않는다."""
    def check(result):
        found = diagnostics(result["stderr"])
        got = [(d["path"], d["line"], d["column"], d["code"]) for d in found]
        if got != [("main.sal", line, column, code)]:
            return f"진단 기대 main.sal:{line}:{column} [{code}] 하나, 실제 {got or '(없음)'}"
        return None
    each(context, check)


@step(r"진단이 없다")
def then_no_diagnostic(context):
    """표준 오류에 진단 줄이 없는지 본다."""
    each(context, lambda r: None if not diagnostics(r["stderr"]) else
         f"진단 기대 없음, 실제 {[d['code'] for d in diagnostics(r['stderr'])]}: {show(r['stderr'])}")


@step(r'진단 설명에 "(.*)" 문자열이 있다')
def then_diagnostic_text(context, needle):
    """진단 줄 하나 이상이 있고 그 설명에 문자열이 들어 있는지 본다."""
    def check(result):
        found = diagnostics(result["stderr"])
        if not found:
            return "진단이 없다"
        if not any(needle in d["message"] for d in found):
            return f"진단 설명에 {needle!r}가 없다: {[d['message'] for d in found]}"
        return None
    each(context, check)


@step(r'어느 출력에도 "(.*)" 문자열이 없다')
def then_never_printed(context, needle):
    """이 시나리오에서 지금까지 한 모든 검사·실행(빌드 출력 포함)의 표준 출력과 표준 오류에 문자열이 없는지 본다."""
    if not context.history:
        raise StepFailed("앞 단계에 검사나 실행이 없다")
    leaked = [ENGINE_LABEL[engine] for engine, result in context.history
              if any(needle in result.get(key, "") for key in ("stdout", "stderr", "build_output"))]
    if leaked:
        raise StepFailed(f"{needle!r}가 나타난 실행: {', '.join(leaked)}")


def _check_engines_agree(context, expected_engines, mismatch_msg):
    runs = context.results()
    if [engine for engine, _ in runs] != expected_engines:
        raise StepFailed(mismatch_msg)
    base = runs[0][1]
    problems = [f"{ENGINE_LABEL[engine]}의 {key}가 AST와 다르다: {show(result[key])} 대 {show(base[key])}"
                for engine, result in runs[1:] for key in ("returncode", "stdout", "stderr") if result[key] != base[key]]
    if problems:
        raise StepFailed("\n".join(problems))


@step(r"세 실행기의 결과가 같다")
def then_engines_agree(context):
    """가장 최근 단계가 세 실행기 실행이었고 종료 코드, 표준 출력, 표준 오류가 모두 같은지 본다."""
    _check_engines_agree(context, ["ast", "mir", "native"], "가장 최근 단계가 세 실행기 실행이 아니다")


@step(r"네 실행기의 결과가 같다")
def then_four_engines_agree(context):
    """가장 최근 단계가 네 실행기 실행이었고 종료 코드, 표준 출력, 표준 오류가 모두 같은지 본다."""
    _check_engines_agree(context, ["ast", "mir", "native", "release"], "가장 최근 단계가 네 실행기 실행이 아니다")


def check_step_kinds(pickles):
    """정의 하나에만 맞는 단계의 키워드 종류(그리고·하지만은 이어받은 종류)가 정의의 종류와 같은지 본다. 다르면
    FeatureError다. `그러면 처리계로 검사하면`처럼 그러면 자리에 행동을 쓰면 단언 없는 시나리오가 단언이 있는 것처럼 보이기
    때문이다. 맞는 정의가 없거나 여럿인 단계는 실행 때 정의되지 않음으로 남긴다."""
    label = {"given": "조건", "when": "만일", "then": "그러면"}
    for pickle in pickles:
        for item in pickle["steps"]:
            found = [d for d in STEPS if d["pattern"].fullmatch(item["text"])]
            if len(found) == 1 and found[0]["kind"] != item["kind"]:
                raise FeatureError(pickle["feature"], item["line"],
                                   f"`{item['keyword']} {item['text']}`: {label[found[0]['kind']]} 단계의 정의인데 "
                                   f"{label[item['kind']]} 종류로 쓰였다")


def match_step(text, has_docstring, has_table):
    """(정의, 인수) 또는 (None, 사유)."""
    found = [(definition, match) for definition in STEPS for match in [definition["pattern"].fullmatch(text)] if match]
    if not found:
        return None, "맞는 단계 정의가 없다"
    if len(found) > 1:
        return None, "둘 이상의 단계 정의에 맞는다: " + ", ".join(d["source"] for d, _ in found)
    definition, match = found[0]
    need = definition["argument"]
    have = "docstring" if has_docstring else "table" if has_table else None
    if need != have:
        label = {"docstring": "문서 문자열", "table": "데이터 표", None: "인수 없음"}
        return None, f"단계 정의는 {label[need]}를 받는데 이 단계에는 {label[have]}이다"
    return definition, match.groups()


# ---------------------------------------------------------------- 실행

def run_pickle(pickle, salus, timeout, design_only):
    started = time.monotonic()
    steps = [{"keyword": s["keyword"], "text": s["text"], "line": s["line"], "status": "pending"} for s in pickle["steps"]]
    result = {**{k: pickle[k] for k in ("id", "feature", "name", "line", "example_line", "tags")}, "steps": steps}
    if design_only:
        for item in steps:
            item["status"] = "skipped"
        result.update(status="not_run", detail="태그의 위해 행이 모두 design_only다(연결된 실행 사례가 없다). "
                      "구현이 없는 통제의 시나리오는 통과로 세지 않는다")
        return result
    status, detail = "passed", None
    with tempfile.TemporaryDirectory(prefix="salus-acceptance-") as tmp:
        context = Context(salus, tmp, timeout)
        for source, item in zip(pickle["steps"], steps):
            if status != "passed":
                item["status"] = "skipped"
                continue
            definition, args = match_step(source["text"], "docstring" in source, "table" in source)
            if definition is None:
                item.update(status="undefined", message=args)
                status, detail = "undefined", f"{source['line']}행: 정의되지 않은 단계: {source['text']}"
                continue
            extra = [source["docstring"]] if definition["argument"] == "docstring" else (
                [source["table"]] if definition["argument"] == "table" else [])
            try:
                definition["function"](context, *args, *extra)
                item["status"] = "passed"
            except StepFailed as exc:
                item.update(status="failed", message=str(exc))
                status, detail = "failed", f"{source['line']}행: {source['text']}"
            except Infra as exc:
                item.update(status="error", message=str(exc), **({"error_kind": exc.kind} if exc.kind else {}))
                status, detail = "error", f"{source['line']}행: {exc}"
                if exc.kind:
                    result["error_kind"] = exc.kind
        result["runs"] = [{"engine": engine, **run} for engine, run in context.history]
    result["status"] = status
    if detail:
        result["detail"] = detail
    result["seconds"] = round(time.monotonic() - started, 2)
    return result


def discover(paths):
    files = []
    for raw in paths:
        path = Path(raw) if Path(raw).is_absolute() else ROOT / raw
        if path.is_dir():
            files.extend(sorted(path.glob("*.feature")))
        elif path.is_file():
            files.append(path)
        else:
            raise Infra(f"{raw}: 파일이나 디렉터리가 없다")
    if not files:
        raise Infra(f"{', '.join(paths)}: .feature 파일이 없다")
    return files


def display_path(path):
    try:
        return Path(path).resolve().relative_to(ROOT).as_posix()
    except ValueError:
        return Path(path).name


def load_features(files):
    features = []
    for path in files:
        try:
            text = Path(path).read_text(encoding="utf-8")
        except (OSError, UnicodeError) as exc:
            raise Infra(f"{display_path(path)}: 읽을 수 없다: {exc}") from None
        features.append(parse_feature(text, display_path(path)))
    return features


def git_head(root=ROOT):
    try:
        done = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return done.stdout.strip() or None if done.returncode == 0 else None


def build_report(features, controls, pickles, results, registry, salus, partial=False):
    """partial이면(--tags로 고른 실행) 시나리오가 없는 통제 목록을 None으로 둔다. 고르지 않은 통제까지 "시나리오 없음"으로
    섞이기 때문이다."""
    ids = {}
    for pickle in pickles:
        for tag in pickle["tags"]:
            found = id_of(tag)
            if found:
                ids.setdefault(found[1], []).append(pickle["id"])
    by_line = {(r["feature"], r["line"]): [] for r in results}
    for r in results:
        by_line[(r["feature"], r["line"])].append(r)
    clause_report = []
    for record in filter(None, controls):
        clauses = []
        for clause in record["clauses"]:
            entry = {"number": clause["number"], "text": clause["text"]}
            if "no_evidence" in clause:
                entry.update(status="no_evidence", reason=clause["no_evidence"], scenarios=[])
            else:
                runs = [r for line in clause["scenario_lines"] for r in by_line.get((record["feature"], line), [])]
                states = {r["status"] for r in runs}
                entry["scenarios"] = [r["id"] for r in runs]
                entry["status"] = next((s for s in ("error", "failed", "undefined", "not_run", "passed") if s in states),
                                       "not_selected")
            clauses.append(entry)
        clause_report.append({"hazard": record["hazard"], "feature": record["feature"], "control": record["control"],
                              "design_only": record["design_only"], "clauses": clauses})
    counts = {key: sum(r["status"] == key for r in results) for key in ("passed", "failed", "undefined", "error", "not_run")}
    counts["executed"] = counts["passed"] + counts["failed"] + counts["undefined"] + counts["error"]
    if counts["error"] or not counts["executed"]:
        status = "error"
    elif counts["failed"] or counts["undefined"]:
        status = "failed"
    else:
        status = "passed"
    salus_path = Path(salus)
    digest = hashlib.sha256(salus_path.read_bytes()).hexdigest() if salus_path.is_file() else None
    hazards = sorted(registry["HZ"])
    return {"schema": 1, "tool": "tools/acceptance.py", "commit": git_head(), "date": date.today().isoformat(),
            "salus": display_path(salus), "salus_sha256": digest, "status": status, "counts": counts,
            "features": [{"path": f["path"], "name": f["name"], "tags": f["tags"], "language": f["language"]}
                         for f in features],
            "scenarios": results, "ids": ids, "clauses": clause_report, "partial": partial,
            "controls_without_scenarios": None if partial else [h for h in hazards if h not in ids],
            "id_sources": {"HZ": "spec/p0-hazards.md", "RC": None, "REQ": None}}


LABEL = {"passed": "통과", "failed": "실패", "undefined": "정의되지 않음", "error": "오류", "not_run": "미실행",
         "skipped": "건너뜀", "no_evidence": "근거 없음", "not_selected": "고르지 않음", "pending": "대기"}


def render(report):
    out = [f"수용 시나리오 · 기능 {len(report['features'])}개 · 시나리오 {len(report['scenarios'])}건 · "
           f"처리계 {report['salus']}"]
    for r in report["scenarios"]:
        ids = " ".join(t[1:] for t in r["tags"] if id_of(t))
        out.append(f"{LABEL[r['status']]}  {r['id']}  [{ids}]  {r['name']}")
        if r["status"] in ("failed", "undefined", "error", "not_run"):
            for item in r["steps"]:
                if item["status"] in ("failed", "undefined", "error"):
                    out.append(f"    {item['line']}행 {item['keyword']} {item['text']}  → {LABEL[item['status']]}")
                    for line in item.get("message", "").splitlines():
                        out.append(f"      {line}")
            if r["status"] == "not_run":
                out.append(f"    {r['detail']}")
    if report["clauses"]:
        out.append("\n통제별 구절")
        for record in report["clauses"]:
            out.append(f"{record['hazard']}  {record['control']}")
            for clause in record["clauses"]:
                tail = (f": {clause['reason']}" if clause["status"] == "no_evidence"
                        else f" (시나리오 {len(clause['scenarios'])}건)")
                out.append(f"  구절 {clause['number']} {LABEL[clause['status']]}  {clause['text']}{tail}")
    missing = report["controls_without_scenarios"]
    if missing is None:
        out.append("\n부분 실행(--tags)이라 시나리오가 없는 위해 통제 목록은 내지 않는다(고르지 않은 통제가 섞인다)")
    else:
        out.append(f"\n시나리오가 없는 위해 통제 {len(missing)}건: {', '.join(missing) if missing else '-'}")
    c = report["counts"]
    out.append(f"합계: 통과 {c['passed']} · 실패 {c['failed']} · 정의되지 않음 {c['undefined']} · 오류 {c['error']} · "
               f"미실행 {c['not_run']} (실행 {c['executed']}건) → {LABEL.get(report['status'], report['status'])}")
    if not c["executed"]:
        out.append("실행한 시나리오가 0건이므로 성공으로 끝내지 않는다")
    return "\n".join(out) + "\n"


def list_steps():
    return "\n".join(f"{d['source']}{'  [' + d['argument'] + ']' if d['argument'] else ''}\n    {d['doc']}"
                     for d in STEPS) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description="위해 통제 ID에 묶인 수용 시나리오(.feature)를 실행한다. 종료 코드: 0 통과, "
                                 "1 실패·정의되지 않은 단계, 2 도구·입력 문제 또는 실행 0건.")
    ap.add_argument("paths", nargs="*", default=[DEFAULT_DIR], help=f".feature 파일이나 디렉터리(기본: {DEFAULT_DIR})")
    ap.add_argument("--tags", action="append", default=[], metavar="식",
                    help="태그 식(@a and not @b, 괄호). 여러 번 주면 모두 맞아야 한다")
    ap.add_argument("--list", action="store_true", help="실행하지 않고 고른 시나리오와 태그를 보여 준다")
    ap.add_argument("--steps", action="store_true", help="단계 정의 목록을 보여 준다")
    ap.add_argument("--json", metavar="경로", help="JSON 보고서를 쓴다. -면 표준 출력에 JSON만 쓴다")
    ap.add_argument("--salus", default=DEFAULT_SALUS, help=f"처리계 실행 파일(기본: {DEFAULT_SALUS})")
    ap.add_argument("--timeout", type=float, default=TIMEOUT, help=f"명령 하나의 시간 상한(초, 기본 {TIMEOUT})")
    args = ap.parse_args(argv)
    if args.steps:
        sys.stdout.write(list_steps())
        return 0
    try:
        filters = [tag_filter(expression) for expression in args.tags]
        registry = load_registry()
        features = load_features(discover(args.paths))
        controls = validate(features, registry)
        pickles = [p for f in features for p in expand(f)]
        for pickle in pickles:
            if not any(id_of(tag) for tag in pickle["tags"]):
                raise FeatureError(pickle["feature"], pickle["line"], "시나리오에 요구사항·위해 통제 ID 태그가 없다")
        check_step_kinds(pickles)
        selected = [p for p in pickles if all(f(p["tags"]) for f in filters)]
        if args.list:
            for p in selected:
                print(f"{p['id']}  {' '.join(p['tags'])}  {p['name']}")
            print(f"시나리오 {len(selected)}건")
            return 0
        salus = Path(args.salus) if Path(args.salus).is_absolute() else ROOT / args.salus
        if not (salus.is_file() and os.access(salus, os.X_OK)):
            raise Infra(f"처리계 실행 파일이 없다: {args.salus} (make -C compiler/prototype)")
        results = []
        for pickle in selected:
            hz = [registry["HZ"][ident] for prefix, ident in filter(None, map(id_of, pickle["tags"])) if prefix == "HZ"]
            design_only = bool(hz) and all(not row["cases"] for row in hz)
            results.append(run_pickle(pickle, salus.resolve(), args.timeout, design_only))
        report = build_report(features, controls, selected, results, registry, salus, partial=bool(filters))
    except (FeatureError, ValueError) as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    except Infra as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    if args.json == "-":
        sys.stdout.write(json.dumps(report, ensure_ascii=False, indent=1) + "\n")
    else:
        sys.stdout.write(render(report))
        if args.json:
            Path(args.json).write_text(json.dumps(report, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    return {"passed": 0, "failed": 1}.get(report["status"], 2)


if __name__ == "__main__":
    sys.exit(main())
