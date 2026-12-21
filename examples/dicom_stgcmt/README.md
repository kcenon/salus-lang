# DICOM Storage Commitment Acceptance Example

> **Language**: **English** | [한국어](README.ko.md)

Issue `#102` (`v1.1` candidate) evaluation project for DICOM Storage Commitment
Push Model (`SOP Class 1.2.840.10008.1.20.1`, Well-Known Instance
`1.2.840.10008.1.20.1.1`).

## Modules

- `stgcmt/protocol.sal`: Per-instance durable evaluation (`file_present &&
  fsync_completed && checksum_valid`), DICOM Part 4 failure reason mapping
  (`0x0110`, `0x0112`, `0x0122`), `N-EVENT-REPORT` Event Type ID (`1` vs `2`),
  and modality local-deletion safety gate.
- `stgcmt/recovery.sal`: Journal-backed transaction reconciliation for delayed
  `N-EVENT-REPORT` arrival, expiration retry, process restart recovery, and
  duplicate report idempotency.
- `stgcmt/wire.sal`: Pure-Salus PS3.8/PS3.7/PS3.4 Storage Commitment wire stack
  (`N-ACTION-RQ/RSP`, `N-EVENT-REPORT-RQ/RSP`, `0x54` SCP/SCU Role Selection,
  Explicit/Implicit VR Little Endian and definite/undefined-length SQ codecs,
  real POSIX `file::publish_new` / `file::write` `fsync` + Adler-32 archive
  durability, and persistent SCP/SCU journal recovery, `REQ-STGCMT-WIRE`).
- `main.sal`: Deterministic harness covering 6 scenarios identically across
  AST, MIR, and LLVM native engines.
- `journal_cli.sal`: Native SQLite WAL (`salus.db`) commit/recover CLI that
  persists commitment transactions and enforces `ALLOW_ALL` / `HOLD` on restart.
- `stgcmt_scp.sal`: Storage Commitment SCP and durable publisher CLI (`publish`,
  `serve_same`, `serve_async`, `notify`) with real `fsync` receipts and fail-closed
  `0x0112`/`0x0115`/`0x0118`/`0x0120`/`0x0123` DIMSE-N error enforcement.
- `stgcmt_scu.sal`: Storage Commitment SCU and reverse-association listener CLI
  (`same`, `request`, `listen`) enforcing SCP/SCU role selection, restart recovery,
  duplicate idempotency, expiry retry guards, and per-instance delete gates.

## Commands

```sh
compiler/prototype/build/salus run examples/dicom_stgcmt/main.sal
compiler/prototype/build/salus verify examples/dicom_stgcmt/dicom_stgcmt.salproj
python3 -IB tests/dicom/test_stgcmt_acceptance.py compiler/prototype/build/salus -v
```
