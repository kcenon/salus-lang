# DICOM Modality Worklist (MWL) 수용 검증 예제

> **언어**: [English](README.md) | **한국어**

DICOM Modality Worklist(`SOP Class 1.2.840.10008.5.1.4.31`)를 위한 이슈 `#97`(`v1.1` 후보) 평가 프로젝트입니다.

## 모듈 구성

- `mwl/worklist.sal`: Scheduled Procedure Step(`(0040,0100)`) 매칭 키(`Modality`, `ScheduledStationAETitle`, `SPS Start Date` 범위, `AccessionNumber`, `PatientID`, `PatientName` 접두사), 한국어 문자 집합 정책(`ISO_IR 192`, `ISO 2022 IR 149`), 무제한 와일드카드 및 빈 질의 가드
- `mwl/reconcile.sal`: RIS 워크리스트 항목과의 환자 대조(정확 일치, 동명이인 생년월일/ID 불일치 거부, 접수번호 누락 격리, 중복 오더 격리, 모달리티 불일치 거부, `Phi<str>` 경계)
- `mwl/wire.sal`: `1.2.840.10008.5.1.4.31` Association 협상, `C-FIND-RQ`/`C-FIND-RSP` 명령·데이터셋 코덱, Explicit/Implicit VR Little Endian 환경의 확정·미정 길이 `(0040,0100)` 시퀀스 파싱, `ISO_IR 192` 및 `ISO 2022 IR 149` 한국어 코덱을 처리하는 순수 Salus PS3.8/PS3.7/PS3.5 와이어 스택(`REQ-MWL-WIRE`)
- `main.sal`: 6개의 질의 케이스와 6개의 환자 대조 케이스를 AST, MIR, LLVM 네이티브 3개 실행 엔진에서 동일하게 실행하는 결정적 하니스
- `mwl_scp.sal`: `0xA900`/`0xC001` fail-closed 상태 제어를 포함해 다중 질의 Association을 처리하는 루프백 MWL SCP(`ready <port>`)
- `mwl_scu.sal`: `explicit`, `implicit`, `both` 전송 구문 모드로 키워드 필터 `C-FIND-RQ`를 전송하는 루프백 MWL SCU

## 실행 명령

```sh
compiler/prototype/build/salus run examples/dicom_mwl/main.sal
compiler/prototype/build/salus verify examples/dicom_mwl/dicom_mwl.salproj
compiler/prototype/build/salus run --engine mir examples/dicom_mwl/mwl_scp.sal
python3 -IB tests/dicom/test_mwl_acceptance.py compiler/prototype/build/salus -v
```
