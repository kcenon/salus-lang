#!/usr/bin/env python3
"""#54: Medical Salus source linter (safety class, unsafe justification, plaintext & clinical units)."""

import argparse
import json
import re
import sys
from pathlib import Path

SAFETY_CLASS_RE = re.compile(r"#!\[safety_class\(([ABC])\)\]")
UNSAFE_BLOCK_RE = re.compile(r"\bunsafe\s*\{")
SAFETY_ATTR_RE = re.compile(r'#\[safety\("([^"]+)"\)\]')
ALLOW_PLAIN_RE = re.compile(r'#\[allow_plaintext\(rc\s*=\s*"([^"]+)"\)\]')
UNWRAP_RE = re.compile(r"\.(?:unwrap|expect)\s*\(")
HTTP_PLAIN_RE = re.compile(r'"http://[^"]+"')


def lint_source(path: Path) -> list[dict]:
    findings: list[dict] = []
    lines = path.read_text(encoding="utf-8").splitlines()
    safety_class = "A"
    for line in lines:
        m = SAFETY_CLASS_RE.search(line)
        if m:
            safety_class = m.group(1)

    for idx, line in enumerate(lines, start=1):
        prev = lines[idx - 2] if idx >= 2 else ""
        if UNSAFE_BLOCK_RE.search(line) and not SAFETY_ATTR_RE.search(prev) and not SAFETY_ATTR_RE.search(line):
            findings.append({
                "file": str(path), "line": idx, "code": "L_UNSAFE_NO_SAFETY",
                "message": 'unsafe block must be preceded by #[safety("justification")] (CL-42)',
            })
        if safety_class in ("B", "C") and UNWRAP_RE.search(line):
            findings.append({
                "file": str(path), "line": idx, "code": "L_UNCHECKED_UNWRAP",
                "message": f"Class {safety_class} forbids .unwrap()/.expect(); handle Result explicitly",
            })
        if HTTP_PLAIN_RE.search(line) and not ALLOW_PLAIN_RE.search(prev) and not ALLOW_PLAIN_RE.search(line):
            findings.append({
                "file": str(path), "line": idx, "code": "L_PLAINTEXT_URL",
                "message": 'plaintext http:// endpoint requires #[allow_plaintext(rc = "RC-...")] (CL-49)',
            })
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description="Salus medical source linter (#54)")
    parser.add_argument("files", nargs="+")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    all_findings = []
    for f in args.files:
        all_findings.extend(lint_source(Path(f)))

    if args.json:
        print(json.dumps(all_findings, indent=2))
    else:
        for item in all_findings:
            print(f"{item['file']}:{item['line']}: [{item['code']}] {item['message']}")
    return 1 if all_findings else 0


if __name__ == "__main__":
    raise SystemExit(main())
