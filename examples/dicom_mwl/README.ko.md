# DICOM Modality Worklist (MWL) 수용 검증 예제

> **언어**: [English](README.md) | **한국어**

DICOM Modality Worklist(`SOP Class 1.2.840.10008.5.1.4.31`)를 위한 이슈 `#97`(`v1.1` 후보) 평가 프로젝트입니다.

## 모듈 구성

- `mwl/worklist.sal`: Scheduled Procedure Step(`(0040,0100)`) 매칭 키(`Modality`, `ScheduledStationAETitle`, `SPS Start Date` 범위, `AccessionNumber`, `PatientID`, `PatientName` 접두사), 한국어 문자 집합 정책(`ISO_IR 192`, `ISO 2022 IR 149`), 무제한 와일드카드 및 빈 질의 가드
- `mwl/reconcile.sal`: RIS 워크리스트 항목과의 환자 대조(정확 일치, 동명이인 생년월일/ID 불일치 거부, 접수번호 누락 격리, 중복 오더 격리, 모달리티 불일치 거부, `Phi<str>` 경계)
- `main.sal`: 6개의 질의 케이스와 6개의 환자 대조 케이스를 AST, MIR, LLVM 네이티브 3개 실행 엔진에서 동일하게 실행하는 결정적 하니스

## 실행 명령

```sh
compiler/prototype/build/salus run examples/dicom_mwl/main.sal
compiler/prototype/build/salus verify examples/dicom_mwl/dicom_mwl.salproj
python3 -IB tests/dicom/test_mwl_acceptance.py
```
