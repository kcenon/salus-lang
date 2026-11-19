"""Discover and scan Salus design documents and examples.

scan(root) walks README.md, docs/**/*.md and examples/**/*.sal and returns
prose/comment lines (for claim checks), Salus snippets (for marker checks)
and scan-level issues.  Salus code is never executed.
"""

import bisect
import re
from pathlib import Path
from typing import List, NamedTuple, Optional, Tuple


class Line(NamedTuple):
    path: str
    line: int
    section: str
    text: str
    prose: bool
    anchor: str = ""    # full numeric section, only on explicit numbered headings
    original: str = ""  # stripped physical source line (prose lines only)


class Snippet(NamedTuple):
    path: str
    line: int
    kind: str
    lines: List[str]
    column_offsets: Tuple[int, ...] = ()  # Markdown container prefix removed on each physical line


def issue(code: str, path: str, line: int, message: str) -> dict:
    return {"code": code, "path": path, "line": line, "message": message}


# --------------------------------------------------------------------------
# Discovery and reading

def discover(root: Path) -> List[str]:
    """Return input paths relative to root, POSIX style, deterministic order."""
    found = []
    if (root / "README.md").is_file():
        found.append("README.md")
    for sub, pattern in (("docs", "*.md"), ("examples", "*.sal")):
        base = root / sub
        if base.is_dir():
            found.extend(sorted(
                p.relative_to(root).as_posix()
                for p in base.rglob(pattern) if p.is_file()
            ))
    return found


def split_lines(text: str) -> List[str]:
    """Split into physical lines without terminators (only \\n / \\r\\n)."""
    if text.startswith("﻿"):
        text = text[1:]
    if not text:
        return []
    rows = text.split("\n")
    if rows[-1] == "":
        rows.pop()
    return [r[:-1] if r.endswith("\r") else r for r in rows]


def scan(root: Path) -> Tuple[List[Line], List[Snippet], List[dict]]:
    root = Path(root)
    lines: List[Line] = []
    snippets: List[Snippet] = []
    issues: List[dict] = []
    if not (root / "README.md").is_file():
        issues.append(issue("missing-readme", "README.md", 1,
                            "README.md not found at repository root"))
    for rel in discover(root):
        data = (root / rel).read_bytes()  # OSError propagates: unrecoverable
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError as exc:
            line = data[:exc.start].count(b"\n") + 1
            issues.append(issue("decode-error", rel, line,
                                f"file is not valid UTF-8: {exc.reason}"))
            continue
        rows = split_lines(text)
        if rel.endswith(".sal"):
            snippets.append(Snippet(rel, 1, "file", rows))
            _emit_comments(rel, 1, "", rows, lines)
        else:
            _scan_markdown(rel, rows, lines, snippets, issues)
    return lines, snippets, issues


# --------------------------------------------------------------------------
# Markdown

FENCE_RE = re.compile(r"^( {0,3})(`{3,}|~{3,})(.*)$")
FENCE_CLOSE_RE = re.compile(r"^ {0,3}(`{3,}|~{3,})[ \t]*$")
HEADING_RE = re.compile(r"^ {0,3}(#{1,6})(?:[ \t]+(.*?))?[ \t]*$")
CLOSING_HASHES_RE = re.compile(r"(?:^|[ \t]+)#+$")
SECTION_NUM_RE = re.compile(r"^(\d+(?:\.\d+)*)\.?(?=\s|$)")
BACKTICKS_RE = re.compile(r"`+")


def _code_span_ranges(text: str) -> List[Tuple[int, int]]:
    """(start, end) ranges of inline code spans, including their backticks."""
    runs = [(m.start(), m.end()) for m in BACKTICKS_RE.finditer(text)]
    ranges = []
    i = 0
    while i < len(runs):
        start, end = runs[i]
        size = end - start
        for j in range(i + 1, len(runs)):
            if runs[j][1] - runs[j][0] == size:
                ranges.append((start, runs[j][1]))
                i = j
                break
        i += 1
    return ranges


def _mask(chars: List[str], start: int, end: int) -> None:
    """Replace chars[start:end] with spaces, keeping newlines (same length)."""
    for k in range(start, end):
        if chars[k] != "\n":
            chars[k] = " "


def strip_code_spans(text: str) -> str:
    """Mask inline code spans with spaces (same length, newlines kept).

    Masking rather than deleting keeps text on either side of a span apart,
    so e.g. "[CL-`x`99]" can never turn into a "[CL-99]" tag.
    """
    chars = list(text)
    for start, end in _code_span_ranges(text):
        _mask(chars, start, end)
    return "".join(chars)


def strip_html_comments(text: str, in_comment: bool) -> Tuple[str, bool]:
    """Mask HTML comments in one line with spaces; return (residual, still_open)."""
    spans = _code_span_ranges(text)
    chars = list(text)
    i, search = 0, 0
    while i < len(text):
        if in_comment:
            j = text.find("-->", search)
            end = len(text) if j < 0 else j + 3
            _mask(chars, i, end)
            if j < 0:
                break
            i = search = end
            in_comment = False
            continue
        j = text.find("<!--", i)
        while j >= 0 and any(s <= j < e for s, e in spans):
            j = text.find("<!--", j + 1)
        if j < 0:
            break
        i, search, in_comment = j, j + 4, True
    return "".join(chars), in_comment


# Markdown containers (blockquotes and list items) around fenced code.
# A container is (">", 0) for a blockquote or ("li", width) for a list item
# whose content starts `width` columns after the enclosing container's content.
QUOTE_RE = re.compile(r" {0,3}>[ \t]?")
LIST_ITEM_RE = re.compile(r"( {0,3})([-+*]|\d{1,9}[.)])( +)(?=\S)")


def _open_containers(raw: str) -> Tuple[List[Tuple[str, int]], str]:
    """Parse blockquote / list markers at the start of a line.

    Returns (containers, content after all container prefixes)."""
    containers: List[Tuple[str, int]] = []
    rest = raw
    while True:
        m = QUOTE_RE.match(rest)
        if m:
            containers.append((">", 0))
            rest = rest[m.end():]
            continue
        m = LIST_ITEM_RE.match(rest)
        if m:
            pad = len(m.group(3))
            if pad > 4:  # content is indented code; marker takes one space
                pad = 1
            width = len(m.group(1)) + len(m.group(2)) + pad
            containers.append(("li", width))
            rest = rest[width:]
            continue
        return containers, rest


def _continue_containers(raw: str, containers: List[Tuple[str, int]]) -> Optional[str]:
    """Strip the container prefix from a continuation line.

    Returns the content, or None if the line ends one of the containers."""
    rest = raw
    for kind, width in containers:
        if kind == ">":
            m = QUOTE_RE.match(rest)
            if not m:
                return None
            rest = rest[m.end():]
        elif not rest.strip():
            rest = ""  # blank lines continue a list item
        elif len(rest) - len(rest.lstrip(" ")) >= width:
            rest = rest[width:]
        else:
            return None
    return rest


class _Fence:
    def __init__(self, char: str, size: int, salus: bool, line: int,
                 containers: List[Tuple[str, int]]):
        self.char, self.size, self.salus, self.line = char, size, salus, line
        self.containers = containers
        self.body: List[str] = []
        self.column_offsets: List[int] = []

    def closed_by(self, content: str) -> bool:
        m = FENCE_CLOSE_RE.match(content)
        return bool(m) and m.group(1)[0] == self.char and len(m.group(1)) >= self.size


def _open_fence(raw: str, lineno: int) -> Optional[_Fence]:
    containers, content = _open_containers(raw)
    m = FENCE_RE.match(content)
    if not m:
        return None
    run, info = m.group(2), m.group(3)
    if run[0] == "`" and "`" in info:
        return None
    words = info.split()
    salus = bool(words) and words[0].lower() == "salus"
    return _Fence(run[0], len(run), salus, lineno, containers)


def _scan_markdown(path, rows, lines_out, snippets_out, issues):
    section = "intro"
    stack: List[Tuple[int, str]] = []  # (heading level, section) for H2+
    fence: Optional[_Fence] = None
    in_comment = False
    para: List[Tuple[int, str, str]] = []  # (line, residual, section)

    def flush():
        if not para:
            return
        joined = strip_code_spans("\n".join(r for _, r, _ in para))
        for (lineno, _, sec), text in zip(para, joined.split("\n")):
            text = text.strip()
            if text:
                lines_out.append(Line(path, lineno, sec, text, True,
                                      original=rows[lineno - 1].strip()))
        para.clear()

    for lineno, raw in enumerate(rows, 1):
        if fence is not None:
            content = _continue_containers(raw, fence.containers)
            if content is not None and not fence.closed_by(content):
                if fence.salus:
                    fence.body.append(content)
                    fence.column_offsets.append(len(raw) - len(content))
                continue
            # Closing fence, or the enclosing container ended (in which case
            # this line is processed afresh below).
            if fence.salus:
                _finish_fence(path, fence, section, lines_out, snippets_out)
            fence = None
            if content is not None:
                continue

        if not in_comment:
            opened = _open_fence(raw, lineno)
            if opened is not None:
                flush()
                fence = opened
                continue
            h = HEADING_RE.match(raw)
            if h:
                flush()
                level = len(h.group(1))
                content = CLOSING_HASHES_RE.sub("", h.group(2) or "")
                content, in_comment = strip_html_comments(content, False)
                content = content.strip()
                anchor = ""
                if level >= 2:
                    section, explicit = _heading_section(level, content, stack)
                    if explicit:
                        anchor = section
                text = strip_code_spans(content).strip()
                if text:
                    lines_out.append(Line(path, lineno, section, text, True,
                                          anchor, raw.strip()))
                continue

        residual, in_comment = strip_html_comments(raw, in_comment)
        if residual.strip():
            para.append((lineno, residual, section))
        else:
            flush()

    flush()
    if fence is not None and fence.salus:
        issues.append(issue(
            "unclosed-fence", path, fence.line,
            f"Salus fence opened at line {fence.line} is never closed; "
            f"add a closing {fence.char * fence.size} line"))


def _heading_section(level: int, content: str,
                     stack: List[Tuple[int, str]]) -> Tuple[str, bool]:
    """Return (section, explicitly numbered) for an H2+ heading."""
    while stack and stack[-1][0] >= level:
        stack.pop()
    m = SECTION_NUM_RE.match(content)
    if m:
        sec = m.group(1)
    elif level == 2:
        sec = ""
    elif not stack:
        sec = "intro"  # subsection before any H2
    else:
        sec = stack[-1][1]
    stack.append((level, sec))
    return sec, bool(m)


def _finish_fence(path, fence, section, lines_out, snippets_out):
    first = fence.line + 1
    snippets_out.append(Snippet(path, first, "block", list(fence.body), tuple(fence.column_offsets)))
    _emit_comments(path, first, section, fence.body, lines_out)


def _emit_comments(path, first, section, body, lines_out):
    for offset, (_, comment) in enumerate(code_lines(body)):
        text = comment.strip()
        if text:
            lines_out.append(Line(path, first + offset, section, text, False))


# --------------------------------------------------------------------------
# Salus lexing

def _is_ident(ch: str) -> bool:
    return ch.isalnum() or ch == "_"


class _Lexer:
    """Blank strings/chars/comments in Salus source, collecting // comments."""

    def __init__(self, lines: List[str]):
        self.text = "\n".join(lines)
        self.out = list(self.text)
        self.comments = [""] * len(lines)
        self.starts = [0]
        for i, ch in enumerate(self.text):
            if ch == "\n":
                self.starts.append(i + 1)

    def blank(self, a: int, b: int) -> None:
        for k in range(a, min(b, len(self.out))):
            if self.out[k] != "\n":
                self.out[k] = " "

    def code(self, i: int, nested: bool = False, record: bool = True) -> int:
        """Lex code from i; if nested, stop at an unmatched '}' (its index)."""
        text, n = self.text, len(self.text)
        depth = 0
        while i < n:
            c = text[i]
            nxt = text[i + 1] if i + 1 < n else ""
            prev_ident = i > 0 and _is_ident(text[i - 1])
            if c == "/" and nxt == "/":
                end = text.find("\n", i)
                end = n if end < 0 else end
                if record:
                    row = bisect.bisect_right(self.starts, i) - 1
                    self.comments[row] = text[i + 2:end]
                self.blank(i, end)
                i = end
            elif c == "/" and nxt == "*":
                i = self.block_comment(i)
            elif c == '"':
                i = self.string(i + 1, fmt=False)
            elif c in "rbf" and not prev_ident:
                i = self._prefixed(i) or i + 1
            elif c == "'":
                i = self.char(i)
            elif nested and c == "{":
                depth += 1
                i += 1
            elif nested and c == "}":
                if depth == 0:
                    return i
                depth -= 1
                i += 1
            else:
                i += 1
        return n

    def _prefixed(self, i: int) -> int:
        """Handle r"..", r#".."#, b"..", f"..", b'..'; return 0 if not a literal."""
        text, n = self.text, len(self.text)
        c = text[i]
        if c == "r":
            j = i + 1
            while j < n and text[j] == "#":
                j += 1
            if j < n and text[j] == '"':
                return self.raw_string(j + 1, j - i - 1)
            return 0
        if i + 1 < n and text[i + 1] == '"':
            return self.string(i + 2, fmt=(c == "f"))
        if c == "b" and i + 1 < n and text[i + 1] == "'":
            return self.char(i + 1) if self._is_char(i + 1) else 0
        return 0

    def block_comment(self, i: int) -> int:
        text, n = self.text, len(self.text)
        start, depth = i, 0
        while i < n:
            if text.startswith("/*", i):
                depth += 1
                i += 2
            elif text.startswith("*/", i):
                depth -= 1
                i += 2
                if depth == 0:
                    break
            else:
                i += 1
        self.blank(start, i)
        return i

    def string(self, i: int, fmt: bool) -> int:
        """i is just after the opening quote; returns index after closing quote."""
        text, n = self.text, len(self.text)
        while i < n:
            c = text[i]
            if c == "\\":
                self.blank(i, i + 2)
                i += 2
            elif c == '"':
                return i + 1
            elif fmt and c == "{":
                if text.startswith("{{", i):
                    self.blank(i, i + 2)
                    i += 2
                    continue
                end = self.code(i + 1, nested=True, record=False)
                self.blank(i, end + 1)
                i = end + 1
            else:
                self.blank(i, i + 1)
                i += 1
        return n

    def raw_string(self, i: int, hashes: int) -> int:
        term = '"' + "#" * hashes
        end = self.text.find(term, i)
        if end < 0:
            self.blank(i, len(self.text))
            return len(self.text)
        self.blank(i, end)
        return end + len(term)

    def _is_char(self, i: int) -> bool:
        return self._char_end(i) is not None

    def _char_end(self, i: int) -> Optional[int]:
        """Index of the closing quote of a char literal at i, else None (lifetime)."""
        text, n = self.text, len(self.text)
        if i + 1 >= n or text[i + 1] == "\n":
            return None
        if text[i + 1] == "\\":
            line_end = text.find("\n", i)
            line_end = n if line_end < 0 else line_end
            end = text.find("'", i + 3, line_end)
            return end if end >= 0 else None
        if i + 2 < n and text[i + 2] == "'" and text[i + 1] != "'":
            return i + 2
        return None

    def char(self, i: int) -> int:
        end = self._char_end(i)
        if end is None:
            return i + 1  # lifetime or label such as 'a
        self.blank(i + 1, end)
        return end + 1


def code_lines(lines: List[str]) -> List[Tuple[str, str]]:
    """Per line: (code with string/char/comment contents blanked, // comment text)."""
    lexer = _Lexer(list(lines))
    lexer.code(0)
    code = "".join(lexer.out).split("\n") if lines else []
    return list(zip(code, lexer.comments))
