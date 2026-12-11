#!/usr/bin/env python3
"""Resolve and manage kcenon ecosystem runtime adapter repository refs.

By default, all adapters track 'develop' (from runtime/adapters/kcenon_ecosystem.json).
To switch to 'main' (or a pinned release tag/SHA), pass --ref main, --release, or set
SALUS_KCENON_REF=main in the environment.
"""
import argparse
import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST_PATH = ROOT / "runtime/adapters/kcenon_ecosystem.json"


def load_manifest(path=MANIFEST_PATH):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def resolve_repositories(manifest, ref_override=None, use_release_ref=False, env=None):
    env_map = os.environ if env is None else env
    env_key = manifest.get("override_env", "SALUS_KCENON_REF")
    env_ref = env_map.get(env_key, "").strip() or None
    default_ref = manifest.get("default_ref", "develop")
    release_ref = manifest.get("release_ref", "main")

    resolved = {}
    for name, entry in manifest.get("repositories", {}).items():
        if ref_override:
            effective_ref = ref_override
        elif use_release_ref:
            effective_ref = entry.get("release_ref") or release_ref
        elif env_ref:
            effective_ref = env_ref
        else:
            effective_ref = entry.get("ref") or default_ref

        resolved[name] = {
            "repo": entry["repo"],
            "phase": entry["phase"],
            "effective_ref": effective_ref,
            "release_ref": entry.get("release_ref") or release_ref,
            "opt_in_flag": entry["opt_in_flag"],
            "adapter": entry.get("adapter"),
        }
    return resolved


def main(argv=None):
    parser = argparse.ArgumentParser(description="Resolve kcenon runtime adapter branch/ref manifest.")
    parser.add_argument("--manifest", default=str(MANIFEST_PATH), help="Path to kcenon_ecosystem.json")
    parser.add_argument("--ref", default=None, help="Override git ref for all repositories (e.g. main, develop, tag)")
    parser.add_argument("--release", action="store_true", help="Resolve using each repository's release_ref (main)")
    parser.add_argument("--repo", default=None, help="Filter output to a single repository name")
    args = parser.parse_args(argv)

    manifest = load_manifest(args.manifest)
    resolved = resolve_repositories(manifest, ref_override=args.ref, use_release_ref=args.release)
    if args.repo:
        if args.repo not in resolved:
            print(f"unknown kcenon repository: {args.repo}", file=sys.stderr)
            return 2
        resolved = {args.repo: resolved[args.repo]}

    print(json.dumps({
        "default_ref": manifest.get("default_ref"),
        "release_ref": manifest.get("release_ref"),
        "override_env": manifest.get("override_env"),
        "repositories": resolved,
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
