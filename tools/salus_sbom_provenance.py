#!/usr/bin/env python3
"""Layer 3 thin CLI wrapper delegating SBOM, provenance, binary verification, and
sealed-diagnostic operations directly to the native `salus` binary."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SALUS = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus"))


def resolve_salus_binary(salus_path: Path | None = None) -> Path:
    binary = Path(salus_path) if salus_path is not None else DEFAULT_SALUS
    if not binary.is_file():
        raise FileNotFoundError(f"E_SALUS_BINARY: salus binary not found at {binary}")
    return binary


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def verify_reproducible(build_a: Path, build_b: Path) -> bool:
    return sha256_bytes(build_a.read_bytes()) == sha256_bytes(build_b.read_bytes())


def _run_salus_text(binary: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(binary), *args],
        text=True,
        capture_output=True,
        check=False,
    )


def _run_salus_bytes(binary: Path, *args: str) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        [str(binary), *args],
        text=False,
        capture_output=True,
        check=False,
    )


def _normalize_key_text(key: str | bytes) -> str:
    if isinstance(key, bytes):
        try:
            text = key.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ValueError("sealed diagnostic key bytes must be valid UTF-8") from exc
    elif isinstance(key, str):
        text = key
    else:
        raise TypeError("sealed diagnostic key must be str or bytes")
    text = text.rstrip("\r\n")
    if not text:
        raise ValueError("sealed diagnostic key must not be empty")
    return text


def run_salus_sbom(
    target: Path,
    *,
    fmt: str = "cyclonedx",
    kcenon_lock: Path | None = None,
    backend: str | None = None,
    salus_path: Path | None = None,
) -> dict[str, Any]:
    binary = resolve_salus_binary(salus_path)
    args = ["sbom", "--json", "--format", fmt]
    if backend is not None:
        args.extend(["--backend", backend])
    if kcenon_lock is not None:
        args.extend(["--kcenon-lock", str(kcenon_lock)])
    args.append(str(target))
    res = _run_salus_text(binary, *args)
    if res.returncode != 0:
        raise RuntimeError(res.stderr.strip() or res.stdout.strip() or f"salus sbom failed ({res.returncode})")
    return json.loads(res.stdout)


def run_salus_provenance(
    binary_path: Path,
    target: Path,
    *,
    kcenon_lock: Path | None = None,
    backend: str | None = None,
    kcenon_prefix: Path | None = None,
    salus_path: Path | None = None,
) -> dict[str, Any]:
    salus = resolve_salus_binary(salus_path)
    args = ["provenance", "-b", str(binary_path), "--json"]
    if backend is not None:
        args.extend(["--backend", backend])
    if kcenon_prefix is not None:
        args.extend(["--kcenon-prefix", str(kcenon_prefix)])
    if kcenon_lock is not None:
        args.extend(["--kcenon-lock", str(kcenon_lock)])
    args.append(str(target))
    res = _run_salus_text(salus, *args)
    if res.returncode != 0:
        raise RuntimeError(res.stderr.strip() or res.stdout.strip() or f"salus provenance failed ({res.returncode})")
    return json.loads(res.stdout)


def verify_binary(
    binary_path: Path,
    provenance: dict[str, Any] | Path,
    *,
    policy: str = "fail-closed",
    salus_path: Path | None = None,
) -> tuple[bool, dict[str, Any] | str]:
    salus = resolve_salus_binary(salus_path)

    def _invoke(prov_path: Path) -> subprocess.CompletedProcess[str]:
        return _run_salus_text(
            salus,
            "verify-binary",
            "--provenance",
            str(prov_path),
            "--policy",
            policy,
            str(binary_path),
        )

    if isinstance(provenance, Path):
        res = _invoke(provenance)
    else:
        with tempfile.TemporaryDirectory(prefix="salus-verify-bin-") as tmp:
            prov_file = Path(tmp) / "provenance.json"
            prov_file.write_text(json.dumps(provenance), encoding="utf-8")
            res = _invoke(prov_file)

    out_text = res.stdout.strip()
    if out_text:
        try:
            payload: dict[str, Any] | str = json.loads(out_text)
        except json.JSONDecodeError:
            payload = out_text
    else:
        payload = res.stderr.strip()
    return (res.returncode == 0), payload


def check_deployment_integrity(
    binary_path: Path,
    provenance: dict[str, Any] | Path,
    *,
    salus_path: Path | None = None,
) -> str:
    ok, _ = verify_binary(binary_path, provenance, policy="fail-closed", salus_path=salus_path)
    return "OK" if ok else "HALT_AND_QUARANTINE"


def seal_diagnostic(
    payload: bytes,
    *,
    consent: str,
    key: str | bytes,
    retention_days: int = 30,
    channel: str = "diag",
    now_unix: int | None = None,
    salus_path: Path | None = None,
) -> tuple[bytes, dict[str, Any]]:
    salus = resolve_salus_binary(salus_path)
    key_text = _normalize_key_text(key)
    if not isinstance(consent, str):
        raise TypeError("consent must be a string")
    if isinstance(retention_days, bool) or not isinstance(retention_days, int):
        raise ValueError("E_SEALED_TTL: retention_days must be an integer within 1..=90")

    with tempfile.TemporaryDirectory(prefix="salus-seal-wrap-") as tmp:
        td = Path(tmp)
        key_file = td / "seal.key"
        key_file.write_text(key_text + "\n", encoding="utf-8")
        key_file.chmod(0o600)
        in_file = td / "input.bin"
        in_file.write_bytes(payload)
        out_bundle = td / "bundle.saldiag"

        args = [
            "seal",
            "--consent",
            consent,
            "--retention",
            str(retention_days),
            "--channel",
            channel,
            "--key-file",
            str(key_file),
        ]
        if now_unix is not None:
            args.extend(["--now-unix", str(now_unix)])
        args.extend(["-o", str(out_bundle), str(in_file)])

        res = _run_salus_text(salus, *args)
        if res.returncode != 0:
            err = res.stderr.strip() or res.stdout.strip() or f"salus seal failed ({res.returncode})"
            if "non-empty --consent" in err:
                raise PermissionError(f"E_SEALED_CONSENT: {err}")
            raise ValueError(err)
        return out_bundle.read_bytes(), json.loads(res.stdout)


def unseal_diagnostic(
    bundle: bytes,
    *,
    key: str | bytes,
    now_unix: int | None = None,
    meta_only: bool = False,
    salus_path: Path | None = None,
) -> bytes | dict[str, Any]:
    salus = resolve_salus_binary(salus_path)
    key_text = _normalize_key_text(key)

    with tempfile.TemporaryDirectory(prefix="salus-unseal-wrap-") as tmp:
        td = Path(tmp)
        key_file = td / "seal.key"
        key_file.write_text(key_text + "\n", encoding="utf-8")
        key_file.chmod(0o600)
        bundle_file = td / "bundle.saldiag"
        bundle_file.write_bytes(bundle)

        args = ["unseal", "--key-file", str(key_file)]
        if now_unix is not None:
            args.extend(["--now-unix", str(now_unix)])
        if meta_only:
            args.append("--meta-only")
        args.append(str(bundle_file))

        res = _run_salus_bytes(salus, *args)
        if res.returncode != 0:
            err = res.stderr.decode("utf-8", "replace").strip() or f"salus unseal failed ({res.returncode})"
            if "E_SEALED_EXPIRED" in err:
                raise PermissionError(err)
            raise ValueError(err)
        if meta_only:
            return json.loads(res.stdout.decode("utf-8"))
        return res.stdout
