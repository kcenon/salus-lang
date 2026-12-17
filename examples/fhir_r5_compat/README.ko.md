# FHIR R4 vs R5 리소스 차이 및 버전 협상 경계 예제 (`#90`)

> **언어**: [English](README.md) | **한국어**

FHIR R4(`4.0.1`)와 R5(`5.0.0`) 간의 명시적 버전 협상, 대표 리소스(`MedicationRequest`, `DiagnosticReport`, `Observation`, `Patient`)의 스키마 차이, 기존 R4 수용(acceptance) 불변성 보존(무음 변환 금지), 그리고 `modifierExtension` 실패-닫힘(fail-closed) 차단을 Salus로 모델링하고, 3개 실행 엔진(AST, MIR, LLVM 네이티브)과 독립 Python 오라클(`tests/prototype/test_fhir_r5_acceptance.py`)에서 대조 검증하는 예제입니다.

## 구성 파일

- `fhir_r5_compat.salproj`: 프로젝트 진입점·테스트·요구사항 추적 설정
- `fhir_r5_compat.requirements.txt`: 요구사항 4건(`REQ-R5-01`..`04`) 및 위험 통제 4건(`RC-R5-*`)
- `r5/negotiate.sal`: `fhirVersion` 명시적 협상 및 미지원·불일치 버전 거부
- `r5/version_diff.sal`: 대표 리소스의 R4 vs R5 호환·비호환 판정 및 `modifierExtension` 차단
- `main.sal`: 9개 합성 시나리오 러너 및 4개 `#[test]` 검증 스위트

## 실행 및 검증

```bash
compiler/prototype/build/salus run examples/fhir_r5_compat/main.sal
compiler/prototype/build/salus verify examples/fhir_r5_compat/fhir_r5_compat.salproj
compiler/prototype/build/salus test examples/fhir_r5_compat/fhir_r5_compat.salproj
python3 tests/prototype/test_fhir_r5_acceptance.py
```

상세 재평가 기록은 [`docs/prereg/v1.2-fhir-r5-compat.md`](../../docs/prereg/v1.2-fhir-r5-compat.md)에 정리되어 있습니다.
