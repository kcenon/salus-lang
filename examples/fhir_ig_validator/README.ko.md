# FHIR R4 기본 구조 검증 vs IG 프로파일 검증 수용 예제

> **언어**: [English](README.md) | **한국어**

이슈 `#95`(`v1.1` 후보) 평가 프로젝트로, 기본 FHIR R4 구조 검증과 KR Core / US Core Implementation Guide(IG) 프로파일 검증 간의 명확한 책임 경계를 시연합니다.

## 모듈

- `ig/r4_base.sal`: 기본 FHIR R4 구조 검사(`resourceType`, 필수 Observation `status`/`code`, 행정 성별 값 집합)와 미지원 `modifierExtension`에 대한 실패-닫힘(fail-closed) 거부(`RC-FHIR-MODIFIER-EXT`)를 수행합니다.
- `ig/profile.sal`: KR Core Patient(`1..*` identifier/name, `1..1` gender, KR 식별자 시스템 바인딩) 및 KR Core Vital Signs(`observation-category` + `http://loinc.org` 바인딩, `1..1` subject 및 `effectiveDateTime`) 검사를 수행하며, `BASE_PASS_PROFILE_FAIL`을 `BASE_FAIL` 및 `MODEXT_REJECTED`와 명시적으로 구분합니다.
- `main.sal`: AST, MIR, LLVM 네이티브 3개 실행 엔진에서 6개 쌍의 케이스를 동일하게 검증하는 결정적 테스트 하니스입니다.

## 명령어

```sh
compiler/prototype/build/salus run examples/fhir_ig_validator/main.sal
compiler/prototype/build/salus verify examples/fhir_ig_validator/fhir_ig_validator.salproj
python3 -IB tests/prototype/test_fhir_ig_acceptance.py
```
