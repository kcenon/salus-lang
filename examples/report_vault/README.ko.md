# 원자적 파일 발행·무결성 검증 리포트 보관함 (`report_vault`)

> **언어**: [English](README.md) | **한국어**

실제 파일시스템의 **원자적 신규 파일 발행**(`file::publish_new`)과 **읽기·무결성 검증**(`file::read`) 파이프라인 형태로 구성한 Salus 예제 프로젝트입니다.
덮어쓰기 방지(non-overwriting) `create-new` 의미론을 적용해 기존 불변(immutable) 임상 판독 리포트가 덮어쓰이지 않도록 보호합니다.

## 프로젝트 형태

- **형태**: 파일시스템 아티팩트 발행/검증 파이프라인 (`main.sal` + `publish_cli.sal` + `verify_cli.sal`)
- **바이너리 포맷 (`SLVR` v2)**: 4바이트 매직(`"SLVR"`) + 1바이트 버전(`2`) + 2바이트 빅엔디안(big-endian) 길이 + 본문 + 4바이트 빅엔디안(big-endian) IEEE CRC-32

## 구성 파일

- `report_vault.salproj` — 프로젝트 정의 및 요구사항 연결
- `report_vault.requirements.txt` — 요구사항 목록 (`REQ-VLT-001`~`003`)
- `vault/checksum.sal` — IEEE 802.3 CRC-32 무결성 계산
- `vault/format.sal` — SLVR v2 봉투(envelope) 인코더/디코더 및 비트·교환·상쇄·잘림 변조 탐지
- `vault/storage.sal` — `file::publish_new` 덮어쓰기 방지(non-overwriting) 원자적 발행 및 `file::read` 검증 로더
- `main.sal` — 인메모리 직렬화·변조 탐지 데모와 3개 단위 테스트
- `publish_cli.sal` — 실제 디스크에 SLVR 파일을 신규 발행하는 CLI
- `verify_cli.sal` — 실제 디스크에서 SLVR 파일을 읽어 무결성을 검증하는 CLI

## 실행 및 검증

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
