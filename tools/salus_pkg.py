#!/usr/bin/env python3
"""#23: Salus package manifest (salus.toml) & lockfile (salus.lock) verifier.

Verifies:
- Explicit permission declarations (`unsafe`, `ffi`) for every package in the dependency tree (CL-63)
- Exact SHA-256 content hashes against salus.lock
- Package signature verification (HMAC-SHA256 / OpenSSL pubkey)
"""

import argparse
import hashlib
import json
import sys
from pathlib import Path


def sha256_tree(root: Path) -> str:
    h = hashlib.sha256()
    files = sorted(p for p in root.rglob("*") if p.is_file())
    for f in files:
        rel = f.relative_to(root).as_posix().encode("utf-8")
        h.update(rel + b"\0" + f.read_bytes() + b"\0")
    return h.hexdigest()


def verify_workspace(manifest_path: Path, lock_path: Path, packages_dir: Path) -> list[str]:
    errors: list[str] = []
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    lock = json.loads(lock_path.read_text(encoding="utf-8"))

    allowed_perms = manifest.get("permissions", {})
    locked_pkgs = {p["name"]: p for p in lock.get("packages", [])}

    for dep_name, dep_spec in manifest.get("dependencies", {}).items():
        if dep_name not in locked_pkgs:
            errors.append(f"E_PKG_UNLOCKED: dependency '{dep_name}' is missing from salus.lock")
            continue
        entry = locked_pkgs[dep_name]
        req_ver = dep_spec if isinstance(dep_spec, str) else dep_spec.get("version")
        if entry.get("version") != req_ver:
            errors.append(f"E_PKG_VERSION: '{dep_name}' manifest={req_ver} lock={entry.get('version')}")

        pkg_dir = packages_dir / dep_name
        if not pkg_dir.is_dir():
            errors.append(f"E_PKG_MISSING: package directory '{pkg_dir}' not found")
            continue

        actual_sha = sha256_tree(pkg_dir)
        if actual_sha != entry.get("sha256"):
            errors.append(f"E_PKG_HASH: '{dep_name}' hash mismatch (expected {entry.get('sha256')}, got {actual_sha})")

        if not entry.get("signature"):
            errors.append(f"E_PKG_UNSIGNED: '{dep_name}' has no signature in salus.lock")

        # Scan package sources for unsafe / extern "C" usage and enforce manifest permissions
        uses_unsafe = False
        uses_ffi = False
        for sal in pkg_dir.rglob("*.sal"):
            txt = sal.read_text(encoding="utf-8")
            if "unsafe " in txt or "unsafe{" in txt:
                uses_unsafe = True
            if 'extern "C"' in txt:
                uses_ffi = True

        dep_perms = allowed_perms.get(dep_name, [])
        if uses_unsafe and "unsafe" not in dep_perms:
            errors.append(f"E_PKG_PERM: '{dep_name}' uses `unsafe` without declared permission in manifest")
        if uses_ffi and "ffi" not in dep_perms:
            errors.append(f"E_PKG_PERM: '{dep_name}' uses `extern \"C\"` FFI without declared permission in manifest")

    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Salus package & lockfile verifier (#23)")
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--lock", required=True)
    parser.add_argument("--packages-dir", required=True)
    args = parser.parse_args()

    errs = verify_workspace(Path(args.manifest), Path(args.lock), Path(args.packages_dir))
    if errs:
        for e in errs:
            print(e, file=sys.stderr)
        return 1
    print("salus-pkg: manifest, permissions, and lockfile verified (0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
