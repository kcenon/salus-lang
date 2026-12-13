"""주장 레지스트리 검사: spec/claims.md를 스캔한 줄의 [CL-XX] 태그와 대조한다.

오류는 'unknown-claim', 'missing-declaration', 'duplicate-claim',
'invalid-claim' 코드를 사용한다. 태그 없는 단정적 한국어 서술은 통계에서
권고 후보로만 보고되며, 후보는 결코 오류가 되지 않는다.
"""

import re
from pathlib import Path

REGISTRY = "spec/claims.md"
COLUMNS = 8
ID_RE = re.compile(r"^CL-[0-9]{2,}$")
BRACKET_RE = re.compile(r"\[([^\[\]\n]{0,120})\]")
CLAIMISH_RE = re.compile(r"^\s*cl(?:\s*[-_‐-―]\s*|\s+)?[0-9]", re.IGNORECASE)
FENCE_RE = re.compile(r"^\s{0,3}(`{3,}|~{3,})")
SEP_CELL_RE = re.compile(r"^\s*:?-+:?\s*$")
SECTION_RE = re.compile(r"^[0-9]+(?:\.[0-9]+)*$")
DOC_RE = re.compile(r"^(README|[0-9]{2})\s+(\S.*)$")
INTRO_WORDS = ("머리말", "intro", "Introduction")
MARKERS = (
    "컴파일되지 않는다", "않는다", "없다", "항상", "보장", "금지",
    "does not compile", "never", "always", "guaranteed", "guarantees",
    "forbidden", "prohibited", "cannot",
)
CANDIDATE_PATH_RE = re.compile(r"^(README(?:\.ko)?\.md|docs/0[1-7]-[^/]*\.md)$")
EXCERPT_LIMIT = 160


def _issue(code, path, line, message):
    return {"code": code, "path": path, "line": max(int(line), 1), "message": message}


# ---------------------------------------------------------------- Markdown 셀

def _code_span_end(text, i):
    """i에서 백틱 연속이 시작되면 (run_len, 닫는 연속 다음의 끝 인덱스 또는 -1)을 반환한다."""
    k = 0
    while i + k < len(text) and text[i + k] == "`":
        k += 1
    closing = re.compile(r"(?<!`)" + "`" * k + r"(?!`)")
    m = closing.search(text, i + k)
    return k, (m.end() if m else -1)


def split_row(row):
    """인라인 코드 밖의 이스케이프되지 않은 파이프로 표 행을 나눈다."""
    s = row.strip()
    cells, buf, i, n = [], [], 0, len(s)
    trailing_pipe = False
    while i < n:
        c = s[i]
        trailing_pipe = False
        if c == "\\" and i + 1 < n:
            buf.append("|" if s[i + 1] == "|" else s[i:i + 2])
            i += 2
        elif c == "`":
            k, end = _code_span_end(s, i)
            if end < 0:
                buf.append(s[i:i + k])
                i += k
            else:
                buf.append(s[i:end])
                i = end
        elif c == "|":
            cells.append("".join(buf))
            buf = []
            trailing_pipe = i == n - 1
            i += 1
        else:
            buf.append(c)
            i += 1
    if not trailing_pipe:
        cells.append("".join(buf))
    if s.startswith("|"):
        cells = cells[1:]
    return [c.strip() for c in cells]


def strip_inline_code(text):
    """리터럴 예제가 무시되도록 인라인 코드 구간과 HTML 주석을 비운다."""
    text = re.sub(r"<!--.*?-->", " ", text)
    out, i = [], 0
    while i < len(text):
        if text[i] == "`":
            k, end = _code_span_end(text, i)
            if end >= 0:
                out.append(" ")
                i = end
                continue
            out.append(text[i:i + k])
            i += k
            continue
        out.append(text[i])
        i += 1
    return "".join(out)


# ---------------------------------------------------------------- 태그

def find_tags(text):
    """텍스트에 있는 대괄호 주장 참조에 대해 (valid_ids, malformed_tokens)를 반환한다."""
    valid, bad = [], []
    for m in BRACKET_RE.finditer(text):
        content = m.group(1)
        if not (CLAIMISH_RE.match(content) or content.strip().upper().startswith("CL-")):
            continue
        parts = [p.strip() for p in content.split(",")]
        if all(ID_RE.match(p) for p in parts):
            valid.extend(parts)
        else:
            bad.append(m.group(0))
    return valid, bad


# ---------------------------------------------------------------- 레지스트리

def _active_lines(text):
    """펜스 코드와 HTML 주석 블록 밖의 줄에 대해 (line_no, line)을 내놓는다."""
    fence = None
    in_comment = False
    for no, line in enumerate(text.splitlines(), 1):
        if fence:
            stripped = line.strip()
            if stripped.startswith(fence) and set(stripped) == {fence[0]}:
                fence = None
            continue
        if in_comment:
            if "-->" in line:
                in_comment = False
            continue
        m = FENCE_RE.match(line)
        if m:
            fence = m.group(1)
            continue
        visible = re.sub(r"<!--.*?-->", "", line)
        if "<!--" in visible:
            in_comment = True
            visible = visible.split("<!--", 1)[0]
        yield no, visible


ORPHAN_FIRST_RE = re.compile(r"^\s*cl(?:\s*[-_‐-―]\s*|\s+)?[0-9]|^\s*cl-", re.IGNORECASE)


def _is_table_line(line):
    s = line.strip()
    if s.startswith("|"):
        return True
    # GFM은 앞쪽 파이프가 없는 행도 허용하며, 여기서는 주장처럼 보이는 행만 다룬다.
    return "|" in s and bool(ORPHAN_FIRST_RE.match(s))


def _is_separator(line):
    if "|" not in line:
        return False
    cells = split_row(line)
    return bool(cells) and all(SEP_CELL_RE.match(c) for c in cells)


def _orphan_rows(lines, header_no, consumed, path):
    """인식된 어떤 표에도 속하지 않는 CL 행(예: 잘못 들어간 빈 줄 뒤)을 표시한다.

    다른 올바른 표(헤더 + 구분선) 안의 행은 그대로 두지만, 레지스트리 자체
    블록에서는 레지스트리 파서가 소비하지 않은 CL 행도
    모두 표시한다.
    """
    issues = []
    i, n = 0, len(lines)
    while i < n:
        no, line = lines[i]
        if not _is_table_line(line):
            i += 1
            continue
        j = i
        while j + 1 < n and _is_table_line(lines[j + 1][1]) and lines[j + 1][0] == lines[j][0] + 1:
            j += 1
        block = lines[i:j + 1]
        is_ledger = any(bno == header_no for bno, _ in block)
        recognized = len(block) >= 2 and _is_separator(block[1][1])
        if is_ledger or not recognized:
            for bno, bline in block:
                if bno in consumed:
                    continue
                cells = split_row(bline)
                first = cells[0] if cells else ""
                if first and ORPHAN_FIRST_RE.match(first):
                    issues.append(_issue(
                        "invalid-claim", path, bno,
                        "orphan registry row %r outside the claim registry table "
                        "(blank line or break inside the table?)" % first))
        i = j + 1
    return issues


# 대장 표의 행에서 ID와 근거 위치를 추출한다. 떨어져 나간 행도 검사해 검증 항목이 조용히 누락되는 일을 잡는다.
def parse_registry(text, path=REGISTRY):
    """(rows, issues)를 반환한다. rows는 id, line, cells, location을 가진 dict다."""
    issues = []
    lines = list(_active_lines(text))
    start = None
    for idx in range(len(lines) - 1):
        no, line = lines[idx]
        if not line.lstrip().startswith("|"):
            continue
        cells = split_row(line)
        if not cells or cells[0] != "ID":
            continue
        nxt_no, nxt = lines[idx + 1]
        sep = split_row(nxt) if nxt.lstrip().startswith("|") else []
        if not sep or nxt_no != no + 1 or not all(SEP_CELL_RE.match(c) for c in sep):
            continue
        if len(cells) != COLUMNS or len(sep) != COLUMNS:
            issues.append(_issue("invalid-claim", path, no,
                                 "registry header must have %d columns, found %d"
                                 % (COLUMNS, len(cells))))
            return [], issues
        start = idx + 2
        break
    if start is None:
        issues.append(_issue("invalid-claim", path, 1, "no claim registry table found"))
        return [], issues

    rows = []
    header_no = lines[start - 2][0]
    consumed = {header_no, lines[start - 1][0]}
    prev_no = lines[start - 1][0]
    for no, line in lines[start:]:
        if no != prev_no + 1 or not line.strip().startswith("|"):
            break
        prev_no = no
        consumed.add(no)
        cells = split_row(line)
        if len(cells) != COLUMNS:
            issues.append(_issue("invalid-claim", path, no,
                                 "registry row must have %d columns, found %d"
                                 % (COLUMNS, len(cells))))
            continue
        empty = [i + 1 for i, c in enumerate(cells) if not c]
        if empty:
            issues.append(_issue("invalid-claim", path, no,
                                 "registry row has empty column(s) %s"
                                 % ", ".join(map(str, empty))))
            continue
        if not ID_RE.match(cells[0]):
            issues.append(_issue("invalid-claim", path, no,
                                 "malformed claim ID %r (expected CL-NN)" % cells[0]))
            continue
        rows.append({"id": cells[0], "line": no, "cells": cells, "location": cells[-1]})
    issues.extend(_orphan_rows(lines, header_no, consumed, path))
    if not rows and not issues:
        issues.append(_issue("invalid-claim", path, lines[start - 1][0], "claim registry is empty"))
    return rows, issues


def parse_location(text):
    """'README 머리말·§1, 04 4.5.2' 같은 위치를 (문서, 절) 쌍의 목록으로 바꾼다. 잘못된 표기는 ValueError로 보고한다."""
    refs = []
    for entry in text.split(","):
        entry = entry.strip()
        m = DOC_RE.match(entry)
        if not m:
            raise ValueError("bad location entry %r" % entry)
        doc, rest = m.group(1), m.group(2)
        for part in rest.split("·"):
            part = part.strip()
            if part in INTRO_WORDS:
                refs.append((doc, "intro"))
                continue
            sec = part[1:].strip() if part.startswith("§") else part
            if not SECTION_RE.match(sec):
                raise ValueError("bad section %r in %r" % (part, entry))
            refs.append((doc, sec))
    return refs


def _resolve_doc(root, doc):
    """문서 참조의 상대 POSIX 경로를 반환하거나 ValueError를 발생시킨다.

    파일 시스템 오류는 레지스트리 읽기 실패와 마찬가지로 RuntimeError로 드러난다.
    """
    try:
        if doc == "README":
            if not (root / "README.md").is_file():
                raise ValueError("README.md not found")
            return "README.md"
        matches = sorted((root / "docs").glob(doc + "-*.md"))
        matches = [p for p in matches if p.is_file() and not p.name.endswith(".ko.md")]
    except OSError as exc:
        raise RuntimeError("cannot inspect documents for %s: %s" % (doc, exc)) from exc
    if len(matches) != 1:
        raise ValueError("document %s must match exactly one docs/%s-*.md, found %d"
                         % (doc, doc, len(matches)))
    return "docs/" + matches[0].name


def _section_matches(actual, declared):
    if declared == "intro":
        return actual == "intro"
    return actual == declared or actual.startswith(declared + ".")


# ---------------------------------------------------------------- 진입점

def _excerpt(text):
    text = " ".join(text.split())
    if len(text) <= EXCERPT_LIMIT:
        return text
    return text[:EXCERPT_LIMIT - 1].rstrip() + "…"


def _index_anchors(lines):
    """path -> {heading number: [서로 다른 제목의 줄 번호]}로 매핑한다.

    (index, available)를 반환한다. 스캐너가 Line.anchor를 아예 제공하지 않으면
    available은 False이며, 이 경우 기존 섹션 규칙을 적용한다.
    """
    available = False
    index, prev = {}, {}
    for ln in lines:
        if hasattr(ln, "anchor"):
            available = True
        anchor = (getattr(ln, "anchor", "") or "").strip().rstrip(".")
        last = prev.get(ln.path)
        if anchor and not (last and last[1] == anchor and last[0] == ln.line - 1):
            index.setdefault(ln.path, {}).setdefault(anchor, []).append(ln.line)
        prev[ln.path] = (ln.line, anchor)
    return index, available


# ---------------------------------------------------------------- 문장

TERMINATORS = ".!?。！？"
CLOSERS = "\"'”’)）」』]*_~"
ABBREVIATIONS = {"e.g", "i.e", "etc", "vs", "cf", "fig", "no", "approx", "al"}
TAG_ONLY_RE = re.compile(r"^\s*(?:\[\s*cl[^\[\]\n]{0,118}\]\s*,?\s*)+[.!?。！？,;:]*", re.IGNORECASE)
TRAILING_TAGS_RE = re.compile(r"(?:\[[^\[\]\n]{0,120}\]\s*)+$")
LIST_MARK_RE = re.compile(r"^\s*(?:>\s*)*(?:[-*+]\s*)?(?:[0-9]+|[A-Za-z])$")


# 예제 코드의 문자열에 적힌 주장을 본문의 보장 문장으로 잘못 세지 않도록 코드 영역을 가린다.
def _mask_code(text):
    """인라인 코드 구간을 NUL로 바꾼 텍스트를 반환한다(길이는 같다)."""
    out, i, n = list(text), 0, len(text)
    while i < n:
        if text[i] == "`":
            k, end = _code_span_end(text, i)
            if end >= 0:
                for p in range(i, end):
                    out[p] = "\0"
                i = end
            else:
                i += k
            continue
        i += 1
    return "".join(out)


def _is_tag_bracket(content):
    return bool(CLAIMISH_RE.match(content) or content.strip().upper().startswith("CL-"))


def split_sentences(text):
    """물리적 한 줄을 문장으로 나눈다(인라인 코드는 그대로 유지한다).

    종결 부호 뒤에 공백이나 줄 끝이 오면 문장을 나눈다. 소수, 버전 번호,
    목록 표지, 흔한 약어에 쓰인 마침표는 단어의 일부로 취급한다.
    '다'로 끝난 문장 뒤에 주장 태그와 다음 문장이 이어지면 태그 다음에서 나눈다.
    예를 들어 '… 않는다. [CL-01] 다음 …'에서 [CL-01]은 앞 문장의 태그다.
    """
    masked = _mask_code(text)
    n = len(masked)
    cuts = set()
    seg_start = 0
    i = 0
    while i < n:
        ch = masked[i]
        if ch in TERMINATORS:
            j = i + 1
            while j < n and (masked[j] in TERMINATORS or masked[j] in CLOSERS):
                j += 1
            if j < n and not masked[j].isspace():
                i = j
                continue
            if ch == ".":
                before = masked[seg_start:i]
                word = re.search(r"(\S+)$", before)
                w = word.group(1).lower().lstrip("(\"'[") if word else ""
                if LIST_MARK_RE.match(before) or w in ABBREVIATIONS \
                        or re.fullmatch(r"(?:[a-z]\.)+[a-z]", w):
                    i = j
                    continue
            cuts.add(j)
            seg_start = j
            i = j
            continue
        i += 1

    for m in BRACKET_RE.finditer(masked):
        if not _is_tag_bracket(m.group(1)):
            continue
        e = m.end()
        k = e
        while k < n and masked[k].isspace():
            k += 1
        if k == e or k >= n or masked[k] == "[" or masked[k] in TERMINATORS or masked[k] in ",;:)":
            continue
        before = TRAILING_TAGS_RE.sub("", masked[:m.start()].rstrip()).rstrip()
        if before.endswith("다") or (before and before[-1] in TERMINATORS):
            cuts.add(e)

    bounds = [0] + sorted(c for c in cuts if 0 < c < n) + [n]
    spans = [[bounds[x], bounds[x + 1]] for x in range(len(bounds) - 1)]
    spans = [s for s in spans if masked[s[0]:s[1]].strip()]
    # 다음 문장의 앞쪽 태그는 이전 문장 뒤에 붙는다.
    for x in range(1, len(spans)):
        a, b = spans[x]
        m = TAG_ONLY_RE.match(masked[a:b])
        if m and all(_is_tag_bracket(t) for t in re.findall(r"\[([^\[\]\n]*)\]", m.group(0))):
            spans[x - 1][1] = a + m.end()
            spans[x][0] = a + m.end()
    return [text[a:b].strip() for a, b in spans if text[a:b].strip()]


FIELD_LABEL_RE = re.compile(r"^(?:\*\*[^*\n]+\*\*|__[^_\n]+__|[^\s:：]{1,20})\s*[:：]\s*")


def _is_candidate(sentence):
    """코드와 필드 레이블 밖에 단정 표지가 있는 태그 없는 문장이다."""
    plain = strip_inline_code(sentence)
    valid, bad = find_tags(plain)
    if valid or bad:
        return False
    body = plain.strip()
    body = re.sub(r"^(?:>\s*)+", "", body)
    body = re.sub(r"^(?:[-*+]|[0-9]+[.)])\s+", "", body)
    body = re.sub(r"^\[[ xX]\]\s+", "", body)
    body = FIELD_LABEL_RE.sub("", body, count=1)
    lowered = body.lower()
    if not any(m in lowered for m in MARKERS):
        return False
    words = re.findall(r"[^\s*_~]+", body)
    return len(words) >= 2


# 실제 선언과 인용, 대장의 위치를 연결한다. 확인이 필요한 문장 후보는 잘못된 참조 진단과 별도로 보고한다.
def check(root, lines):
    """레지스트리를 스캔한 줄과 대조한다. (stats, issues)를 반환한다."""
    root = Path(root)
    issues = []
    reg_path = root / REGISTRY
    rows = []
    try:
        exists = reg_path.is_file()
    except OSError as exc:
        raise RuntimeError("cannot read %s: %s" % (REGISTRY, exc)) from exc
    if not exists:
        issues.append(_issue("invalid-claim", REGISTRY, 1, "claim registry %s not found" % REGISTRY))
    else:
        try:
            text = reg_path.read_text(encoding="utf-8-sig")
        except (OSError, UnicodeError) as exc:
            raise RuntimeError("cannot read %s: %s" % (REGISTRY, exc)) from exc
        rows, reg_issues = parse_registry(text)
        issues.extend(reg_issues)

    registered = {}
    for row in rows:
        if row["id"] in registered:
            issues.append(_issue("duplicate-claim", REGISTRY, row["line"],
                                 "%s already registered at line %d"
                                 % (row["id"], registered[row["id"]]["line"])))
        else:
            registered[row["id"]] = row

    # 레지스트리 서술 셀(ID나 location이 아닌 셀) 안의 참조다.
    for row in registered.values():
        for cell in row["cells"][1:-1]:
            valid, bad = find_tags(strip_inline_code(cell))
            for tag in bad:
                issues.append(_issue("invalid-claim", REGISTRY, row["line"],
                                     "malformed claim tag %s" % tag))
            for cid in valid:
                if cid not in registered:
                    issues.append(_issue("unknown-claim", REGISTRY, row["line"],
                                         "[%s] is not registered" % cid))

    # 스캔한 줄에서 섹션과 인용을 색인한다(원장은 자기 자신을 인용하지 않는다).
    sections = {}
    citations = {}
    anchors, use_anchors = _index_anchors(lines)
    for ln in lines:
        sections.setdefault(ln.path, set()).add(ln.section)
        valid, bad = find_tags(ln.text)
        for tag in bad:
            issues.append(_issue("invalid-claim", ln.path, ln.line, "malformed claim tag %s" % tag))
        for cid in valid:
            if cid not in registered:
                issues.append(_issue("unknown-claim", ln.path, ln.line,
                                     "[%s] is not registered in %s" % (cid, REGISTRY)))
            elif ln.path != REGISTRY:
                citations.setdefault(cid, []).append((ln.path, ln.section))

    declarations = 0
    for cid in sorted(registered):
        row = registered[cid]
        try:
            refs = parse_location(row["location"])
        except ValueError as exc:
            issues.append(_issue("invalid-claim", REGISTRY, row["line"],
                                 "%s: %s" % (cid, exc)))
            continue
        for doc, sec in refs:
            label = "머리말" if sec == "intro" else sec
            try:
                rel = _resolve_doc(root, doc)
            except ValueError as exc:
                issues.append(_issue("invalid-claim", REGISTRY, row["line"], "%s: %s" % (cid, exc)))
                continue
            present = sections.get(rel, set())
            if sec != "intro":
                if use_anchors:
                    occ = anchors.get(rel, {}).get(sec, [])
                    if not occ:
                        below = sorted(s for s in present
                                       if isinstance(s, str) and s.startswith(sec + "."))
                        hint = (" (only subsections such as %s exist)" % below[0]) if below else ""
                        issues.append(_issue("invalid-claim", REGISTRY, row["line"],
                                             "%s: section %s not found in %s: no heading "
                                             "numbered exactly %s%s"
                                             % (cid, sec, rel, sec, hint)))
                        continue
                    if len(occ) > 1:
                        issues.append(_issue("invalid-claim", REGISTRY, row["line"],
                                             "%s: section %s is ambiguous in %s: heading %s "
                                             "appears %d times (lines %s)"
                                             % (cid, sec, rel, sec, len(occ),
                                                ", ".join(map(str, occ)))))
                        continue
                elif not any(_section_matches(s, sec) for s in present):
                    issues.append(_issue("invalid-claim", REGISTRY, row["line"],
                                         "%s: section %s not found in %s" % (cid, sec, rel)))
                    continue
            declarations += 1
            if not any(p == rel and _section_matches(s, sec) for p, s in citations.get(cid, ())):
                issues.append(_issue("missing-declaration", REGISTRY, row["line"],
                                     "%s declared in %s %s but no [%s] tag found there"
                                     % (cid, rel, label, cid)))

    candidates, cand_seen = [], set()
    by_pos = {(ln.path, ln.line): ln for ln in lines}
    for ln in lines:
        if not ln.prose or not CANDIDATE_PATH_RE.match(ln.path):
            continue
        if getattr(ln, "anchor", ""):
            continue  # 번호 붙은 제목
        raw = getattr(ln, "original", "") or ln.text
        raw = re.sub(r"<!--.*?-->", " ", raw)
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not any(m in strip_inline_code(raw).lower() for m in MARKERS):
            continue
        nxt = by_pos.get((ln.path, ln.line + 1))
        if nxt is not None:
            nxt_raw = (getattr(nxt, "original", "") or nxt.text).strip()
            if re.match(r"^(=+|-+)$", nxt_raw) and not stripped.startswith("|"):
                continue  # setext 제목
        if stripped.startswith("|"):
            if _is_separator(stripped):
                continue
            if nxt is not None and _is_separator(getattr(nxt, "original", "") or nxt.text):
                continue  # 표 헤더 행: 주장이 아닌 열 이름이다
            units = split_row(stripped)
        else:
            units = [raw]
        for unit in units:
            for sentence in split_sentences(unit):
                if not _is_candidate(sentence):
                    continue
                excerpt = _excerpt(sentence)
                key = (ln.path, ln.line, excerpt)
                if key in cand_seen:
                    continue
                cand_seen.add(key)
                candidates.append({"path": ln.path, "line": ln.line, "text": excerpt})
    candidates.sort(key=lambda c: (c["path"], c["line"]))

    unique, seen = [], set()
    for item in issues:
        key = (item["code"], item["path"], item["line"], item["message"])
        if key not in seen:
            seen.add(key)
            unique.append(item)
    unique.sort(key=lambda i: (i["path"], i["line"], i["code"], i["message"]))

    stats = {
        "registered": len(registered),
        "declarations": declarations,
        "citations": sum(len(v) for v in citations.values()),
        "candidates": candidates,
    }
    return stats, unique
