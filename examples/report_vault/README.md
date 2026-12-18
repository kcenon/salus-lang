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
# 1. 프로젝트 전체 검증 (정적 검사 + 요구사항 추적 + AST/MIR/네이티브 테스트 대조)
compiler/prototype/build/salus verify examples/report_vault/report_vault.salproj

# 2. 실제 파일시스템 발행 -> 재발행 거부(덮어쓰기 방지) -> 읽기 검증
rm -f /tmp/case_001.slvr
printf '/tmp/case_001.slvr\nREPORT|2026-12-10|CT-CHEST|NORMAL\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/publish_cli.sal
# 출력: published /tmp/case_001.slvr

printf '/tmp/case_001.slvr\nREPORT|OVERWRITE-ATTEMPT\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/publish_cli.sal
# 출력: publish-refused ... (기존 파일 보호)

printf '/tmp/case_001.slvr\n' \
  | compiler/prototype/build/salus run --engine mir examples/report_vault/verify_cli.sal
# 출력: verified REPORT|2026-12-10|CT-CHEST|NORMAL
```
