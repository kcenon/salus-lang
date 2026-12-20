#!/usr/bin/env python3
"""Enforce the zero-Python compiler/runtime boundary and test_cli.py line-count ratchet (#420)."""

from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

CORE_DIRS = ("compiler", "runtime", "stdlib")
C_FAMILY_EXTS = frozenset({".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".sal"})
TEST_CLI_REL = Path("tests/prototype/test_cli.py")
TEST_CLI_MAX_LINES = 24843
FORBIDDEN_PYTHON_RE = re.compile(r"\b(?:python3?(?:\.\d+)?|Py_Initialize|libpython)\b", re.IGNORECASE)


def _should_skip_dir(name: str) -> bool:
    return name.startswith(".") or name == "__pycache__" or name == "build" or name.startswith("build-")


def _strip_c_comments_preserve_lines(text: str) -> str:
    out: list[str] = []
    n = len(text)
    i = 0
    in_str = False
    in_char = False
    in_line = False
    in_block = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_line:
            if ch == "\n":
                in_line = False
                out.append("\n")
            i += 1
        elif in_block:
            if ch == "*" and nxt == "/":
                in_block = False
                i += 2
            else:
                if ch == "\n":
                    out.append("\n")
                i += 1
        elif in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
            elif ch == '"':
                in_str = False
                i += 1
            else:
                i += 1
        elif in_char:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
            elif ch == "'":
                in_char = False
                i += 1
            else:
                i += 1
        else:
            if ch == "/" and nxt == "/":
                in_line = True
                i += 2
            elif ch == "/" and nxt == "*":
                in_block = True
                i += 2
            elif ch == '"':
                in_str = True
                out.append(ch)
                i += 1
            elif ch == "'":
                in_char = True
                out.append(ch)
                i += 1
            else:
                out.append(ch)
                i += 1
    return "".join(out)


def _strip_hash_comment(line: str) -> str:
    in_single = False
    in_double = False
    i = 0
    while i < len(line):
        ch = line[i]
        if ch == "\\" and (in_single or in_double):
            i += 2
            continue
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single:
            in_double = not in_double
        elif ch == "#" and not in_single and not in_double:
            return line[:i]
        i += 1
    return line


def _scan_lines(lines: list[str], rel_path: str) -> list[str]:
    violations: list[str] = []
    for lineno, line in enumerate(lines, start=1):
        match = FORBIDDEN_PYTHON_RE.search(line)
        if match:
            violations.append(
                f"{rel_path}:{lineno}: forbidden Python reference '{match.group(0)}' in compiler/runtime/stdlib boundary"
            )
    return violations


def _scan_makefile(text: str, rel_path: str) -> list[str]:
    violations: list[str] = []
    in_test_target = False
    for lineno, raw in enumerate(text.splitlines(), start=1):
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if raw.startswith("\t"):
            if in_test_target:
                continue
            cleaned = _strip_hash_comment(raw)
            match = FORBIDDEN_PYTHON_RE.search(cleaned)
            if match:
                violations.append(
                    f"{rel_path}:{lineno}: forbidden Python reference '{match.group(0)}' in compiler/runtime/stdlib boundary"
                )
            continue

        cleaned = _strip_hash_comment(raw)
        if ":" in cleaned:
            lhs = cleaned.split(":", 1)[0]
            if "=" not in lhs and lhs.strip():
                in_test_target = "test" in lhs.strip().split()
            else:
                in_test_target = False
        else:
            in_test_target = False

        match = FORBIDDEN_PYTHON_RE.search(cleaned)
        if match:
            violations.append(
                f"{rel_path}:{lineno}: forbidden Python reference '{match.group(0)}' in compiler/runtime/stdlib boundary"
            )
    return violations


def audit_zero_python_boundary(root: Path) -> tuple[int, list[str]]:
    files_checked = 0
    violations: list[str] = []

    for core in CORE_DIRS:
        base = root / core
        if not base.is_dir():
            violations.append(f"{core}: required compiler/runtime/stdlib directory not found")
            continue
        for top, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(d for d in dirnames if not _should_skip_dir(d))
            for name in sorted(filenames):
                if name.startswith("."):
                    continue
                path = Path(top) / name
                rel_path = path.relative_to(root).as_posix()
                suffix = path.suffix.lower()
                if suffix == ".py":
                    files_checked += 1
                    violations.append(f"{rel_path}:1: forbidden Python source file in compiler/runtime/stdlib boundary")
                    continue
                if suffix in C_FAMILY_EXTS:
                    files_checked += 1
                    cleaned = _strip_c_comments_preserve_lines(path.read_text(encoding="utf-8", errors="replace"))
                    violations.extend(_scan_lines(cleaned.splitlines(), rel_path))
                elif name == "CMakeLists.txt" or suffix == ".cmake":
                    files_checked += 1
                    lines = [_strip_hash_comment(line) for line in path.read_text(encoding="utf-8", errors="replace").splitlines()]
                    violations.extend(_scan_lines(lines, rel_path))
                elif name == "Makefile":
                    files_checked += 1
                    violations.extend(_scan_makefile(path.read_text(encoding="utf-8", errors="replace"), rel_path))

    return files_checked, violations


def audit_test_cli_ratchet(root: Path, max_lines: int = TEST_CLI_MAX_LINES) -> tuple[int, list[str]]:
    target = root / TEST_CLI_REL
    if not target.is_file():
        return -1, [f"{TEST_CLI_REL}: file not found"]
    count = len(target.read_text(encoding="utf-8").splitlines())
    errors: list[str] = []
    if count > max_lines:
        errors.append(
            f"{TEST_CLI_REL}: {count} lines exceeds ratchet baseline {max_lines} (#420); "
            "write new language/diagnostic/stdlib tests as declarative .sal fixtures in "
            "tests/ui/declarative/ or tests/run/declarative/"
        )
    elif count < max_lines:
        errors.append(
            f"{TEST_CLI_REL}: {count} lines is below ratchet baseline {max_lines} (#529); "
            f"lower TEST_CLI_MAX_LINES in tools/check_boundary.py to {count}"
        )
    return count, errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--root",
        type=Path,
        default=Path(__file__).resolve().parents[1],
        help="Repository root directory",
    )
    parser.add_argument(
        "--max-test-cli-lines",
        type=int,
        default=TEST_CLI_MAX_LINES,
        help="Maximum allowed line count for tests/prototype/test_cli.py",
    )
    args = parser.parse_args(argv)
    root = args.root.resolve()

    if any(not (root / d).is_dir() for d in CORE_DIRS) or not (root / TEST_CLI_REL).is_file():
        for d in CORE_DIRS:
            if not (root / d).is_dir():
                print(f"error: required directory not found: {root / d}", file=sys.stderr)
        if not (root / TEST_CLI_REL).is_file():
            print(f"error: required file not found: {root / TEST_CLI_REL}", file=sys.stderr)
        return 2

    files_checked, boundary_violations = audit_zero_python_boundary(root)
    cli_lines, ratchet_errors = audit_test_cli_ratchet(root, args.max_test_cli_lines)
    all_errors = boundary_violations + ratchet_errors

    if all_errors:
        for err in all_errors:
            print(err, file=sys.stderr)
        print(f"FAIL: {len(all_errors)} boundary guardrail violation(s) found.", file=sys.stderr)
        return 1

    print(
        f"OK: audited {files_checked} compiler/runtime/stdlib file(s) (0 Python invocations); "
        f"{TEST_CLI_REL.as_posix()} is {cli_lines}/{args.max_test_cli_lines} lines."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
