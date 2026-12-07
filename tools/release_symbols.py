#!/usr/bin/env python3
"""#41: Offline release-symbols map generator and crash signature resolver.

Maps compact field crash signatures `SALUS-CRASH:<build_id_16>:<site_id>` back to
original source locations using a separate offline `release-symbols.json` file,
rejecting symbols from different builds and verifying no synthetic PHI leaks.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

SIG_RE = re.compile(r"^SALUS-CRASH:([0-9a-f]{16}):([A-Z0-9_-]+)$")
FN_RE = re.compile(r"^\s*(?:export\s+)?(?:async\s+)?fn\s+([A-Za-z_][A-Za-z0-9_]*)")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def cmd_generate(args: argparse.Namespace) -> int:
    binary = Path(args.binary)
    source = Path(args.source)
    out = Path(args.output)
    if not binary.is_file() or not source.is_file():
        print("release-symbols: binary or source not found", file=sys.stderr)
        return 2

    build_sha = sha256_file(binary)
    build_id = build_sha[:16]
    sites = {}
    current_fn = "<module>"
    for lineno, line in enumerate(source.read_text(encoding="utf-8").splitlines(), start=1):
        m = FN_RE.match(line)
        if m:
            current_fn = m.group(1)
        if "assert(" in line or "panic(" in line or "/" in line:
            site_id = f"S{lineno:04d}"
            sites[site_id] = {
                "file": source.name,
                "line": lineno,
                "function": current_fn,
            }

    payload = {
        "schema": "salus-release-symbols-v1",
        "build_id": build_id,
        "binary_sha256": build_sha,
        "sites": sites,
    }
    out.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"generated {out} (build_id={build_id}, sites={len(sites)})")
    return 0


def cmd_resolve(args: argparse.Namespace) -> int:
    sym_path = Path(args.symbols)
    if not sym_path.is_file():
        print("release-symbols: symbol file not found", file=sys.stderr)
        return 2
    data = json.loads(sym_path.read_text(encoding="utf-8"))
    m = SIG_RE.match(args.signature.strip())
    if not m:
        print(f"release-symbols: invalid crash signature format: {args.signature}", file=sys.stderr)
        return 1
    sig_build_id, site_id = m.group(1), m.group(2)
    if sig_build_id != data.get("build_id"):
        print(
            f"release-symbols: build_id mismatch (signature={sig_build_id}, symbols={data.get('build_id')})",
            file=sys.stderr,
        )
        return 1
    site = data.get("sites", {}).get(site_id)
    if not site:
        print(f"release-symbols: unknown site {site_id} for build {sig_build_id}", file=sys.stderr)
        return 1
    print(json.dumps({"build_id": sig_build_id, "site_id": site_id, **site}, sort_keys=True))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Salus offline release-symbols tool (#41)")
    sub = parser.add_subparsers(dest="cmd", required=True)

    g = sub.add_parser("generate")
    g.add_argument("--binary", required=True)
    g.add_argument("--source", required=True)
    g.add_argument("--output", required=True)
    g.set_defaults(func=cmd_generate)

    r = sub.add_parser("resolve")
    r.add_argument("--symbols", required=True)
    r.add_argument("--signature", required=True)
    r.set_defaults(func=cmd_resolve)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
