#!/usr/bin/env python3
"""#42: Release-only artifact signing and verification workflow tool.

Binds (profile, artifact_sha256) into a signed manifest using OpenSSL ECDSA/RSA keys.
Strictly refuses to sign non-release profiles (debug, demo, test, sanitized).
"""

import argparse
import base64
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ALLOWED_PROFILES = {"release"}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def canonical_payload(profile: str, artifact_name: str, artifact_sha256: str) -> bytes:
    obj = {
        "schema": "salus-release-signature-v1",
        "profile": profile,
        "artifact": artifact_name,
        "artifact_sha256": artifact_sha256,
    }
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode("utf-8")


def cmd_sign(args: argparse.Namespace) -> int:
    if args.profile not in ALLOWED_PROFILES:
        print(
            f"release-sign: refusing to sign non-release profile '{args.profile}' "
            "(only profile 'release' may be signed)",
            file=sys.stderr,
        )
        return 2

    artifact = Path(args.artifact)
    key = Path(args.key)
    out = Path(args.output)
    if not artifact.is_file() or not key.is_file():
        print("release-sign: artifact or signing key not found", file=sys.stderr)
        return 2

    digest = sha256_file(artifact)
    if getattr(args, "provenance", None):
        prov_path = Path(args.provenance)
        if not prov_path.is_file():
            print("release-sign: provenance file not found", file=sys.stderr)
            return 2
        prov = json.loads(prov_path.read_text(encoding="utf-8"))
        if (
            prov.get("schema") != "salus.provenance.v1"
            or prov.get("profile") != "release"
            or prov.get("reproducible") is not True
            or prov.get("host_release_comparison") != "match"
            or prov.get("binary_digest") != digest
        ):
            print("release-sign: refusing to sign binary without matching release provenance", file=sys.stderr)
            return 2

    payload = canonical_payload(args.profile, artifact.name, digest)

    with tempfile.TemporaryDirectory() as td:
        p_file = Path(td) / "payload.json"
        s_file = Path(td) / "payload.sig"
        p_file.write_bytes(payload)
        r = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", str(key), "-out", str(s_file), str(p_file)],
            capture_output=True, text=True,
        )
        if r.returncode != 0:
            print(f"release-sign: openssl sign failed: {r.stderr}", file=sys.stderr)
            return 1
        sig_b64 = base64.b64encode(s_file.read_bytes()).decode("ascii")

    envelope = {
        "payload": json.loads(payload.decode("utf-8")),
        "signature_b64": sig_b64,
    }
    out.write_text(json.dumps(envelope, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"signed {artifact.name} (profile={args.profile}, sha256={digest[:16]}...)")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    artifact = Path(args.artifact)
    sig_path = Path(args.signature)
    pubkey = Path(args.pubkey)
    if not artifact.is_file() or not sig_path.is_file() or not pubkey.is_file():
        print("release-sign: artifact, signature, or public key not found", file=sys.stderr)
        return 2

    envelope = json.loads(sig_path.read_text(encoding="utf-8"))
    meta = envelope.get("payload", {})
    if meta.get("schema") != "salus-release-signature-v1":
        print("release-sign: unsupported or missing signature schema", file=sys.stderr)
        return 1
    if meta.get("profile") not in ALLOWED_PROFILES:
        print(f"release-sign: verification blocked for non-release profile '{meta.get('profile')}'", file=sys.stderr)
        return 1
    if meta.get("artifact") != artifact.name:
        print("release-sign: verification failed (artifact filename mismatch)", file=sys.stderr)
        return 1

    actual_sha = sha256_file(artifact)
    if actual_sha != meta.get("artifact_sha256"):
        print("release-sign: verification failed (artifact SHA-256 mismatch)", file=sys.stderr)
        return 1

    payload = canonical_payload(meta["profile"], artifact.name, actual_sha)
    sig_bytes = base64.b64decode(envelope["signature_b64"])

    with tempfile.TemporaryDirectory() as td:
        p_file = Path(td) / "payload.json"
        s_file = Path(td) / "payload.sig"
        p_file.write_bytes(payload)
        s_file.write_bytes(sig_bytes)
        r = subprocess.run(
            ["openssl", "dgst", "-sha256", "-verify", str(pubkey), "-signature", str(s_file), str(p_file)],
            capture_output=True, text=True,
        )
        if r.returncode != 0:
            print(f"release-sign: cryptographic signature verification failed: {r.stderr}", file=sys.stderr)
            return 1

    print(f"verified {artifact.name} (profile=release, sha256={actual_sha[:16]}...)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Salus release-only artifact signing tool (#42)")
    sub = parser.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("sign")
    s.add_argument("--profile", required=True)
    s.add_argument("--artifact", required=True)
    s.add_argument("--key", required=True)
    s.add_argument("--provenance", required=False, default=None)
    s.add_argument("--output", required=True)
    s.set_defaults(func=cmd_sign)

    v = sub.add_parser("verify")
    v.add_argument("--artifact", required=True)
    v.add_argument("--signature", required=True)
    v.add_argument("--pubkey", required=True)
    v.set_defaults(func=cmd_verify)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
