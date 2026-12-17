#!/usr/bin/env python3
"""Korean documentation and SVG terminology consistency checker.

Reads rules and target scope from ``spec/korean-terminology.json`` and reports
awkward literal translations in active ``.ko.md`` documents and ``.ko.svg``
architecture diagrams, as well as ID synchronization drift against the guide doc.
"""

from __future__ import annotations

import argparse
import html
import json
import os
import re
import sys
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
DEFAULT_ROOT = HERE.parents[1]
GLOSSARY_REL = "spec/korean-terminology.json"

VALID_SEVERITIES = frozenset({"error", "advisory"})
VALID_POLICIES = frozenset({"keep-english", "contextual-korean", "english-first-with-korean"})
RULE_ID_RE = re.compile(r"^KT-\d+$")
GUIDE_TAG_RE = re.compile(r"`(KT-\d+)`")

FENCE_RE = re.compile(r"^\s{0,3}(`{3,}|~{3,})")
INLINE_CODE_RE = re.compile(r"``.*?``|`[^`]*`")
MD_LINK_RE = re.compile(r"(!?\[[^\]]*\])\([^)]*\)")
SVG_TAG_RE = re.compile(r"<[^>]+>")
ALLOW_RE = re.compile(
    r"<!--\s*terminology-allow:\s*([A-Za-z0-9_,\s-]+?)(?:\s*\([^)]*\))?\s*-->",
    re.IGNORECASE,
)


def _issue(code: str, path: str, line: int, message: str, rule: str | None = None) -> dict[str, Any]:
    item: dict[str, Any] = {"code": code, "path": path, "line": line, "message": message}
    if rule is not None:
        item["rule"] = rule
    return item


def _allow_ids_in_line(line: str) -> set[str]:
    allowed: set[str] = set()
    for match in ALLOW_RE.finditer(line):
        for token in re.split(r"[\s,]+", match.group(1).strip()):
            if token:
                allowed.add(token.upper())
    return allowed


def _strip_xml_comments(text: str, in_comment: bool) -> tuple[str, bool]:
    """Strip single- and multi-line ``<!-- ... -->`` XML/HTML comments."""
    out: list[str] = []
    pos = 0
    while pos < len(text):
        if in_comment:
            end = text.find("-->", pos)
            if end == -1:
                return "".join(out), True
            in_comment = False
            pos = end + 3
        else:
            start = text.find("<!--", pos)
            if start == -1:
                out.append(text[pos:])
                break
            out.append(text[pos:start])
            pos = start + 4
            in_comment = True
    return "".join(out), in_comment


def _clean_markdown_line(line: str, in_comment: bool) -> tuple[str, bool]:
    """Strip comments, inline code spans, and link destination URLs from Markdown."""
    if in_comment:
        without_comments, still_in_comment = _strip_xml_comments(line, True)
        if still_in_comment:
            return "", True
        without_code = INLINE_CODE_RE.sub(" ", without_comments)
        return MD_LINK_RE.sub(r"\1", without_code), False

    # Strip inline code before comment scanning so `<!--` inside code is ignored.
    without_code = INLINE_CODE_RE.sub(" ", line)
    without_comments, next_in_comment = _strip_xml_comments(without_code, False)
    return MD_LINK_RE.sub(r"\1", without_comments), next_in_comment


def _clean_svg_line(line: str, in_xml_comment: bool) -> tuple[str, bool]:
    """Strip XML comments/tags and unescape entities from an SVG line."""
    without_comments, next_in_comment = _strip_xml_comments(line, in_xml_comment)
    plain = SVG_TAG_RE.sub(" ", without_comments)
    return html.unescape(plain), next_in_comment


def _validate_scope(scope: Any) -> list[str]:
    errors: list[str] = []
    if not isinstance(scope, dict):
        return ["'scope' must be a JSON object"]
    for key in ("include_markdown_suffix", "include_svg_dir", "include_svg_suffix"):
        if not isinstance(scope.get(key), str) or not scope[key]:
            errors.append(f"'scope.{key}' must be a non-empty string")
    for key in ("skip_dirs", "exclude_files", "exclude_prefixes"):
        val = scope.get(key)
        if not isinstance(val, list) or not all(isinstance(item, str) for item in val):
            errors.append(f"'scope.{key}' must be a list of strings")
    return errors


def _validate_and_compile_terms(terms: Any) -> tuple[list[dict[str, Any]], list[str]]:
    errors: list[str] = []
    if not isinstance(terms, list) or not terms:
        return [], ["'terms' must be a non-empty list"]
    compiled: list[dict[str, Any]] = []
    seen_ids: set[str] = set()
    for idx, entry in enumerate(terms):
        if not isinstance(entry, dict):
            errors.append(f"terms[{idx}] must be an object")
            continue
        tid = entry.get("id")
        if not isinstance(tid, str) or not RULE_ID_RE.match(tid):
            errors.append(f"terms[{idx}].id must match KT-<digits>")
            continue
        if tid in seen_ids:
            errors.append(f"duplicate term id '{tid}'")
            continue
        seen_ids.add(tid)

        severity = entry.get("severity")
        if severity not in VALID_SEVERITIES:
            errors.append(f"{tid}: invalid severity {severity!r}")
            continue
        policy = entry.get("policy")
        if policy not in VALID_POLICIES:
            errors.append(f"{tid}: invalid policy {policy!r}")
            continue
        for req in ("en", "preferred"):
            val = entry.get(req)
            if not isinstance(val, str) or not val.strip():
                errors.append(f"{tid}: '{req}' must be a non-empty string")
        avoid = entry.get("avoid")
        if not isinstance(avoid, list) or not avoid or not all(isinstance(a, str) and a for a in avoid):
            errors.append(f"{tid}: 'avoid' must be a non-empty list of strings")
        patterns = entry.get("patterns")
        if not isinstance(patterns, list) or not all(isinstance(p, str) and p for p in patterns):
            errors.append(f"{tid}: 'patterns' must be a list of strings")
            continue
        if severity == "error" and not patterns:
            errors.append(f"{tid}: error rule must define at least one pattern")
            continue

        regexes: list[re.Pattern[str]] = []
        for pat in patterns:
            try:
                regexes.append(re.compile(pat))
            except re.error as exc:
                errors.append(f"{tid}: invalid regex {pat!r}: {exc}")
        compiled.append({**entry, "_regexes": regexes})
    return compiled, errors


def load_glossary(root: Path) -> tuple[dict[str, Any] | None, list[dict[str, Any]]]:
    """Load and validate ``spec/korean-terminology.json`` under ``root``."""
    glossary_path = root / GLOSSARY_REL
    if not glossary_path.is_file():
        return None, []
    try:
        data = json.loads(glossary_path.read_text(encoding="utf-8"))
    except ValueError as exc:
        return None, [_issue("invalid-terminology-glossary", GLOSSARY_REL, 1, f"invalid JSON: {exc}")]

    if not isinstance(data, dict) or data.get("version") != 1:
        return None, [_issue("invalid-terminology-glossary", GLOSSARY_REL, 1, "expected object with version == 1")]

    schema_errors = _validate_scope(data.get("scope"))
    compiled_terms, term_errors = _validate_and_compile_terms(data.get("terms"))
    all_errors = schema_errors + term_errors
    if all_errors:
        return None, [
            _issue("invalid-terminology-glossary", GLOSSARY_REL, 1, msg)
            for msg in all_errors
        ]

    loaded = {**data, "_compiled_terms": compiled_terms}
    return loaded, []


def _check_guide_sync(root: Path, glossary: dict[str, Any]) -> list[dict[str, Any]]:
    guide_rel = glossary.get("guide_doc")
    if not isinstance(guide_rel, str) or not guide_rel:
        return []
    guide_path = root / guide_rel
    if not guide_path.is_file():
        return []

    guide_text = guide_path.read_text(encoding="utf-8", errors="replace")
    guide_ids = set(GUIDE_TAG_RE.findall(guide_text))
    json_ids = {t["id"] for t in glossary["_compiled_terms"]}

    issues: list[dict[str, Any]] = []
    missing = sorted(json_ids - guide_ids)
    extra = sorted(guide_ids - json_ids)
    if missing:
        issues.append(
            _issue(
                "glossary-out-of-sync",
                guide_rel,
                1,
                f"rules present in {GLOSSARY_REL} missing from guide: {', '.join(missing)}",
            )
        )
    if extra:
        issues.append(
            _issue(
                "glossary-out-of-sync",
                guide_rel,
                1,
                f"rules cited in guide not defined in {GLOSSARY_REL}: {', '.join(extra)}",
            )
        )
    return issues


def _is_excluded(rel_posix: str, exclude_files: set[str], exclude_prefixes: tuple[str, ...]) -> bool:
    return rel_posix in exclude_files or rel_posix.startswith(exclude_prefixes)


def _discover_targets(root: Path, scope: dict[str, Any]) -> list[tuple[str, Path, bool]]:
    """Return sorted ``(rel_posix, path, is_svg)`` targets in active scope."""
    skip_dirs = set(scope["skip_dirs"])
    exclude_files = set(scope["exclude_files"])
    exclude_prefixes = tuple(scope["exclude_prefixes"])
    md_suffix: str = scope["include_markdown_suffix"]
    svg_dir: str = scope["include_svg_dir"]
    svg_suffix: str = scope["include_svg_suffix"]

    targets: dict[str, tuple[str, Path, bool]] = {}

    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = Path(dirpath).resolve().relative_to(root).as_posix()
        dirnames[:] = sorted(d for d in dirnames if d not in skip_dirs)
        for name in filenames:
            if not name.endswith(md_suffix):
                continue
            rel_posix = name if rel_dir == "." else f"{rel_dir}/{name}"
            if _is_excluded(rel_posix, exclude_files, exclude_prefixes):
                continue
            targets[rel_posix] = (rel_posix, Path(dirpath) / name, False)

    svg_base = root / svg_dir
    if svg_base.is_dir():
        for path in svg_base.rglob(f"*{svg_suffix}"):
            if not path.is_file():
                continue
            rel_parts = path.resolve().relative_to(root).parts
            if any(part in skip_dirs for part in rel_parts):
                continue
            rel_posix = "/".join(rel_parts)
            if _is_excluded(rel_posix, exclude_files, exclude_prefixes):
                continue
            targets[rel_posix] = (rel_posix, path, True)

    return [targets[k] for k in sorted(targets)]


def _scan_file(
    rel_posix: str,
    path: Path,
    is_svg: bool,
    terms: list[dict[str, Any]],
    guide_ref: str,
) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    text = path.read_text(encoding="utf-8", errors="replace")
    error_issues: list[dict[str, Any]] = []
    advisory_issues: list[dict[str, Any]] = []

    in_fence = False
    fence_char = ""
    fence_len = 0
    in_comment = False
    prev_allow: set[str] = set()

    for lineno, line in enumerate(text.splitlines(), 1):
        curr_allow = _allow_ids_in_line(line)

        if not is_svg:
            fm = FENCE_RE.match(line)
            if fm:
                marker = fm.group(1)
                if not in_fence:
                    in_fence = True
                    fence_char = marker[0]
                    fence_len = len(marker)
                    prev_allow = curr_allow
                    continue
                if marker[0] == fence_char and len(marker) >= fence_len:
                    in_fence = False
                    prev_allow = curr_allow
                    continue
            if in_fence:
                prev_allow = set()
                continue
            clean, in_comment = _clean_markdown_line(line, in_comment)
        else:
            clean, in_comment = _clean_svg_line(line, in_comment)

        if not clean.strip():
            prev_allow = curr_allow
            continue

        allowed = prev_allow | curr_allow
        for term in terms:
            tid: str = term["id"]
            if tid in allowed:
                continue
            matched_text: str | None = None
            for rx in term["_regexes"]:
                found = rx.search(clean)
                if found:
                    matched_text = found.group(0)
                    break
            if matched_text is None:
                continue

            msg = f"[{tid}] avoid literal term '{matched_text}'; use {term['preferred']} (see {guide_ref})"
            if term["severity"] == "error":
                error_issues.append(_issue("awkward-terminology", rel_posix, lineno, msg, rule=tid))
            else:
                advisory_issues.append(_issue("advisory-terminology", rel_posix, lineno, msg, rule=tid))

        prev_allow = curr_allow

    return error_issues, advisory_issues


def check(root: Path, include_advisory: bool = False) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    """Run Korean terminology check under ``root`` and return ``(stats, issues)``."""
    resolved = Path(root).resolve()
    glossary, glossary_issues = load_glossary(resolved)
    if glossary is None:
        stats = {
            "files": 0,
            "rules": 0,
            "advisory_rules": 0,
            "violations": len(glossary_issues),
            "advisory": 0,
        }
        return stats, glossary_issues

    terms: list[dict[str, Any]] = glossary["_compiled_terms"]
    guide_ref = str(glossary.get("guide_doc") or GLOSSARY_REL)
    sync_issues = _check_guide_sync(resolved, glossary)
    targets = _discover_targets(resolved, glossary["scope"])

    error_issues: list[dict[str, Any]] = []
    advisory_issues: list[dict[str, Any]] = []
    for rel_posix, path, is_svg in targets:
        file_errors, file_advisory = _scan_file(rel_posix, path, is_svg, terms, guide_ref)
        error_issues.extend(file_errors)
        advisory_issues.extend(file_advisory)

    error_rules = sum(1 for t in terms if t["severity"] == "error")
    advisory_rules = sum(1 for t in terms if t["severity"] == "advisory")
    stats = {
        "files": len(targets),
        "rules": error_rules,
        "advisory_rules": advisory_rules,
        "violations": len(error_issues),
        "advisory": len(advisory_issues),
    }

    combined = list(sync_issues) + error_issues
    if include_advisory:
        combined.extend(advisory_issues)
    combined.sort(key=lambda item: (item["path"], int(item["line"]), item["code"], item.get("rule", "")))
    return stats, combined


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Check Korean documentation and SVG terminology consistency.")
    parser.add_argument("--root", type=Path, default=DEFAULT_ROOT, help="repository root (default: this checkout)")
    parser.add_argument("--json", action="store_true", help="emit machine-readable JSON")
    parser.add_argument("--advisory", action="store_true", help="also print advisory terminology matches")
    parser.add_argument("--strict-advisory", action="store_true", help="exit 1 when advisory findings are present")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    if not root.is_dir():
        print(f"terminology.py: root is not a directory: {root}", file=sys.stderr)
        return 2

    include_advisory = bool(args.advisory or args.strict_advisory)
    try:
        stats, issues = check(root, include_advisory=include_advisory)
    except (OSError, UnicodeError) as exc:
        print(f"terminology.py: I/O error: {exc}", file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({"terminology": stats, "errors": issues}, indent=2, sort_keys=True, ensure_ascii=False))
    else:
        for err in issues:
            print(f"{err['path']}:{err['line']}: {err['code']}: {err['message']}")
        summary = ", ".join(f"{k}={stats[k]}" for k in sorted(stats))
        print(f"terminology: {summary}")
        blocking_count = sum(
            1 for err in issues if args.strict_advisory or err["code"] != "advisory-terminology"
        )
        advisory_only = len(issues) - blocking_count
        if blocking_count:
            print(f"{blocking_count} finding(s)" + (f" (+{advisory_only} advisory)" if advisory_only else ""))
        elif advisory_only:
            print(f"OK: no blocking findings ({advisory_only} advisory)")
        else:
            print("OK: no findings")

    blocking = [err for err in issues if args.strict_advisory or err["code"] != "advisory-terminology"]
    return 1 if blocking else 0


if __name__ == "__main__":
    sys.exit(main())
