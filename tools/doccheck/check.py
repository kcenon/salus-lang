#!/usr/bin/env python3
"""Salus 설계 주장과 예제 표지, 그리고 선택적으로 설계 문법과 시제품의 타입을 검사한다.

사용법: check.py [--root ROOT] [--syntax] [--compiler SALUS] [--json] [--candidates]
종료 상태: 0은 문제 없음, 1은 발견 사항 있음, 2는 사용법 오류 또는 복구 불가능한 I/O 오류다.
"""

import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import anchors  # noqa: E402
import claims  # noqa: E402
import markers  # noqa: E402
import parity  # noqa: E402
import scan  # noqa: E402
import terminology  # noqa: E402

DEFAULT_ROOT = HERE.parents[1]


def _sort_key(item: dict):
    return (str(item.get("path", "")), int(item.get("line", 0) or 0),
            str(item.get("code", "")), str(item.get("message", "")))


def _jsonable(value):
    """json default 훅이다. 집합은 정렬된 리스트가 되며, 그 밖의 경우는 모두 버그다."""
    if isinstance(value, (set, frozenset)):
        return sorted(value, key=str)
    raise TypeError(f"not JSON serializable: {type(value).__name__}")


# 파일 탐색 결과를 주장·예제 표지 검사에 공유한다. 문법 검사를 요청했을 때 같은 소스 위치를 사용해 추가 진단을 합친다.
def run(root: Path, syntax: bool = False, compiler=None) -> dict:
    lines, snippets, scan_issues = scan.scan(root)
    claim_stats, claim_issues = claims.check(root, lines)
    example_stats, example_issues = markers.check(root, snippets)
    anchor_stats, anchor_issues = anchors.check(root)
    term_stats, term_issues = terminology.check(root)
    parity_stats, parity_issues = parity.check(root)
    errors = (list(scan_issues) + list(claim_issues) + list(example_issues)
              + list(anchor_issues) + list(term_issues) + list(parity_issues))
    result = {
        "claims": claim_stats,
        "examples": example_stats,
        "anchors": anchor_stats,
        "terminology": term_stats,
        "parity": parity_stats,
    }
    if syntax:
        import design_examples
        result["syntax"], syntax_issues = design_examples.check(root, snippets)
        errors.extend(syntax_issues)
    if compiler is not None:
        import compiler_examples
        result["compiler"], compiler_issues = compiler_examples.check(
            root, compiler, snippets, example_stats["items"])
        errors.extend(compiler_issues)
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


# 사람이 확인할 후보 문장을 모으는 경로다. 등록·참조 오류와 구분해야 후보 수만으로 CI가 실패하지 않는다.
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
    """후보(이슈 형식 dict 또는 scan.Line)를 검토자용으로 포매팅한다.

    인라인 코드 이름이 보이도록 원래 소스 줄을 우선 사용한다."""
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
    if "anchors" in result:
        print(_summarize("anchors", result["anchors"]))
    if "terminology" in result:
        print(_summarize("terminology", result["terminology"]))
    if "parity" in result:
        print(_summarize("parity", result["parity"]))
    if "syntax" in result:
        stats = result["syntax"]
        print(f"design syntax: {stats['passed']}/{stats['checked']} passed ({stats['grammar']})")
    if "compiler" in result:
        print(_summarize("compiler examples", result["compiler"]["statuses"]))
        print(_summarize("compiler expectations", result["compiler"]["expectations"]))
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
    parser.add_argument("--compiler", type=Path, metavar="SALUS",
                        help="also audit actual type checking with this prototype executable")
    parser.add_argument("--candidates", action="store_true",
                        help="list prose candidates for manual review")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    if not root.is_dir():
        print(f"check.py: root is not a directory: {root}", file=sys.stderr)
        return 2
    try:
        result = run(root, syntax=args.syntax, compiler=args.compiler.resolve() if args.compiler else None)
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
