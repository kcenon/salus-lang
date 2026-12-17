# DICOM MPPS (Modality Performed Procedure Step) 예제 (`#99`)

> **언어**: [English](README.md) | **한국어**

DICOM PS3.4 Appendix F(SOP Class `1.2.840.10008.3.1.2.3.3`)의 `N-CREATE` / `N-SET` 수행 단계 상태 전이, 중복·순서 오류 처리, 종결 상태 불변성, 완료·중단 게이트를 Salus로 모델링하고, 3개 실행 엔진(AST, MIR, LLVM 네이티브)과 독립 Python 오라클(`tests/dicom/test_mpps_acceptance.py`)에서 대조 검증하는 예제입니다.

## 구성 파일

- `dicom_mpps.salproj`: 프로젝트 진입점·테스트·요구사항 추적 설정
- `dicom_mpps.requirements.txt`: 요구사항 4건(`REQ-MPPS-01`..`04`) 및 위험 통제 4건(`RC-MPPS-*`)
- `mpps/state_machine.sal`: `N-CREATE` / `N-SET` 전이 평가 및 상태 갱신 순수 함수
- `mpps/audit.sal`: `Phi<str>` 비노출 경계를 유지하는 감사 기록기
- `main.sal`: 9개 합성 시나리오 러너 및 4개 `#[test]` 검증 스위트

## 실행 및 검증

```bash
compiler/prototype/build/salus run examples/dicom_mpps/main.sal
compiler/prototype/build/salus verify examples/dicom_mpps/dicom_mpps.salproj
compiler/prototype/build/salus test examples/dicom_mpps/dicom_mpps.salproj
python3 tests/dicom/test_mpps_acceptance.py
```

상세 재평가 기록은 [`docs/prereg/v1.2-dicom-mpps.md`](../../docs/prereg/v1.2-dicom-mpps.md)에 정리되어 있습니다.
