"""Salus 코드 조각의 문서 표식과 오류 기대값을 검사한다.

블록 표식(코드 조각마다 하나, 실제 ``//`` 줄 주석으로서 첫 번째 비어 있지 않은
줄에 두거나 실제 코드 뒤에 덧붙인다):

    // doc: fragment(reason: "...", reviewer: "...")
    // doc: roadmap(task: "...", reason: "...", reviewer: "...")
    // doc: requires borrowck-2

필드는 키워드(``key: value`` 또는 ``key = value``)로 주거나
표시된 순서대로 위치로 줄 수 있다. 값은 그대로 쓰거나 큰따옴표로 감쌀 수 있다.

줄 기대값은 같은 물리적 줄의 실제 코드에 붙는다:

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

# 코드 증거 감지기가 있는 로드맵 §8.13의 정확한 작업 이름이다.
TASK_IMPORT_CPP = "import cpp"
TASK_CLASS_C = "Class C 제품 적용"
TASK_RENDER_3D = "3D 렌더링"

# 감지기는 코드 조각 전체를 줄바꿈으로 이어 붙인 마스킹된 코드에서 실행되므로
# (문자열, 문자, 주석은 공백 처리됨) ``\s``는 줄바꿈과 공백 처리된 주석에도 걸친다.
# 보고되는 줄은 일치가 시작되는 줄이다.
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
        # 타입 사용 위치에서만 표시된다: `: T`, `-> T`, `as T`.
        re.compile(r"(?<!:):(?!:)\s*" + _DISPLAYED_TYPE),
        re.compile(r"->\s*" + _DISPLAYED_TYPE),
        re.compile(r"(?<![\w.])as\s+" + _DISPLAYED_TYPE),
    ],
}
SUPPORTED_TASKS = tuple(FEATURE_PATTERNS)

DOC_RE = re.compile(r"^\s*doc\s*:")
# 기대값 시도는 지시어로 시작하는 // 구간이다.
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
    """펜스 밖의 줄에 대해 HTML 주석을 제거한 (lineno, text)를 산출한다."""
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
    """'|'로 시작하는 행에 대해 (first_cell, complete)를 반환하거나, (None, False)를 반환한다."""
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
    # 완전한 행은 이스케이프되지 않은 '|'로 끝난다.
    last = len(row) - 1
    backslashes = 0
    while last - 1 - backslashes >= 0 and row[last - 1 - backslashes] == "\\":
        backslashes += 1
    complete = row.endswith("|") and backslashes % 2 == 0
    return cell.strip(), complete


def _registry_detail(root):
    """(codes, problems)를 반환한다. problems는 (line, message)의 목록이다."""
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
    """spec/diagnostics.md의 ID 표에서 (codes, error)를 반환한다.

    닫힌 상태로 실패한다: 문제가 하나라도 있으면 빈 집합과 오류 문자열을 낸다.
    """
    codes, problems = _registry_detail(root)
    if problems:
        line, msg = problems[0]
        return set(), "%s:%d: %s" % (REGISTRY_REL, line, msg)
    return codes, None


# ---------------------------------------------------------------- 표식

def _split_args(text):
    """큰따옴표 밖의 쉼표에서 분할한다. 따옴표가 닫히지 않으면 None이다."""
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


# 예제 표지의 종류와 인수를 읽어 설계 단계·사유·검토자를 구분한다. 임의 주석은 단계 표지로 인정하지 않는다.
def parse_marker(body):
    """'doc:' 뒤의 텍스트를 파싱한다. (mode, fields)를 반환하거나 ValueError를 발생시킨다."""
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
    """'//'로 구분된 주석 부분마다 (index, start_offset, text)를 산출한다."""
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


# ---------------------------------------------------------------- 검사

def _detect_features(pairs, start):
    """실제 코드에 있는 로드맵 기능에 대해 {task: 첫 절대 줄}을 반환한다."""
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


# 코드가 사용하는 기능과 표지, 오류 예상 줄을 맞춘다. 로드맵 표시가 있어도 잘못된 진단 ID를 통과시키지 않는다.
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

        # 블록 표식.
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

        # 오류 기대값.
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

    # 로드맵 증거.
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
            # 실제 증거가 있는 주 작업 하나가 블록 전체를 표시한다.
            # 두 번째 표식은 불가능하므로 다른 기능도 포함된 것으로 본다.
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
    """코드 조각을 검사하고 (stats, issues)를 반환한다."""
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
