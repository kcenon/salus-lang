#!/usr/bin/env python3
"""Audit GitHub Actions workflow files to ensure all external actions are pinned to 40-hex commit SHAs."""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

USES_RE = re.compile(r"^\s*(?:-\s*)?uses:\s*['\"]?([^'\"#\s]+)['\"]?")
SHA40_RE = re.compile(r"^[0-9a-f]{40}$")


def audit_file(path: Path) -> list[str]:
    errors: list[str] = []
    for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        match = USES_RE.match(line)
        if not match:
            continue
        ref_spec = match.group(1)
        if ref_spec.startswith("./") or ref_spec.startswith("docker://"):
            continue
        if "@" not in ref_spec:
            errors.append(f"{path}:{lineno}: action reference missing '@<sha>': {ref_spec}")
            continue
        action_name, ref = ref_spec.rsplit("@", 1)
        if not SHA40_RE.match(ref):
            errors.append(
                f"{path}:{lineno}: unpinned action '{action_name}@{ref}' "
                "(must be pinned to a 40-char lowercase hex commit SHA)"
            )
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify GitHub Actions are pinned to 40-hex commit SHAs.")
    parser.add_argument(
        "--workflows-dir",
        default=".github/workflows",
        help="Directory containing workflow YAML files",
    )
    parser.add_argument(
        "--check-sha",
        action="store_true",
        default=True,
        help="Enforce 40-hex commit SHA pinning (enabled by default)",
    )
    args = parser.parse_args(argv)

    wf_dir = Path(args.workflows_dir)
    if not wf_dir.is_dir():
        print(f"error: workflows directory not found: {wf_dir}", file=sys.stderr)
        return 2

    files = sorted(list(wf_dir.glob("*.yml")) + list(wf_dir.glob("*.yaml")))
    all_errors: list[str] = []
    for wf in files:
        all_errors.extend(audit_file(wf))

    if all_errors:
        for err in all_errors:
            print(err, file=sys.stderr)
        print(f"FAIL: {len(all_errors)} unpinned action reference(s) found.", file=sys.stderr)
        return 1

    print(f"OK: audited {len(files)} workflow file(s); all external actions are 40-hex SHA pinned.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
