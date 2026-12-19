#!/usr/bin/env python3
"""Seed, merge, and deduplicate libFuzzer corpora for Salus fuzz targets."""

from __future__ import annotations

import argparse
import hashlib
import shutil
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SEEDS_DIR = ROOT / "tests/fuzz/seeds"
CORPUS_DIR = ROOT / "tests/fuzz/corpus"


def _make_part10_dcm(tags: list[tuple[int, int, str, bytes]]) -> bytes:
    """Build a minimal valid Explicit VR Little Endian DICOM Part 10 stream."""
    out = bytearray(b"\x00" * 128 + b"DICM")
    all_tags = [(0x0002, 0x0010, "UI", b"1.2.840.10008.1.2.1\x00"), *tags]
    long_vrs = {"OB", "OD", "OF", "OL", "OV", "OW", "SQ", "SV", "UC", "UN", "UR", "UT", "UV"}
    for grp, elem, vr, val in all_tags:
        padded = val + (b"\x00" if (vr == "UI" and len(val) % 2 == 1) else b" " if len(val) % 2 == 1 else b"")
        out.extend(struct.pack("<HH", grp, elem))
        out.extend(vr.encode("ascii"))
        if vr in long_vrs:
            out.extend(struct.pack("<HI", 0, len(padded)))
        else:
            out.extend(struct.pack("<H", len(padded)))
        out.extend(padded)
    return bytes(out)


_TLS13_CLIENT_HELLO = (
    b"\x16\x03\x01\x00\x43"
    b"\x01\x00\x00\x3f"
    b"\x03\x03"
    + bytes(range(32))
    + b"\x00"
    b"\x00\x06\x13\x01\x13\x02\x13\x03"
    b"\x01\x00"
    b"\x00\x10"
    b"\x00\x2b\x00\x05\x04\x03\x04\x03\x03"
    b"\x00\x0d\x00\x04\x00\x02\x04\x03"
)

DEFAULT_SEEDS: dict[str, dict[str, bytes]] = {
    "framing": {
        "mllp_adt.bin": b"\x01MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ADT^A01|MSG1|P|2.5\rPID|1||P001||DOE^JANE",
        "pdu_assoc.bin": b"\x04DICOM-PDU-PAYLOAD",
        "empty_like.bin": b"\x00A",
        "pdu_abort.bin": b"\x07ABORT-REASON",
        "mllp_smuggle.bin": b"\x01MSH|A\x0bINJECTED|B",
        "max_bound.bin": b"\x04" + b"X" * 256,
    },
    "pool": {
        "prio_high_batch1.bin": b"\x01\x00\x00\x08",
        "prio_norm_rev.bin": b"\x02\x01\x03\x0f",
        "prio_low_pool4.bin": b"\x03\x02\x02\x1f",
        "prio_invalid.bin": b"\x01\x03\x01\x04",
        "lifecycle_churn_a.bin": b"\x00\x00\x01\x02",
        "lifecycle_churn_b.bin": b"\x20\x01\x03\x05",
        "bad_work_neg.bin": b"\x01\x01\x04\x80",
        "bad_work_overmax.bin": b"\x02\x02\x05\x40",
    },
    "observability": {
        "phi_log.bin": b"\x00gateway|patient=123456-1234567 token=secret_abc",
        "audit_event.bin": b"\x01operator_1|RESOURCE-999",
        "redaction_combo.bin": b"\x00ingest|PHI:Jane ssn=123-45-6789 rrn=900101-1234567 Bearer tok_xyz",
        "crlf_inject.bin": b"\x01actor\r\nFAKE|res\nline",
        "pipe_inject.bin": b"\x01bad|actor|Patient/1",
        "long_resource.bin": b"\x00metrics|" + b"R" * 300,
    },
    "pacs_bridge": {
        "orm_valid.bin": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M1|P|2.5\rPID|1||P1||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-1|CT",
        "orm_pn_eq.bin": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M2|P|2.5\rPID|1||P2||DOE=X^JOHN\rOBR|1||ACC-2|MR",
        "dicm_magic.bin": b"\x00" * 128 + b"DICM\x02\x00\x00\x00UL\x04\x00\x00\x00\x00\x00",
        "part10_deid_no.dcm": _make_part10_dcm([
            (0x0008, 0x0060, "CS", b"CT"),
            (0x0010, 0x0010, "PN", b"DOE^JANE"),
            (0x0010, 0x0020, "LO", b"PAT-001"),
            (0x0020, 0x000D, "UI", b"1.2.840.10008.99.1"),
            (0x0028, 0x0301, "CS", b"NO"),
        ]),
        "part10_burned_yes.dcm": _make_part10_dcm([
            (0x0010, 0x0010, "PN", b"DOE^JOHN"),
            (0x0028, 0x0301, "CS", b"YES"),
        ]),
        "part10_sq_reject.dcm": _make_part10_dcm([
            (0x0008, 0x1115, "SQ", b""),
        ]),
        "orm_escaped_lf.bin": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M3|P|2.5\nPID|1||P3||KIM\\S\\MIN^HO\rORC|NW|O1\rOBR|1||ACC-3|US",
        "hl7_short_bad.bin": b"BAD|1|2",
    },
    "tls_http": {
        "get_health.bin": b"GET/healthz\x00body",
        "post_fhir.bin": b'POST/Patient{"resourceType":"Patient"}',
        "http_200_cl.http": b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 11\r\n\r\n{\"ok\":true}",
        "http_chunked_trailers.http": (
            b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
            b"5;ext=1\r\nhello\r\n0\r\nX-Checksum: ok\r\n\r\n"
        ),
        "http_100_204.http": b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n",
        "http_smuggle_cl_te.http": (
            b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"
        ),
        "tls13_client_hello.bin": _TLS13_CLIENT_HELLO,
        "x509_pem_stub.pem": b"-----BEGIN CERTIFICATE-----\nMIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8A\n-----END CERTIFICATE-----\n",
    },
    "sqlite": {
        "journal_kv.bin": b"\x01key-001|payload-json-ok",
        "rollback_kv.bin": b"\x00key-002|payload-rollback",
        "tx_commit_utf8.bin": b"\x01idem-a|\xed\x95\x9c\xea\xb8\x80",
        "empty_val.bin": b"\x01key-empty|",
        "long_key.bin": b"\x01" + b"k" * 180 + b"|val",
        "bad_utf8_val.bin": b"\x00key-bin|\xff\xfe\xfd",
    },
    "parse": {
        "hello.sal": b"module hello;\nfn main() -> i32 { 0 }\n",
        "units.sal": b"module u;\nfn main() { let d: f64[mg] = 5.0[mg]; }\n",
        "phi_contract.sal": b"module c;\nfn f(x: i32) -> i32\nrequires x >= 0\nensures result >= x\n{ x + 1 }\nfn main() { let _ = f(1); }\n",
        "async_channel.sal": b"module a;\nasync fn worker(tx: Sender<i32>) { let _ = tx.send(1).await; }\nfn main() {}\n",
        "enum_match.sal": b"module em;\nenum St { Ok(i32), Err(str) }\nfn main() -> i32 { match St::Ok(2) { St::Ok(v) => v, St::Err(_) => 0 } }\n",
        "malformed_tokens.sal": b"module bad; fn ???( -> { @@ ## }\n",
    },
    "check": {
        "result_ok.sal": b"module chk;\nfn f() -> Result<i32, i32> { Ok(1) }\nfn main() { let _ = f(); }\n",
        "struct_raii.sal": b"module s;\nstruct Box { v: i32; }\nfn main() { let b = Box { v: 1 }; }\n",
        "unit_convert.sal": b"module uc;\nfn dose(v: f64[mL], t: f64[h]) -> f64[mL/h] { v / t }\nfn main() { let _ = dose(10.0[mL], 2.0[h]); }\n",
        "phi_taint_err.sal": b"module p;\nfn main() { let x: Phi<str> = Phi(\"A\"); io::println(x); }\n",
        "derive_clone.sal": b"module dc;\n#[derive(Clone)]\nstruct S { a: i32, b: bool; }\nfn main() { let s = S { a: 1, b: true }; let _ = s.clone(); }\n",
        "pre_post_check.sal": b"module pp;\nfn clamp(x: i32) -> i32\nrequires x >= -10\nensures result >= 0\n{ if x < 0 { 0 } else { x } }\nfn main() { let _ = clamp(3); }\n",
    },
    "mir_lower": {
        "loop_sum.sal": b"module m;\nfn main() -> i32 { var s: i32 = 0; for i in 0..5 { s = s + i; } s }\n",
        "match_enum.sal": b"module e;\nenum E { A, B(i32) }\nfn main() -> i32 { match E::B(3) { E::A => 0, E::B(x) => x } }\n",
        "while_break.sal": b"module w;\nfn main() -> i32 { var i: i32 = 0; while i < 10 { if i == 4 { break; } i += 1; } i }\n",
        "array_index.sal": b"module ar;\nfn main() -> i32 { let a: [i32; 3] = [4, 5, 6]; a[1] + a[2] }\n",
        "raii_drop.sal": b"module rd;\nstruct R { id: i32; }\nfn main() -> i32 { let r = R { id: 7 }; r.id }\n",
        "defer_block.sal": b"module df;\nfn main() -> i32 { var x: i32 = 1; defer { x = 2; } x }\n",
    },
    "sal_json": {
        "obj.json": b'{"a":"hello","b":42,"arr":[1,2,3]}',
        "malformed.json": b'{"a":[1,2,',
        "nested_escape.json": b'{"a":"line\\n\\t\\"quote\\\\","b":-99,"arr":[{"k":true},null]}',
        "empty_obj.json": b"{}",
        "deep_arrays.json": b'{"arr":[[[[1,2]]],[[3]]],"b":0}',
        "bad_number.json": b'{"a":12e++3,"b":99999999999999999999999}',
    },
    "sal_hl7": {
        "adt_a01.hl7": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261218120000||ADT^A01|MSG001|P|2.5\rPID|1||P001||DOE^JANE\r",
        "orm_o01.hl7": b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261218120000||ORM^O01|MSG002|P|2.5\rPID|1||P002||KIM^MIN\rOBR|1||ACC-1|CT\r",
        "malformed_short.hl7": b"MSH|^~\\&",
        "escaped_text.hl7": b"MSH|^~\\&|A|B|C|D|20261218||MDM^T02|M3|P|2.5\rPID|1||P3||DOE\\F\\A\\S\\B\\T\\C\\R\\D\\E\\E\r",
        "bad_encoding_chars.hl7": b"PID|1||P001||DOE^JANE\r",
        "empty_fields.hl7": b"MSH|^~\\&|||||||ACK^A01|ID1|P|2.5\rMSA|AA|ID1|OK\r",
    },
    "sal_fhir": {
        "patient.json": b'{"resourceType":"Patient","id":"pat-1","gender":"female","birthDate":"1990-01-15","name":[{"use":"official","family":"Doe","given":["Jane"]}]}',
        "modifier_ext.json": b'{"resourceType":"Patient","id":"pat-2","modifierExtension":[{"url":"https://example.org/ext"}]}',
        "observation.json": b'{"resourceType":"Observation","id":"obs-1","status":"final"}',
        "bundle_entry.json": b'{"resourceType":"Bundle","id":"b-1","type":"transaction","entry":[{"resource":{"resourceType":"Patient","id":"p9"}}]}',
        "bad_id_date.json": b'{"resourceType":"Patient","id":"bad id!","birthDate":"2026-99-45"}',
        "invalid_json.json": b'{"resourceType":',
    },
    "sal_framing": {
        "mllp_wrapped.bin": b"\x0bMSH|^~\\&|A|B|C|D|2026||ADT^A01|1|P|2.5\x1c\r",
        "mllp_smuggle.bin": b"\x0bMSH|A\x0bINJECTED\x1c\r",
        "mllp_basic.txt": b"MSH|^~\\&|A|B|C|D|2026||ADT^A01|1|P|2.5",
        "mllp_empty.bin": b"\x0b\x1c\r",
        "mllp_double_eb.bin": b"\x0bMSH|1\x1c\rEXTRA\x1c\r",
        "mllp_trunc.bin": b"\x0bMSH|partial_without_eb",
    },
    "sal_http": {
        "post_cl.http": b"POST /fhir/R4/Patient HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\n\r\n{}",
        "chunked_te.http": b"POST /ingest HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
        "path_basic.txt": b"/fhir/R4/Patient?identifier=12345",
        "get_query.http": b"GET /healthz?verbose=1 HTTP/1.1\r\nHost: gw.local\r\nContent-Length: 0\r\n\r\n",
        "cl_te_conflict.http": b"POST /ingest HTTP/1.1\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "neg_cl.http": b"POST /ingest HTTP/1.1\r\nContent-Length: -5\r\n\r\nabc",
    },
    "diff_c99_framing": {
        "valid_hl7.bin": b"\x01MSH|^~\\&|HIS|HOSP|RIS|PACS|2026||ADT^A01|1|P|2.5",
        "invalid_vt.bin": b"\x04BAD\x0bPAYLOAD",
        "empty_payload.bin": b"\x01",
        "smuggle_eb.bin": b"\x01A\x1cB\rC",
        "truncated_hdr.bin": b"\x00",
        "utf8_hl7.bin": b"\x01MSH|^~\\&|A|B\rPID|1||P1||\xed\x95\x9c\xea\xb8\x80",
    },
    "diff_ast_mir": {
        "seed_norm.bin": b"\x2a\x03\x05\x01\x12\x34\x04\x02",
        "seed_trap.bin": b"\x10\x0f\x04\x03\xff\x01\x20\x05",
        "seed_zero_n.bin": b"\x00\x01\x00\x00\x00\x00\x00\x00",
        "seed_neg_a.bin": b"\xff\x81\x08\x02\xaa\x55\x0b\x03",
        "seed_branch_one.bin": b"\x50\x07\x04\x01\x0f\xf0\x03\x01",
        "seed_max_vals.bin": b"\xff\xfe\xff\xff\xff\xff\xff\xff",
    },
    "diff_mir_llvm": {
        "seed_norm.bin": b"\x2a\x03\x05\x01\x12\x34\x04\x02",
        "seed_neg.bin": b"\x05\x85\x07\x02\xab\xcd\x07\x03",
        "seed_arm0.bin": b"\x11\x02\x03\x00\x0f\x0e\x02\x00",
        "seed_arm1.bin": b"\x33\x89\x06\x01\x80\x40\x05\x01",
        "seed_zero_loop.bin": b"\x28\x01\x00\x03\x10\x20\x00\x04",
        "seed_trap_div0.bin": b"\x14\x02\x02\x01\x10\x20\x03\x06",
        "seed_trap_oob.bin": b"\x1e\x04\x03\x02\x30\x40\x09\x07",
        "seed_high_shift.bin": b"\x4f\x8e\x08\x03\xff\xff\x0b\x05",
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
