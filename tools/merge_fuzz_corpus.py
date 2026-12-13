#!/usr/bin/env python3
"""Seed, merge, and deduplicate libFuzzer corpora for Salus fuzz targets."""

from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SEEDS_DIR = ROOT / "tests/fuzz/seeds"
CORPUS_DIR = ROOT / "tests/fuzz/corpus"

DEFAULT_SEEDS: dict[str, dict[str, bytes]] = {
    "framing": {
        "mllp_adt.bin": b"\x01MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ADT^A01|MSG1|P|2.5\rPID|1||P001||DOE^JANE",
        "pdu_assoc.bin": b"\x04DICOM-PDU-PAYLOAD",
        "empty_like.bin": b"\x00A",
    },
    "observability": {
        "phi_log.bin": b"\x00gateway|patient=123456-1234567 token=secret_abc",
        "audit_event.bin": b"\x01operator_1|RESOURCE-999",
    },
    "pacs_bridge": {
        "orm_valid.bin": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M1|P|2.5\rPID|1||P1||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-1|CT",
        "orm_pn_eq.bin": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M2|P|2.5\rPID|1||P2||DOE=X^JOHN\rOBR|1||ACC-2|MR",
        "dicm_magic.bin": b"\x00" * 128 + b"DICM\x02\x00\x00\x00UL\x04\x00\x00\x00\x00\x00",
    },
    "tls_http": {
        "get_health.bin": b"GET/healthz\x00body",
        "post_fhir.bin": b"POST/Patient{\"resourceType\":\"Patient\"}",
    },
    "sqlite": {
        "journal_kv.bin": b"\x01key-001|payload-json-ok",
        "rollback_kv.bin": b"\x00key-002|payload-rollback",
    },
    "parse": {
        "hello.sal": b"module hello;\nfn main() -> i32 { 0 }\n",
        "units.sal": b"module u;\nfn main() { let d: f64[mg] = 5.0[mg]; }\n",
    },
    "check": {
        "result_ok.sal": b"module chk;\nfn f() -> Result<i32, i32> { Ok(1) }\nfn main() { let _ = f(); }\n",
        "struct_raii.sal": b"module s;\nstruct Box { v: i32; }\nfn main() { let b = Box { v: 1 }; }\n",
    },
    "mir_lower": {
        "loop_sum.sal": b"module m;\nfn main() -> i32 { var s: i32 = 0; for i in 0..5 { s = s + i; } s }\n",
        "match_enum.sal": b"module e;\nenum E { A, B(i32) }\nfn main() -> i32 { match E::B(3) { E::A => 0, E::B(x) => x } }\n",
    },
    "sal_json": {
        "obj.json": b'{"a":"hello","b":42,"arr":[1,2,3]}',
        "malformed.json": b'{"a":[1,2,',
    },
    "sal_dicom": {
        "pn_basic.txt": b"DOE^JOHN^Q^DR^JR",
    },
    "sal_framing": {
        "mllp_basic.txt": b"MSH|^~\\&|A|B|C|D|2026||ADT^A01|1|P|2.5",
    },
    "sal_http": {
        "path_basic.txt": b"/fhir/R4/Patient?identifier=12345",
    },
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def ensure_default_seeds() -> int:
    written = 0
    for target, files in DEFAULT_SEEDS.items():
        sdir = SEEDS_DIR / target
        cdir = CORPUS_DIR / target
        sdir.mkdir(parents=True, exist_ok=True)
        cdir.mkdir(parents=True, exist_ok=True)
        for name, content in files.items():
            sp = sdir / name
            if not sp.exists():
                sp.write_bytes(content)
                written += 1
            cp = cdir / name
            if not cp.exists():
                cp.write_bytes(content)
    return written


def merge_dir(target: str, src_dir: Path) -> tuple[int, int]:
    cdir = CORPUS_DIR / target
    cdir.mkdir(parents=True, exist_ok=True)
    existing = {sha256_bytes(p.read_bytes()) for p in cdir.iterdir() if p.is_file()}
    added = 0
    skipped = 0
    for p in sorted(src_dir.iterdir()):
        if not p.is_file():
            continue
        raw = p.read_bytes()
        digest = sha256_bytes(raw)
        if digest in existing:
            skipped += 1
            continue
        shutil.copy2(p, cdir / f"seed_{digest[:16]}")
        existing.add(digest)
        added += 1
    return added, skipped


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Seed and merge libFuzzer corpora.")
    parser.add_argument("--init", action="store_true", help="Ensure default seed and corpus directories exist")
    parser.add_argument("--merge-target", default=None, help="Target corpus name to merge into")
    parser.add_argument("--from-dir", default=None, help="Source directory of new fuzz inputs to merge")
    args = parser.parse_args(argv)

    if args.init:
        n = ensure_default_seeds()
        print(f"OK: initialized default fuzz seeds/corpus ({n} new seed files written).")
        return 0

    if args.merge_target and args.from_dir:
        src = Path(args.from_dir)
        if not src.is_dir():
            print(f"error: source directory not found: {src}", file=sys.stderr)
            return 2
        added, skipped = merge_dir(args.merge_target, src)
        print(f"OK: merged into {args.merge_target} (added={added}, duplicates_skipped={skipped}).")
        return 0

    parser.print_help()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
