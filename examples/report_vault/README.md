# Atomic File Publishing & Integrity-Verified Report Vault (`report_vault`)

> **Language**: **English** | [한국어](README.ko.md)

A Salus example project structured as a filesystem pipeline for **atomic new-file publishing (`file::publish_new`)** and **read/integrity verification (`file::read`)**.
It protects immutable clinical reading reports with `create-new` semantics that never overwrite an existing file.

## Project Structure

- **Type**: Filesystem artifact publishing/verification pipeline (`main.sal` + `publish_cli.sal` + `verify_cli.sal`)
- **Binary Format (`SLVR` v2)**: 4-byte magic (`"SLVR"`) + 1-byte version (`2`) + 2-byte big-endian length + payload + 4-byte big-endian IEEE CRC-32

## Files

- `report_vault.salproj` — Project definition and requirement linkage
- `report_vault.requirements.txt` — Requirement list (`REQ-VLT-001`–`003`)
- `vault/checksum.sal` — IEEE 802.3 CRC-32 integrity calculation
- `vault/format.sal` — SLVR v2 envelope encoder/decoder and bit/swap/canceling/truncation tamper detection
- `vault/storage.sal` — Atomic publishing with `file::publish_new` and verified loader with `file::read`
- `main.sal` — In-memory serialization and tamper-detection demo plus 3 unit tests
- `publish_cli.sal` — CLI that publishes a new SLVR file to disk
- `verify_cli.sal` — CLI that reads an SLVR file from disk and verifies its integrity

## Running and Verification

```sh
# 1. Verify the full project (static check + traceability + AST/MIR/native test parity)
compiler/prototype/build/salus verify examples/report_vault/report_vault.salproj

# 2. Publish to real filesystem -> reject re-publish (overwrite protection) -> read and verify
rm -f /tmp/case_001.slvr
printf '/tmp/case_001.slvr\nREPORT|2026-12-10|CT-CHEST|NORMAL\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/publish_cli.sal
# Output: published /tmp/case_001.slvr

printf '/tmp/case_001.slvr\nREPORT|OVERWRITE-ATTEMPT\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/publish_cli.sal
# Output: publish-refused ... (existing file protected)

printf '/tmp/case_001.slvr\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/verify_cli.sal
# Output: verified REPORT|2026-12-10|CT-CHEST|NORMAL
```
