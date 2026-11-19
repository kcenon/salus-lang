"""Read the P0 hazard matrix and resolve its claim, case and fixture references."""

import re
from pathlib import Path, PureWindowsPath

import claims

HAZARDS = "spec/p0-hazards.md"
HEADER = ["ID", "기능", "오용·오해", "가능한 위해", "통제", "검증 ID"]
HEADER_TEXT = "| " + " | ".join(HEADER) + " |"
KEYS = ("id", "feature", "misuse", "harm", "control")
ID_RE = re.compile(r"^HZ-P0-[0-9]{2,}$")
REFS_RE = re.compile(r"^`[^`]+`(?:\s*,\s*`[^`]+`)*$")
FIXTURE_DIRS = ("tests/run", "tests/ui")


class MatrixError(ValueError):
    """A matrix problem with its repository path and optional source line."""

    def __init__(self, path, line, reason):
        where = path if line is None else f"{path}:{line}"
        super().__init__(f"{where}: {reason}")


def _read(path, rel):
    """Return the UTF-8 text of path, or raise MatrixError located at rel."""
    try:
        data = path.read_bytes()
    except FileNotFoundError:
        raise MatrixError(rel, None, "file not found") from None
    except OSError as exc:
        raise MatrixError(rel, None, "cannot read file: %s" % (exc.strerror or exc)) from None
    try:
        return data.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        raise MatrixError(rel, data.count(b"\n", 0, exc.start) + 1, "not valid UTF-8") from None


def _registered(root):
    text = _read(root / claims.REGISTRY, claims.REGISTRY)
    rows, issues = claims.parse_registry(text)
    if issues:
        first = min(issues, key=lambda i: i["line"])
        raise MatrixError(first["path"], first["line"], "claim registry: " + first["message"])
    ids = set()
    for row in rows:
        if row["id"] in ids:
            raise MatrixError(claims.REGISTRY, row["line"], f"duplicate claim ID {row['id']}")
        ids.add(row["id"])
    return ids


def _cells(line):
    return claims.split_row(line) if line.lstrip().startswith("|") else []


def _fixture_problem(root, ref):
    """Return why ref is not a non-blank .sal file under tests/run|ui, or None."""
    win = PureWindowsPath(ref)
    if win.drive or win.root:
        return "absolute paths are not allowed"
    parts = re.split(r"[\\/]", ref)
    if ".." in parts:
        return "'..' is not allowed"
    top = "/".join(parts[:2])
    if ("\\" in ref or "" in parts or "." in parts or len(parts) < 3
            or top not in FIXTURE_DIRS or not ref.endswith(".sal") or parts[-1] == ".sal"):
        return ("expected a declared CL-NN, case:<id>, or a relative "
                "tests/run/.../*.sal or tests/ui/.../*.sal path")
    try:
        base, path = (root / top).resolve(), (root / ref).resolve()
        inside = base.is_relative_to(root.resolve()) and path.is_relative_to(base)
        regular = inside and path.is_file()
    except (OSError, RuntimeError) as exc:
        return "cannot resolve path: %s" % exc
    if not inside:
        return "resolves outside %s/ of the checkout (symlink?)" % top
    if not regular:
        return "not found or not a regular file"
    try:
        text = _read(path, ref)
    except MatrixError as exc:
        return str(exc)
    return None if text.strip() else "file is blank"


def _refs(cell, root, registered, cases):
    """Split a verification cell into claims/cases/fixtures; raise ValueError(reason)."""
    if not REFS_RE.match(cell):
        raise ValueError("verification cell must list backtick-quoted references "
                         "separated by commas, e.g. `CL-03`, `case:unit`; found %r" % cell)
    out, seen = {"claims": [], "cases": [], "fixtures": []}, set()
    for ref in re.findall(r"`([^`]+)`", cell):
        if ref in seen:
            raise ValueError("duplicate reference `%s`" % ref)
        seen.add(ref)
        if claims.ID_RE.match(ref):
            if ref not in registered:
                raise ValueError("`%s` is not declared in %s" % (ref, claims.REGISTRY))
            out["claims"].append(ref)
        elif claims.CLAIMISH_RE.match(ref) or ref.upper().startswith("CL-"):
            raise ValueError("malformed claim ID `%s` (expected CL-NN)" % ref)
        elif ref.startswith("case:"):
            if ref[5:] not in cases:
                raise ValueError(f"unknown case `{ref}` in tools/verify.py")
            out["cases"].append(ref[5:])
        else:
            problem = _fixture_problem(root, ref)
            if problem:
                raise ValueError("`%s`: %s" % (ref, problem))
            out["fixtures"].append(ref)
    if not out["claims"] and not out["fixtures"]:
        raise ValueError("needs a declared claim or a tests/run|ui fixture; "
                         "cases alone are not the design link (roadmap 8.6)")
    return out


def _row(no, line, seen, root, registered, cases):
    cells = claims.split_row(line)
    if len(cells) != len(HEADER):
        raise MatrixError(HAZARDS, no, "row must have %d columns, found %d"
                          % (len(HEADER), len(cells)))
    empty = [HEADER[i] for i, c in enumerate(cells) if not c]
    if empty:
        raise MatrixError(HAZARDS, no, "empty column(s): %s" % ", ".join(empty))
    hid = cells[0]
    if not ID_RE.match(hid):
        raise MatrixError(HAZARDS, no, "malformed hazard ID %r (expected HZ-P0-NN)" % hid)
    if hid in seen:
        raise MatrixError(HAZARDS, no, "duplicate hazard ID %s (first at line %d)"
                          % (hid, seen[hid]))
    seen[hid] = no
    try:
        refs = _refs(cells[-1], root, registered, cases)
    except ValueError as exc:
        raise MatrixError(HAZARDS, no, "%s: %s" % (hid, exc)) from None
    row = dict(zip(KEYS, cells))
    row.update(refs)
    return row


def load(root, case_ids):
    """Return matrix rows in file order as JSON-ready dicts, or raise MatrixError."""
    root = Path(root)
    lines = list(claims._active_lines(_read(root / HAZARDS, HAZARDS)))
    registered = _registered(root)
    cases = set(case_ids)

    heads = [i for i, (_, line) in enumerate(lines) if _cells(line) == HEADER]
    if not heads:
        near = next((no for no, line in lines if _cells(line)[:1] == ["ID"]), None)
        raise MatrixError(HAZARDS, near, "expected one table with header %s" % HEADER_TEXT)
    if len(heads) > 1:
        raise MatrixError(HAZARDS, lines[heads[1]][0], "duplicate matrix header "
                          "(first at line %d)" % lines[heads[0]][0])
    h = heads[0]
    head_no = lines[h][0]
    delim = lines[h + 1] if h + 1 < len(lines) else (None, "")
    if (delim[0] != head_no + 1 or not claims._is_separator(delim[1])
            or len(claims.split_row(delim[1])) != len(HEADER)):
        raise MatrixError(HAZARDS, head_no + 1, "header must be followed by a "
                          "%d-column delimiter row" % len(HEADER))

    rows, seen, prev = [], {}, head_no + 1
    for no, line in lines[h + 2:]:
        if no != prev + 1 or not line.lstrip().startswith("|"):
            break
        prev = no
        rows.append(_row(no, line, seen, root, registered, cases))
    for no, line in lines:
        if not head_no <= no <= prev and re.match(r"^\s*\|?\s*HZ-P0-[^|]*\|", line, re.IGNORECASE):
            raise MatrixError(HAZARDS, no, "hazard row outside the matrix table")
    if not rows:
        raise MatrixError(HAZARDS, head_no, "hazard matrix has no rows")
    return rows
