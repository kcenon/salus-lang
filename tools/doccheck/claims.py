"""Claim registry checks: spec/claims.md against [CL-XX] tags in scanned lines.

Errors use the codes 'unknown-claim', 'missing-declaration', 'duplicate-claim'
and 'invalid-claim'.  Untagged assertive Korean prose is only reported as an
advisory candidate in the stats; candidates never become errors.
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
INTRO_WORDS = ("머리말",)
MARKERS = ("컴파일되지 않는다", "않는다", "없다", "항상", "보장", "금지")
CANDIDATE_PATH_RE = re.compile(r"^(README\.md|docs/0[1-7]-[^/]*\.md)$")
EXCERPT_LIMIT = 160


def _issue(code, path, line, message):
    return {"code": code, "path": path, "line": max(int(line), 1), "message": message}


# ---------------------------------------------------------------- Markdown cells

def _code_span_end(text, i):
    """If a backtick run starts at i, return (run_len, end index after closing run or -1)."""
    k = 0
    while i + k < len(text) and text[i + k] == "`":
        k += 1
    closing = re.compile(r"(?<!`)" + "`" * k + r"(?!`)")
    m = closing.search(text, i + k)
    return k, (m.end() if m else -1)


def split_row(row):
    """Split a table row on unescaped pipes outside inline code."""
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
    """Blank inline code spans and HTML comments so literal examples are ignored."""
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


# ---------------------------------------------------------------- tags

def find_tags(text):
    """Return (valid_ids, malformed_tokens) for bracketed claim references in text."""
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


# ---------------------------------------------------------------- registry

def _active_lines(text):
    """Yield (line_no, line) for lines outside fenced code and HTML comment blocks."""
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
    # GFM also allows rows without a leading pipe; only care about claim-like ones.
    return "|" in s and bool(ORPHAN_FIRST_RE.match(s))


def _is_separator(line):
    if "|" not in line:
        return False
    cells = split_row(line)
    return bool(cells) and all(SEP_CELL_RE.match(c) for c in cells)


def _orphan_rows(lines, header_no, consumed, path):
    """Flag CL rows that sit outside any recognized table (e.g. after a stray blank line).

    Rows inside other well-formed tables (header + separator) are left alone, except
    for the registry's own block, where any CL row the registry parser did not
    consume is flagged as well.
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


def parse_registry(text, path=REGISTRY):
    """Return (rows, issues); rows are dicts with id, line, cells, location."""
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
    """Parse 'README 머리말·§1, 04 4.5.2' into [(doc, section)], or raise ValueError."""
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
    """Return the relative POSIX path for a doc reference, or raise ValueError.

    Filesystem failures surface as RuntimeError, like registry read failures.
    """
    try:
        if doc == "README":
            if not (root / "README.md").is_file():
                raise ValueError("README.md not found")
            return "README.md"
        matches = sorted((root / "docs").glob(doc + "-*.md"))
        matches = [p for p in matches if p.is_file()]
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


# ---------------------------------------------------------------- entry point

def _excerpt(text):
    text = " ".join(text.split())
    if len(text) <= EXCERPT_LIMIT:
        return text
    return text[:EXCERPT_LIMIT - 1].rstrip() + "…"


def _index_anchors(lines):
    """Map path -> {heading number: [line numbers of distinct headings]}.

    Returns (index, available); available is False when the scanner does not
    expose Line.anchor at all, in which case the legacy section rule applies.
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


# ---------------------------------------------------------------- sentences

TERMINATORS = ".!?。！？"
CLOSERS = "\"'”’)）」』]*_~"
ABBREVIATIONS = {"e.g", "i.e", "etc", "vs", "cf", "fig", "no", "approx", "al"}
TAG_ONLY_RE = re.compile(r"^\s*(?:\[\s*cl[^\[\]\n]{0,118}\]\s*,?\s*)+[.!?。！？,;:]*", re.IGNORECASE)
TRAILING_TAGS_RE = re.compile(r"(?:\[[^\[\]\n]{0,120}\]\s*)+$")
LIST_MARK_RE = re.compile(r"^\s*(?:>\s*)*(?:[-*+]\s*)?(?:[0-9]+|[A-Za-z])$")


def _mask_code(text):
    """Return text with inline code spans replaced by NULs (same length)."""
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
    """Split one physical line into sentences (inline code kept intact).

    Boundaries: a terminator followed by whitespace/end (not decimals, version
    numbers, list markers or common abbreviations), or a claim tag that closes
    a sentence ending in '다' and is followed by more text.  Tags at the start
    of a later sentence ('… 않는다. [CL-01] 다음 …') trail the previous one.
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
    # Leading tags of a later sentence trail the previous sentence.
    for x in range(1, len(spans)):
        a, b = spans[x]
        m = TAG_ONLY_RE.match(masked[a:b])
        if m and all(_is_tag_bracket(t) for t in re.findall(r"\[([^\[\]\n]*)\]", m.group(0))):
            spans[x - 1][1] = a + m.end()
            spans[x][0] = a + m.end()
    return [text[a:b].strip() for a, b in spans if text[a:b].strip()]


FIELD_LABEL_RE = re.compile(r"^(?:\*\*[^*\n]+\*\*|__[^_\n]+__|[^\s:：]{1,20})\s*[:：]\s*")


def _is_candidate(sentence):
    """Untagged sentence with an assertive marker outside code and field labels."""
    plain = strip_inline_code(sentence)
    valid, bad = find_tags(plain)
    if valid or bad:
        return False
    body = plain.strip()
    body = re.sub(r"^(?:>\s*)+", "", body)
    body = re.sub(r"^(?:[-*+]|[0-9]+[.)])\s+", "", body)
    body = re.sub(r"^\[[ xX]\]\s+", "", body)
    body = FIELD_LABEL_RE.sub("", body, count=1)
    if not any(m in body for m in MARKERS):
        return False
    words = re.findall(r"[^\s*_~]+", body)
    return len(words) >= 2


def check(root, lines):
    """Check the registry against scanned lines. Returns (stats, issues)."""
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

    # References inside registry prose cells (not ID, not location).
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

    # Index sections and citations from scanned lines (the ledger never cites itself).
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
            continue  # numbered heading
        raw = getattr(ln, "original", "") or ln.text
        raw = re.sub(r"<!--.*?-->", " ", raw)
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not any(m in strip_inline_code(raw) for m in MARKERS):
            continue
        nxt = by_pos.get((ln.path, ln.line + 1))
        if nxt is not None:
            nxt_raw = (getattr(nxt, "original", "") or nxt.text).strip()
            if re.match(r"^(=+|-+)$", nxt_raw) and not stripped.startswith("|"):
                continue  # setext heading
        if stripped.startswith("|"):
            if _is_separator(stripped):
                continue
            if nxt is not None and _is_separator(getattr(nxt, "original", "") or nxt.text):
                continue  # table header row: column names, not claims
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
