#!/usr/bin/env python3
"""Check Salus design claims, example markers and optionally their design grammar.

Usage: check.py [--root ROOT] [--syntax] [--json] [--candidates]
Exit status: 0 clean, 1 findings, 2 usage or unrecoverable I/O error.
"""

import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import claims  # noqa: E402
import markers  # noqa: E402
import scan  # noqa: E402

DEFAULT_ROOT = HERE.parents[1]


def _sort_key(item: dict):
    return (str(item.get("path", "")), int(item.get("line", 0) or 0),
            str(item.get("code", "")), str(item.get("message", "")))


def _jsonable(value):
    """json default hook: sets become sorted lists; anything else is a bug."""
    if isinstance(value, (set, frozenset)):
        return sorted(value, key=str)
    raise TypeError(f"not JSON serializable: {type(value).__name__}")


def run(root: Path, syntax: bool = False) -> dict:
    lines, snippets, scan_issues = scan.scan(root)
    claim_stats, claim_issues = claims.check(root, lines)
    example_stats, example_issues = markers.check(root, snippets)
    errors = list(scan_issues) + list(claim_issues) + list(example_issues)
    result = {"claims": claim_stats, "examples": example_stats}
    if syntax:
        import design_examples
        result["syntax"], syntax_issues = design_examples.check(root, snippets)
        errors.extend(syntax_issues)
    result["errors"] = sorted(errors, key=_sort_key)
    return result


def _summarize(name: str, stats: dict) -> str:
    parts = []
    for key in sorted(stats, key=str):
        value = stats[key]
        if isinstance(value, (list, tuple, set, frozenset, dict)):
            value = len(value)
        parts.append(f"{key}={value}")
    return f"{name}: " + (", ".join(parts) if parts else "(no stats)")


def _candidates(result: dict) -> list:
    found = []
    for name in ("claims", "examples"):
        stats = result[name]
        for key in sorted(stats, key=str):
            value = stats[key]
            if "candidate" in str(key) and isinstance(value, (list, tuple)):
                found.extend(value)
    return found


def _format_candidate(item) -> str:
    """Format a candidate (issue-style dict or scan.Line) for reviewers.

    Prefers the original source line so inline code names stay visible."""
    if isinstance(item, dict):
        detail = item.get("original") or item.get("text") or item.get("message", "")
        return f"{item.get('path', '?')}:{item.get('line', 1)}: {detail}"
    if isinstance(item, scan.Line):
        return f"{item.path}:{item.line}: {item.original or item.text}"
    return str(item)


def print_text(result: dict, show_candidates: bool) -> None:
    for err in result["errors"]:
        location = f"{err['path']}:{err['line']}"
        if "column" in err:
            location += f":{err['column']}"
        print(f"{location}: {err['code']}: {err['message']}")
    if show_candidates:
        candidates = _candidates(result)
        print(f"candidates for manual review: {len(candidates)}")
        for item in candidates:
            print(f"  {_format_candidate(item)}")
    print(_summarize("claims", result["claims"]))
    print(_summarize("examples", result["examples"]))
    if "syntax" in result:
        stats = result["syntax"]
        print(f"design syntax: {stats['passed']}/{stats['checked']} passed ({stats['grammar']})")
    count = len(result["errors"])
    print(f"{count} finding(s)" if count else "OK: no findings")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=DEFAULT_ROOT,
                        help="repository root (default: this checkout)")
    parser.add_argument("--json", action="store_true",
                        help="emit machine-readable JSON")
    parser.add_argument("--syntax", action="store_true",
                        help="also parse every Salus example with spec/grammar.ebnf")
    parser.add_argument("--candidates", action="store_true",
                        help="list prose candidates for manual review")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    if not root.is_dir():
        print(f"check.py: root is not a directory: {root}", file=sys.stderr)
        return 2
    try:
        result = run(root, syntax=args.syntax)
    except (OSError, UnicodeError) as exc:
        print(f"check.py: I/O error: {exc}", file=sys.stderr)
        return 2
    except RuntimeError as exc:
        print(f"check.py: error: {str(exc) or type(exc).__name__}; "
              f"fix the input under {root} and rerun", file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True, ensure_ascii=False,
                         default=_jsonable))
    else:
        print_text(result, args.candidates)
    return 1 if result["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
