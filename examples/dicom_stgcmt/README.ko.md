# DICOM Storage Commitment 수용 검증 예제

> **언어**: [English](README.md) | **한국어**

DICOM Storage Commitment Push Model(`SOP Class 1.2.840.10008.1.20.1`, Well-Known Instance `1.2.840.10008.1.20.1.1`)을 위한 이슈 `#102`(`v1.1` 후보) 평가 프로젝트입니다.

## 모듈 구성

- `stgcmt/protocol.sal`: 인스턴스별 영속성 평가(`file_present && fsync_completed && checksum_valid`), DICOM Part 4 실패 사유 매핑(`0x0110`, `0x0112`, `0x0122`), `N-EVENT-REPORT` Event Type ID(`1` vs `2`), 모달리티 로컬 삭제 안전 게이트
- `stgcmt/recovery.sal`: 지연된 `N-EVENT-REPORT` 도착, 만료 재시도, 프로세스 재시작 복구, 중복 보고서 멱등성을 처리하는 저널 기반 트랜잭션 조정(reconciliation)
- `main.sal`: 6개 시나리오를 AST, MIR, LLVM 네이티브 3개 실행 엔진에서 동일하게 다루는 결정적 하니스
- `journal_cli.sal`: `salus.db` SQLite WAL 저널에 커밋 트랜잭션을 영속 저장하고 재시작 시 `ALLOW_ALL` / `HOLD` 게이트를 복구하는 네이티브 CLI

## 실행 명령

```sh
compiler/prototype/build/salus run examples/dicom_stgcmt/main.sal
compiler/prototype/build/salus verify examples/dicom_stgcmt/dicom_stgcmt.salproj
python3 -IB tests/dicom/test_stgcmt_acceptance.py
```
