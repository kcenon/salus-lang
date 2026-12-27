#!/usr/bin/env python3
"""Enforce the zero-Python compiler/runtime boundary and test_cli.py line-count ratchet (#420)."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
import importlib.util
import os
import re
import sys
from pathlib import Path
from typing import Any

CORE_DIRS = ("compiler", "runtime", "stdlib")
C_FAMILY_EXTS = frozenset({".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".sal"})
TEST_CLI_REL = Path("tests/prototype/test_cli.py")
TEST_CLI_MAX_LINES = 2192
TCB_MAX_SOURCE_LINES: int = 2500
TCB_SOURCE_DIRS: tuple[str, ...] = ("compiler/prototype", "stdlib/salus")
TCB_SOURCE_EXTS: frozenset[str] = frozenset({".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"})
TCB_SOURCE_LINE_EXEMPTIONS: dict[str, str] = {
    "compiler/prototype/typeck/engine_interpreter.cpp": (
        "Frozen post-#590 AST comparison engine per ADR-017 (#611/#593 Keep-Frozen verdict)"
    ),
}
FORBIDDEN_PYTHON_RE = re.compile(r"\b(?:python3?(?:\.\d+)?|Py_Initialize|libpython)\b", re.IGNORECASE)
_SALUS_BIN_REF_RE = re.compile(
    r"""compiler/prototype/build/salus|["']compiler["']\s*/\s*["']prototype["']\s*/\s*["']build["']\s*/\s*["']salus["']"""
)
_SALUS_HELPER_REF_RE = re.compile(r"\b(?:compiler_examples|rehearse|make_corpus|replay)\b")

# Explicit repository-QA / offline-oracle allowlist for binary-free stages in CI_PROFILES["safety-pr"].
# Any new binary-free suite in safety-pr outside this allowlist (or stale allowlist entry) fails CI (#531).
SAFETY_PR_BINARY_FREE_ALLOWLIST: frozenset[str] = frozenset(
    {
        # Docs, specs, and claims QA (4)
        "doccheck",
        "doc-tests",
        "design-syntax",
        "claims-evidence",
        # Repo, packaging, and CI guardrails (5)
        "multiplatform-docker",
        "devcontainer-contract",
        "boundary-guardrails",
        "build-stamp-schema",
        "validate-ref",
        # Verification tooling unit tests with mocked subprocess/compiler (5)
        "suite-registry",
        "coverage-tool",
        "mutate-tool",
        "acceptance-tool",
        "quality-tool",
        # Offline corpus, dictionary, independent HU oracle, M2 compare, and static G1/G2 contracts (10)
        "m1-hl7-corpus",
        "m1-hl7-dictionary",
        "m1-fhir-corpus",
        "m1-dicom-dictionary",
        "m1-ucum-dictionary",
        "m1-hu-oracle",
        "m1-seed-catalog",
        "m2",
        "g2-audit",
        "g1-comparison",
    }
)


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


def audit_tcb_source_line_ceiling(
    root: Path,
    max_lines: int = TCB_MAX_SOURCE_LINES,
    exemptions: dict[str, str] | None = None,
) -> tuple[int, list[str]]:
    active_exemptions = TCB_SOURCE_LINE_EXEMPTIONS if exemptions is None else exemptions
    files_checked = 0
    errors: list[str] = []
    seen_exemptions: set[str] = set()

    for rel_dir in TCB_SOURCE_DIRS:
        base = root / rel_dir
        if not base.is_dir():
            continue
        for top, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(d for d in dirnames if not _should_skip_dir(d) and d != "third_party")
            for name in sorted(filenames):
                if name.startswith("."):
                    continue
                path = Path(top) / name
                if path.suffix.lower() not in TCB_SOURCE_EXTS:
                    continue
                files_checked += 1
                rel_posix = path.relative_to(root).as_posix()
                line_count = len(path.read_text(encoding="utf-8", errors="replace").splitlines())
                if rel_posix in active_exemptions:
                    seen_exemptions.add(rel_posix)
                    reason = active_exemptions[rel_posix]
                    if not reason.strip():
                        errors.append(f"{rel_posix}: TCB line-ceiling exemption requires a non-empty reason (#593)")
                    elif line_count <= max_lines:
                        errors.append(
                            f"{rel_posix}: {line_count} lines is within TCB ceiling {max_lines}; "
                            "remove stale entry from TCB_SOURCE_LINE_EXEMPTIONS (#593)"
                        )
                    continue
                if line_count > max_lines:
                    errors.append(
                        f"{rel_posix}: {line_count} lines exceeds TCB monolith ceiling {max_lines} (#593)"
                    )

    if (root / "compiler" / "prototype" / "typeck").is_dir():
        for exempt_path in sorted(set(active_exemptions) - seen_exemptions):
            errors.append(
                f"{exempt_path}: stale TCB_SOURCE_LINE_EXEMPTIONS entry does not exist (#593)"
            )

    return files_checked, errors


def _stage_exercises_product_binary(
    root: Path,
    kind: str,
    argv: Sequence[Any],
    bin_arg: Any,
) -> bool:
    if kind in ("build", "archive") or bin_arg is not None:
        return True
    if any("compiler/prototype/build/salus" in str(arg) for arg in argv):
        return True
    script_rel = next((str(arg) for arg in argv if isinstance(arg, str) and arg.endswith(".py")), None)
    if not script_rel or not script_rel.startswith("tests/") or script_rel.startswith("tests/verify/"):
        return False
    script_path = root / script_rel
    if not script_path.is_file():
        return False
    text = script_path.read_text(encoding="utf-8", errors="replace")
    return ("subprocess." in text and bool(_SALUS_BIN_REF_RE.search(text))) or bool(
        _SALUS_HELPER_REF_RE.search(text)
    )


def audit_safety_pr_product_boundary(
    root: Path,
    allowlist: frozenset[str] = SAFETY_PR_BINARY_FREE_ALLOWLIST,
) -> tuple[int, list[str]]:
    verify_path = root / "tools" / "verify.py"
    if not verify_path.is_file():
        return 0, ["tools/verify.py: file not found"]

    mod_name = f"_salus_verify_boundary_{abs(hash(verify_path.resolve()))}"
    spec = importlib.util.spec_from_file_location(mod_name, verify_path)
    if spec is None or spec.loader is None:
        return 0, [f"{verify_path}: unable to load module spec"]
    verify_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(verify_mod)

    ci_profiles = getattr(verify_mod, "CI_PROFILES", {})
    safety_pr = ci_profiles.get("safety-pr", ())
    full_stages_fn = getattr(verify_mod, "full_stages", None)
    if not isinstance(safety_pr, (tuple, list)) or not callable(full_stages_fn):
        return 0, ["tools/verify.py: missing CI_PROFILES['safety-pr'] or full_stages"]

    stage_map: dict[str, tuple[str, str, Sequence[Any], Any]] = {}
    for entry in full_stages_fn(Path("compiler/prototype/build/salus")):
        stage_map[str(entry[0])] = entry

    violations: list[str] = []
    binary_free_stages: set[str] = set()
    safety_pr_set = set(str(sid) for sid in safety_pr)

    for sid_raw in safety_pr:
        sid = str(sid_raw)
        if sid not in stage_map:
            violations.append(f"tools/verify.py: safety-pr stage '{sid}' is missing from full_stages()")
            continue
        _id, kind, argv, bin_arg = stage_map[sid]
        if _stage_exercises_product_binary(root, kind, argv, bin_arg):
            continue
        binary_free_stages.add(sid)
        if sid not in allowlist:
            violations.append(
                f"tools/verify.py: binary-free suite '{sid}' in CI_PROFILES['safety-pr'] "
                "must exercise the compiled Salus binary or belong to SAFETY_PR_BINARY_FREE_ALLOWLIST (#531)"
            )

    for stale in sorted(allowlist - safety_pr_set):
        violations.append(
            f"tools/check_boundary.py: stale SAFETY_PR_BINARY_FREE_ALLOWLIST entry '{stale}' not in safety-pr"
        )
    for now_binary in sorted((allowlist & safety_pr_set) - binary_free_stages):
        violations.append(
            f"tools/check_boundary.py: '{now_binary}' exercises a product binary; "
            "remove it from SAFETY_PR_BINARY_FREE_ALLOWLIST"
        )

    return len(safety_pr), violations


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
    parser.add_argument(
        "--max-tcb-source-lines",
        type=int,
        default=TCB_MAX_SOURCE_LINES,
        help="Maximum allowed line count for non-exempted TCB C/C++ source files",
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
    tcb_checked, tcb_errors = audit_tcb_source_line_ceiling(root, args.max_tcb_source_lines)
    safety_pr_count = 0
    safety_pr_errors: list[str] = []
    if (root / "tools" / "verify.py").is_file():
        safety_pr_count, safety_pr_errors = audit_safety_pr_product_boundary(root)
    all_errors = boundary_violations + ratchet_errors + tcb_errors + safety_pr_errors

    if all_errors:
        for err in all_errors:
            print(err, file=sys.stderr)
        print(f"FAIL: {len(all_errors)} boundary guardrail violation(s) found.", file=sys.stderr)
        return 1

    print(
        f"OK: audited {files_checked} compiler/runtime/stdlib file(s) (0 Python invocations); "
        f"{TEST_CLI_REL.as_posix()} is {cli_lines}/{args.max_test_cli_lines} lines; "
        f"audited {tcb_checked} TCB source file(s) (<= {args.max_tcb_source_lines} lines); "
        f"audited {safety_pr_count} safety-pr stage(s)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
