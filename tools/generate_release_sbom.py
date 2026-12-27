#!/usr/bin/env python3
"""Generate an accurate CycloneDX 1.5 SBOM for a staged Salus release archive."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import Any
import uuid
import zipfile

NPM_TOKEN_RE = re.compile(r"^(@?[A-Za-z0-9._/-]+@([0-9]+\.[0-9]+\.[0-9]+[A-Za-z0-9.+-]*))$")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def set_prop(comp: dict[str, Any], name: str, value: str) -> None:
    props: list[dict[str, str]] = comp.setdefault("properties", [])
    for entry in props:
        if entry.get("name") == name:
            entry["value"] = value
            return
    props.append({"name": name, "value": value})


def set_sha256(comp: dict[str, Any], digest: str) -> None:
    comp["hashes"] = [{"alg": "SHA-256", "content": digest}]


def set_spdx_license(comp: dict[str, Any], license_expr: str) -> None:
    if license_expr == "NOASSERTION":
        comp["licenses"] = [{"license": {"name": "NOASSERTION"}}]
    elif any(tok in license_expr for tok in (" WITH ", " OR ", " AND ")):
        comp["licenses"] = [{"expression": license_expr}]
    else:
        comp["licenses"] = [{"license": {"id": license_expr}}]


def run_probe_sbom(salus_bin: Path, target_probe: Path, kcenon_lock: Path | None) -> dict[str, Any]:
    cmd = [str(salus_bin), "sbom", "--json", "--format", "cyclonedx"]
    if kcenon_lock is not None:
        cmd.extend(["--backend", "kcenon", "--kcenon-lock", str(kcenon_lock)])
    else:
        cmd.extend(["--backend", "standalone"])
    cmd.append(str(target_probe))
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.strip() or proc.stdout.strip() or f"salus sbom failed ({proc.returncode})")
    return json.loads(proc.stdout)


def extract_vsix_npm_deps(vsix_path: Path) -> list[tuple[str, str]]:
    found: set[tuple[str, str]] = set()
    with zipfile.ZipFile(vsix_path, "r") as zf:
        if "extension/THIRD-PARTY-NOTICES.txt" not in zf.namelist():
            return []
        notices = zf.read("extension/THIRD-PARTY-NOTICES.txt").decode("utf-8", errors="replace")
    for raw_line in notices.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        parts = [part.strip() for part in line.split(",")]
        if not all(NPM_TOKEN_RE.match(part) for part in parts):
            continue
        for part in parts:
            name, ver = part.rsplit("@", 1)
            found.add((name, ver))
    return sorted(found)


def classify_archive_relpath(rel_posix: str, salus_ver: str, support_status: str) -> tuple[str, str, str, str, str]:
    """Return (component_name, comp_type, version, component_class, license_expr)."""
    if rel_posix == "bin/salus":
        return ("salus", "application", salus_ver, "toolchain", "Apache-2.0 WITH LLVM-exception")
    if rel_posix == "bin/libsalus_rt.a":
        return ("libsalus_rt", "library", salus_ver, "runtime", "Apache-2.0 WITH LLVM-exception")
    if rel_posix.startswith("share/salus/stdlib/salus/") and rel_posix.endswith((".c", ".h")):
        shim_name = Path(rel_posix).name
        return (f"stdlib/salus/{shim_name}", "library", salus_ver, "runtime-shim", "Apache-2.0 WITH LLVM-exception")
    if rel_posix.startswith("share/salus/stdlib/salus/"):
        sub = rel_posix.removeprefix("share/salus/")
        return (sub, "library", salus_ver, "stdlib", "Apache-2.0 WITH LLVM-exception")
    if rel_posix.startswith("share/salus/runtime/abi/"):
        sub = rel_posix.removeprefix("share/salus/")
        return (sub, "library", salus_ver, "abi-header", "Apache-2.0 WITH LLVM-exception")
    if rel_posix.startswith("share/salus/vscode/"):
        return (rel_posix, "file", salus_ver, "ide-template", "Apache-2.0 WITH LLVM-exception")
    if rel_posix.startswith("editors/vscode/") and rel_posix.endswith(".vsix"):
        core_ver = salus_ver.split("-")[0].split("+")[0]
        return (rel_posix, "application", core_ver, "ide-extension", "Apache-2.0 WITH LLVM-exception")
    if rel_posix in ("LICENSE", "NOTICE", "TRADEMARKS.md", "THIRD-PARTY-NOTICES.txt"):
        return (rel_posix, "file", salus_ver, "legal-notice", "Apache-2.0 WITH LLVM-exception")
    return (rel_posix, "file", salus_ver, "release-asset", "Apache-2.0 WITH LLVM-exception")


def build_release_sbom(
    *,
    archive_dir: Path,
    tarball_path: Path | None,
    vsix_path: Path | None,
    salus_bin: Path,
    target_triple: str,
    kcenon_lock: Path | None,
) -> dict[str, Any]:
    version_file = archive_dir / "VERSION"
    if version_file.is_file():
        salus_ver = version_file.read_text(encoding="utf-8").strip()
    else:
        salus_ver = subprocess.run([str(salus_bin), "--version"], capture_output=True, text=True, check=True).stdout.split()[1]
    support_status = "pre-release" if "-" in salus_ver else "active"

    with tempfile.TemporaryDirectory(prefix="salus-rel-sbom-") as td_str:
        td = Path(td_str)
        probe = td / "release_sbom_probe.sal"
        probe.write_text(
            "module release_sbom_probe;\n"
            "import salus.framing;\n"
            "import salus.audit;\n"
            "import salus.db;\n"
            "import salus.tls;\n"
            "import salus.dicom;\n"
            "fn main() -> i32 { 0 }\n",
            encoding="utf-8",
        )
        base_sbom = run_probe_sbom(salus_bin, probe, kcenon_lock)

    by_name: dict[str, dict[str, Any]] = {}
    for comp in base_sbom.get("components", []):
        name = comp.get("name", "")
        if not name or "release_sbom_probe.sal" in name:
            continue
        by_name[name] = comp

    for path in sorted(p for p in archive_dir.rglob("*") if p.is_file()):
        rel_posix = path.relative_to(archive_dir).as_posix()
        digest = sha256_file(path)
        cname, ctype, cver, cclass, license_expr = classify_archive_relpath(rel_posix, salus_ver, support_status)
        existing = by_name.get(cname)
        if existing is not None:
            set_sha256(existing, digest)
            set_prop(existing, "salus:archive_path", rel_posix)
            props = [p for p in existing.get("properties", []) if p.get("name") != "salus:hash_status"]
            existing["properties"] = props
            continue

        entry: dict[str, Any] = {
            "bom-ref": f"{cname}@{digest[:12]}",
            "type": ctype,
            "name": cname,
            "version": cver,
            "scope": "required",
        }
        set_spdx_license(entry, license_expr)
        set_sha256(entry, digest)
        set_prop(entry, "salus:component_class", cclass)
        set_prop(entry, "salus:support_status", support_status)
        set_prop(entry, "salus:eol_date", "unknown")
        set_prop(entry, "salus:archive_path", rel_posix)
        by_name[cname] = entry

    resolved_vsix = vsix_path
    if resolved_vsix is None:
        candidates = sorted((archive_dir / "editors" / "vscode").glob("*.vsix"))
        if candidates:
            resolved_vsix = candidates[0]
    if resolved_vsix is not None and resolved_vsix.is_file():
        for pkg, ver in extract_vsix_npm_deps(resolved_vsix):
            cname = f"npm/{pkg}"
            if cname in by_name:
                continue
            purl = f"pkg:npm/{pkg}@{ver}"
            entry = {
                "bom-ref": purl,
                "type": "library",
                "name": cname,
                "version": ver,
                "scope": "required",
                "purl": purl,
            }
            set_prop(entry, "salus:component_class", "vsix-bundled-dependency")
            set_prop(entry, "salus:support_status", "unknown")
            set_prop(entry, "salus:eol_date", "unknown")
            by_name[cname] = entry

    meta_comp: dict[str, Any] = {
        "type": "application",
        "name": tarball_path.name if tarball_path is not None else archive_dir.name,
        "version": salus_ver,
    }
    set_spdx_license(meta_comp, "Apache-2.0 WITH LLVM-exception")
    if tarball_path is not None and tarball_path.is_file():
        set_sha256(meta_comp, sha256_file(tarball_path))
    if target_triple:
        set_prop(meta_comp, "salus:target_triple", target_triple)

    metadata = {
        "tools": [{"vendor": "salus-lang", "name": "generate_release_sbom.py", "version": salus_ver}],
        "component": meta_comp,
    }
    components = list(by_name.values())
    canonical_digest = hashlib.sha256(
        json.dumps(
            {
                "salus_ver": salus_ver,
                "target_triple": target_triple,
                "metadata": metadata,
                "components": components,
            },
            sort_keys=True,
            separators=(",", ":"),
        ).encode("utf-8")
    ).hexdigest()
    serial_uuid = uuid.uuid5(
        uuid.NAMESPACE_URL,
        f"https://github.com/kcenon/salus-lang/sbom/{salus_ver}/{target_triple}/{canonical_digest}",
    )

    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{serial_uuid}",
        "version": 1,
        "metadata": metadata,
        "components": components,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Generate CycloneDX 1.5 SBOM for a Salus release archive.")
    parser.add_argument("--archive-dir", required=True, type=Path, help="Staged release archive directory")
    parser.add_argument("--tarball", required=False, type=Path, default=None, help="Release .tar.gz path")
    parser.add_argument("--vsix", required=False, type=Path, default=None, help="Bundled .vsix path")
    parser.add_argument("--salus-bin", required=True, type=Path, help="Native salus compiler binary")
    parser.add_argument("--target", required=True, help="Target triple (e.g. x86_64-unknown-linux-gnu)")
    parser.add_argument("--kcenon-lock", required=False, type=Path, default=None, help="Optional kcenon.lock.json")
    parser.add_argument("--output", required=True, type=Path, help="Output CycloneDX JSON path")
    args = parser.parse_args(argv)

    sbom = build_release_sbom(
        archive_dir=args.archive_dir.resolve(),
        tarball_path=args.tarball.resolve() if args.tarball is not None else None,
        vsix_path=args.vsix.resolve() if args.vsix is not None else None,
        salus_bin=args.salus_bin.resolve(),
        target_triple=args.target,
        kcenon_lock=args.kcenon_lock.resolve() if args.kcenon_lock is not None else None,
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
