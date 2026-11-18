"""Check doc markers and error expectations in Salus snippets.

Block markers (one per snippet, as a true ``//`` line comment, either on the
first nonblank line or appended to real code):

    // doc: fragment(reason: "...", reviewer: "...")
    // doc: roadmap(task: "...", reason: "...", reviewer: "...")
    // doc: requires borrowck-2

Fields may be given by keyword (``key: value`` or ``key = value``) or
positionally in the order shown; values may be bare or double-quoted.

Line expectations attach to actual code on the same physical line:

    let y: u8 = x as u8;   // ❌ 오류: ... // expect-error: E_TYPE
"""

import re
from bisect import bisect_right
from pathlib import Path

from scan import code_lines

ERROR_SIGN = "❌"  # ❌

MARKER_FIELDS = {
    "fragment": ("reason", "reviewer"),
    "roadmap": ("task", "reason", "reviewer"),
}
REQUIRES_VALUES = ("borrowck-2",)

# Exact task names from roadmap §8.13 that have code-evidence detectors.
TASK_IMPORT_CPP = "import cpp"
TASK_CLASS_C = "Class C 제품 적용"
TASK_RENDER_3D = "3D 렌더링"

# Detectors run on the masked code of the whole snippet joined with newlines
# (strings, chars and comments blanked), so ``\s`` also spans line breaks and
# blanked comments.  The reported line is the line where the match starts.
_DISPLAYED_TYPE = r"(?:&\s*(?:mut\s+)?)?Displayed(?![\w])"
FEATURE_PATTERNS = {
    TASK_IMPORT_CPP: [
        re.compile(r"(?<![\w.:])import\s+cpp(?![\w.:])"),
    ],
    TASK_CLASS_C: [
        re.compile(r"#!\[\s*safety_class\s*\(\s*C\s*\)\s*\]"),
    ],
    TASK_RENDER_3D: [
        re.compile(r"(?<![\w.:])import\s+med\s*\.\s*render(?!\w)"),
        re.compile(r"(?<![\w.])med\s*::\s*render(?!\w)"),
        re.compile(r"(?<![\w.])Volume\s*::\s*from_series(?!\w)"),
        # Displayed only in type-use positions: `: T`, `-> T`, `as T`.
        re.compile(r"(?<!:):(?!:)\s*" + _DISPLAYED_TYPE),
        re.compile(r"->\s*" + _DISPLAYED_TYPE),
        re.compile(r"(?<![\w.])as\s+" + _DISPLAYED_TYPE),
    ],
}
SUPPORTED_TASKS = tuple(FEATURE_PATTERNS)

DOC_RE = re.compile(r"^\s*doc\s*:")
# An expectation attempt is a // segment that starts with the directive.
EXPECT_START_RE = re.compile(r"^\s*expect-error")
EXPECT_RE = re.compile(r"^\s*expect-error\s*:\s*(\S+)\s*$")
CODE_NAME_RE = re.compile(r"^E_[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*$", re.ASCII)

REGISTRY_REL = "spec/diagnostics.md"
FENCE_RE = re.compile(r"^ {0,3}(`{3,}|~{3,})(.*)$")
TABLE_LINE_RE = re.compile(r"^ {0,3}\|")
DELIM_RE = re.compile(r"^\|?\s*:?-+:?\s*(?:\|\s*:?-+:?\s*)*\|?$")
CODE_CELL_RE = re.compile(r"^`([^`]*)`$")


def _issue(code, path, line, message):
    return {"code": code, "path": path, "line": line, "message": message}


def _markdown_lines(text):
    """Yield (lineno, text) for lines outside fences, with HTML comments removed."""
    fence = None
    in_comment = False
    for lineno, raw in enumerate(text.splitlines(), 1):
        if fence is not None:
            m = FENCE_RE.match(raw)
            if (m and m.group(1)[0] == fence[0] and len(m.group(1)) >= len(fence)
                    and not m.group(2).strip()):
                fence = None
            continue
        out, rest = [], raw
        while rest:
            if in_comment:
                end = rest.find("-->")
                if end < 0:
                    rest = ""
                else:
                    rest = rest[end + 3:]
                    in_comment = False
            else:
                begin = rest.find("<!--")
                if begin < 0:
                    out.append(rest)
                    rest = ""
                else:
                    out.append(rest[:begin])
                    rest = rest[begin + 4:]
                    in_comment = True
        line = "".join(out)
        m = FENCE_RE.match(line)
        if m and not (m.group(1)[0] == "`" and "`" in m.group(2)):
            fence = m.group(1)
            continue
        yield lineno, line


def _first_cell(row):
    """Return (first_cell, complete) for a '|'-led row, or (None, False)."""
    row = row.strip()
    if not row.startswith("|"):
        return None, False
    i, n = 1, len(row)
    cell = None
    while i < n:
        ch = row[i]
        if ch == "\\":
            i += 2
            continue
        if ch == "`":
            j = i
            while j < n and row[j] == "`":
                j += 1
            ticks = row[i:j]
            close = row.find(ticks, j)
            while close >= 0 and close + len(ticks) < n and row[close + len(ticks)] == "`":
                close = row.find(ticks, close + len(ticks) + 1)
            if close < 0:
                i = j
                continue
            i = close + len(ticks)
            continue
        if ch == "|":
            cell = row[1:i]
            break
        i += 1
    if cell is None:
        return None, False
    # Complete row: ends with an unescaped '|'.
    last = len(row) - 1
    backslashes = 0
    while last - 1 - backslashes >= 0 and row[last - 1 - backslashes] == "\\":
        backslashes += 1
    complete = row.endswith("|") and backslashes % 2 == 0
    return cell.strip(), complete


def _registry_detail(root):
    """Return (codes, problems) where problems is a list of (line, message)."""
    path = Path(root) / "spec" / "diagnostics.md"
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        return set(), [(1, "%s could not be read" % REGISTRY_REL)]
    lines = list(_markdown_lines(text))
    problems = []
    codes, first_seen = set(), {}
    tables = 0
    idx = 0
    while idx < len(lines):
        lineno, line = lines[idx]
        idx += 1
        if not TABLE_LINE_RE.match(line):
            continue
        cell, _ = _first_cell(line)
        if cell != "ID":
            continue
        tables += 1
        if tables > 1:
            problems.append((lineno, "more than one ID table in %s" % REGISTRY_REL))
        header_line = lineno
        if idx >= len(lines) or not DELIM_RE.match(lines[idx][1].strip()):
            problems.append((header_line, "ID table header lacks a delimiter row"))
            continue
        idx += 1
        rows = 0
        while idx < len(lines) and TABLE_LINE_RE.match(lines[idx][1]):
            lineno, line = lines[idx]
            idx += 1
            rows += 1
            cell, complete = _first_cell(line)
            if cell is None or not complete:
                problems.append((lineno, "incomplete ID table row"))
                continue
            m = CODE_CELL_RE.match(cell)
            if not m or not CODE_NAME_RE.match(m.group(1)):
                problems.append((lineno, "malformed diagnostic ID cell %r; expected "
                                 "`E_NAME`" % cell))
                continue
            code = m.group(1)
            if code in first_seen:
                problems.append((lineno, "duplicate diagnostic ID %r (first at line %d)"
                                 % (code, first_seen[code])))
                continue
            first_seen[code] = lineno
            codes.add(code)
        if rows == 0:
            problems.append((header_line, "ID table in %s is empty" % REGISTRY_REL))
    if tables == 0:
        problems.append((1, "no ID table found in %s" % REGISTRY_REL))
    elif not codes and not problems:
        problems.append((1, "ID table in %s is empty" % REGISTRY_REL))
    if problems:
        return set(), problems
    return codes, []


def load_registry(root):
    """Return (codes, error) from the ID table of spec/diagnostics.md.

    Fails closed: any problem yields an empty set and an error string.
    """
    codes, problems = _registry_detail(root)
    if problems:
        line, msg = problems[0]
        return set(), "%s:%d: %s" % (REGISTRY_REL, line, msg)
    return codes, None


# ---------------------------------------------------------------- markers

def _split_args(text):
    """Split on commas outside double quotes; None on an unterminated quote."""
    parts, buf, quoted, escape = [], [], False, False
    for ch in text:
        if escape:
            buf.append(ch)
            escape = False
        elif quoted and ch == "\\":
            buf.append(ch)
            escape = True
        elif ch == '"':
            buf.append(ch)
            quoted = not quoted
        elif ch == "," and not quoted:
            parts.append("".join(buf))
            buf = []
        else:
            buf.append(ch)
    if quoted:
        return None
    parts.append("".join(buf))
    return parts


ARG_RE = re.compile(r'^\s*(?:([A-Za-z_]\w*)\s*[:=]\s*)?("(?:[^"\\]|\\.)*"|[^"]*?)\s*$')


def _parse_value(raw):
    if raw.startswith('"'):
        return re.sub(r"\\(.)", r"\1", raw[1:-1]).strip()
    return raw.strip()


def parse_marker(body):
    """Parse text after 'doc:'. Return (mode, fields) or raise ValueError."""
    body = body.strip()
    m = re.match(r"^requires\b\s*(.*)$", body)
    if m:
        value = m.group(1).strip()
        if value not in REQUIRES_VALUES:
            raise ValueError(
                "unsupported requirement %r; expected 'requires %s'"
                % (value, REQUIRES_VALUES[0]))
        return "requires", {"requires": value}
    m = re.match(r"^(\w+)\s*\((.*)\)\s*$", body)
    if not m or m.group(1) not in MARKER_FIELDS:
        raise ValueError(
            "expected fragment(reason, reviewer), "
            "roadmap(task, reason, reviewer) or requires borrowck-2")
    mode, names = m.group(1), MARKER_FIELDS[m.group(1)]
    signature = "%s(%s)" % (mode, ", ".join(names))
    parts = _split_args(m.group(2))
    if parts is None:
        raise ValueError("unterminated quote in %s" % signature)
    parsed = []
    for part in parts:
        am = ARG_RE.match(part)
        if not am:
            raise ValueError("malformed argument %r in %s" % (part.strip(), signature))
        parsed.append((am.group(1), _parse_value(am.group(2))))
    keyed = [key for key, _ in parsed if key is not None]
    fields = {}
    if not keyed:
        if len(parsed) != len(names):
            raise ValueError("%s takes %d fields" % (signature, len(names)))
        fields = dict(zip(names, (value for _, value in parsed)))
    elif len(keyed) == len(parsed):
        for key, value in parsed:
            if key not in names:
                raise ValueError("unknown field %r in %s" % (key, signature))
            if key in fields:
                raise ValueError("duplicate field %r in %s" % (key, signature))
            fields[key] = value
        missing = [n for n in names if n not in fields]
        if missing:
            raise ValueError("missing field(s) %s in %s" % (", ".join(missing), signature))
    else:
        raise ValueError("do not mix positional and named fields in %s" % signature)
    empty = [n for n in names if not fields[n]]
    if empty:
        raise ValueError("empty field(s) %s in %s" % (", ".join(empty), signature))
    return mode, {n: fields[n] for n in names}


def _segments(comment):
    """Yield (index, start_offset, text) for '//'-separated comment parts."""
    offset = 0
    for index, seg in enumerate(comment.split("//")):
        yield index, offset, seg
        offset += len(seg) + 2


def _describe(mode, fields):
    if mode == "normal":
        return "normal"
    if mode == "requires":
        return "requires %s" % fields["requires"]
    return "%s: %s" % (mode, "; ".join("%s=%s" % kv for kv in fields.items()))


# ---------------------------------------------------------------- checking

def _detect_features(pairs, start):
    """Return {task: first absolute line} for roadmap features in real code."""
    codes = [code for code, _comment in pairs]
    text = "\n".join(codes)
    line_starts, pos = [], 0
    for code in codes:
        line_starts.append(pos)
        pos += len(code) + 1
    found = {}
    for task, patterns in FEATURE_PATTERNS.items():
        first = None
        for p in patterns:
            m = p.search(text)
            if m and (first is None or m.start() < first):
                first = m.start()
        if first is not None:
            found[task] = start + bisect_right(line_starts, first) - 1
    return found


def _check_snippet(snippet, registry, registry_error, issues):
    path, start = snippet.path, snippet.line
    pairs = code_lines(list(snippet.lines))
    first_nonblank = next(
        (i for i, raw in enumerate(snippet.lines) if raw.strip()), None)

    mode, fields, marker_line = "normal", {}, None
    seen_marker = False
    expectations = []

    for i, (code, comment) in enumerate(pairs):
        lineno = start + i
        has_code = bool(code.strip())

        # Block markers.
        for index, offset, seg in _segments(comment):
            if not DOC_RE.match(seg):
                continue
            if seen_marker:
                issues.append(_issue("invalid-marker", path, lineno,
                                     "duplicate doc marker; only one per block"))
                continue
            seen_marker = True
            if index > 0:
                issues.append(_issue("invalid-marker", path, lineno,
                                     "doc marker must start its own // comment"))
                continue
            if not has_code and i != first_nonblank:
                issues.append(_issue("invalid-marker", path, lineno,
                                     "doc marker must be on the first nonblank line "
                                     "or appended to code"))
                continue
            body = comment[offset:].split(":", 1)[1]
            try:
                mode, fields = parse_marker(body)
                marker_line = lineno
            except ValueError as exc:
                issues.append(_issue("invalid-marker", path, lineno, str(exc)))

        # Error expectations.
        attempts = [seg for _, _, seg in _segments(comment) if EXPECT_START_RE.match(seg)]
        valid_here = False
        for n, seg in enumerate(attempts):
            m = EXPECT_RE.match(seg)
            if not m:
                msg = "malformed expectation; use '// expect-error: E_NAME'"
            elif not has_code:
                msg = "expect-error must follow actual code on the same line"
            elif n > 0:
                msg = "only one expect-error per line"
            elif not CODE_NAME_RE.match(m.group(1)):
                msg = "ill-formed diagnostic code %r" % m.group(1)
            elif m.group(1) not in registry:
                msg = "unregistered diagnostic code %r" % m.group(1)
                if registry_error:
                    msg += " (%s)" % registry_error
            else:
                expectations.append({"line": lineno, "code": m.group(1)})
                valid_here = True
                continue
            issues.append(_issue("invalid-expectation", path, lineno, msg))
        if ERROR_SIGN in comment and not attempts and not valid_here:
            hint = ("convert the commented-out code to real code and add "
                    "'// expect-error: E_NAME'" if not has_code
                    else "add '// expect-error: E_NAME'")
            issues.append(_issue("missing-expectation", path, lineno,
                                 "%s error sign without expectation; %s"
                                 % (ERROR_SIGN, hint)))

    # Roadmap evidence.
    features = _detect_features(pairs, start)
    covered = False
    if mode == "roadmap":
        task = fields["task"]
        if task not in SUPPORTED_TASKS:
            issues.append(_issue("roadmap-evidence", path, marker_line,
                                 "unsupported roadmap task %r; supported: %s"
                                 % (task, ", ".join(SUPPORTED_TASKS))))
        elif task not in features:
            issues.append(_issue("roadmap-evidence", path, marker_line,
                                 "roadmap task %r has no matching feature in code"
                                 % task))
        else:
            # One primary task with real evidence marks the whole block; a
            # second marker is impossible, so other features are covered.
            covered = True
    if not covered:
        for other in sorted(features):
            issues.append(_issue("roadmap-required", path, features[other],
                                 "roadmap feature %r needs "
                                 "'// doc: roadmap(task: \"%s\", ...)'"
                                 % (other, other)))

    item = {
        "path": path,
        "line": start,
        "kind": snippet.kind,
        "mode": mode,
        "detail": _describe(mode, fields),
        "fields": dict(fields),
        "expectations": expectations,
    }
    return item


def check(root, snippets):
    """Check snippets; return (stats, issues)."""
    registry, problems = _registry_detail(root)
    registry_error = None
    issues, items = [], []
    if problems:
        registry = set()
        registry_error = "%s:%d: %s" % (REGISTRY_REL, problems[0][0], problems[0][1])
        for line, msg in problems:
            issues.append(_issue("invalid-diagnostics", REGISTRY_REL, line, msg))
    for snippet in sorted(snippets, key=lambda s: (s.path, s.line, s.kind)):
        items.append(_check_snippet(snippet, registry, registry_error, issues))

    blocks = [it for it in items if it["kind"] == "block"]
    fragments = [it for it in blocks if it["mode"] == "fragment"]
    total, count = len(blocks), len(fragments)
    if 5 * count > total:
        over = fragments[total // 5]
        issues.append(_issue(
            "fragment-limit", over["path"], over["line"],
            "%d of %d Markdown Salus blocks are fragments (limit 20%%)"
            % (count, total)))

    stats = {
        "markdown_blocks": total,
        "example_files": sum(1 for it in items if it["kind"] == "file"),
        "fragment_blocks": count,
        "expectations": sum(len(it["expectations"]) for it in items),
        "items": items,
    }
    issues.sort(key=lambda d: (d["path"], d["line"], d["code"], d["message"]))
    return stats, issues
