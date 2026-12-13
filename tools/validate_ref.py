#!/usr/bin/env python3
"""Validate git ref names passed to workflows and dependency fetchers."""

from __future__ import annotations

import argparse
import os
import re
import sys

REF_RE = re.compile(r"^[A-Za-z0-9._/-]{1,100}$")


def validate_ref(ref: str) -> tuple[bool, str]:
    if not ref:
        return False, "ref must not be empty"
    if len(ref) > 100:
        return False, f"ref length {len(ref)} exceeds maximum of 100"
    if not REF_RE.match(ref):
        return False, f"ref contains disallowed characters: {ref!r}"
    if ref.startswith("-") or ref.startswith("/") or ref.startswith("."):
        return False, f"ref must not start with '-', '/', or '.': {ref!r}"
    if ref.endswith("/") or ref.endswith(".") or ref.endswith(".lock"):
        return False, f"ref has disallowed trailing token: {ref!r}"
    if ".." in ref or "//" in ref or "@{" in ref:
        return False, f"ref contains disallowed sequence ('..', '//', or '@{{'): {ref!r}"
    return True, "ok"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate a git ref against strict safe allowlist rules.")
    parser.add_argument("ref", nargs="?", default=None, help="Git ref string to validate")
    parser.add_argument("--env", dest="env_var", default=None, help="Read ref value from environment variable")
    args = parser.parse_args(argv)

    if args.env_var is not None:
        value = os.environ.get(args.env_var, "")
    elif args.ref is not None:
        value = args.ref
    else:
        print("error: provide a ref argument or --env VAR", file=sys.stderr)
        return 2

    ok, reason = validate_ref(value)
    if not ok:
        print(f"invalid ref: {reason}", file=sys.stderr)
        return 2
    print(value)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
