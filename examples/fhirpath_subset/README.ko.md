# FHIRPath IG 불변식 부분집합 평가기 예제 (`#94`)

> **언어**: [English](README.md) | **한국어**

FHIR R4 / KR Core IG 불변식(`obs-6`, `obs-7`, `kr-bp-2comp`, `vital-positive`)에 필요한 FHIRPath 2.0 부분집합의 3치 논리(three-valued logic) 및 빈 컬렉션 전파 의미론과 미지원 연산(`resolve()`, `memberOf()`, `repeat()`, `matches()` 등)의 실패-닫힘(fail-closed) 진단을 Salus로 모델링하고, 3개 실행 엔진(AST, MIR, LLVM 네이티브)과 독립 Python 오라클(`tests/prototype/test_fhirpath_acceptance.py`)에서 대조 검증하는 예제입니다.

## 구성 파일

- `fhirpath_subset.salproj`: 프로젝트 진입점·테스트·요구사항 추적 설정
- `fhirpath_subset.requirements.txt`: 요구사항 4건(`REQ-FP-01`..`04`) 및 위험 통제 4건(`RC-FP-*`)
- `fp/diagnostics.sal`: 지원/미지원 연산자 분류 및 평가 깊이 상한(`<= 16`) 검사
- `fp/evaluator.sal`: FHIRPath 3치 논리(`or`, `and`, `implies`), 빈 컬렉션 비교 전파, 대표 IG 불변식 평가
- `main.sal`: 10개 합성 시나리오 러너 및 4개 `#[test]` 검증 스위트

## 실행 및 검증

```bash
compiler/prototype/build/salus run examples/fhirpath_subset/main.sal
compiler/prototype/build/salus verify examples/fhirpath_subset/fhirpath_subset.salproj
compiler/prototype/build/salus test examples/fhirpath_subset/fhirpath_subset.salproj
python3 tests/prototype/test_fhirpath_acceptance.py
```

상세 재평가 기록은 [`docs/prereg/v1.2-fhirpath-subset.md`](../../docs/prereg/v1.2-fhirpath-subset.md)에 정리되어 있습니다.
