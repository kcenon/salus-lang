# 임상 용어 코드 검증 및 컨셉 다형성 평가기 (`med_coding`)

> **언어**: [English](README.md) | **한국어**

외부 EMR/FHIR 메시지에서 유입된 LOINC·SNOMED CT·KCD-8·KCD-9 임상 용어 코드를 런타임에 검증하고, Salus의 `concept`·`impl` 제네릭 제약과 `#[derive(Clone)]` 자동 구현을 이용해 검사·진단·시술 항목을 동일한 인터페이스로 평가하는 다중 모듈 예제 프로젝트입니다.

## 시연하는 Salus 언어 기능

- **런타임 임상 용어 코드 검증 (`loinc::parse`, `snomed::parse`, `kcd8::parse`, `kcd9::parse`)**: 컴파일 타임 리터럴(`loinc!`)과 달리 외부 문자열을 체크 디지트(check digit)·형식 규칙으로 검증해 `Result<Code<...>, ...>`로 반환합니다.
- **문자 집합 검증 (`text::contains_only`)**: 원내 처방 식별자(Order ID)가 허용된 문자 집합(`0-9`, `A-Z`, `-`)으로만 이루어졌는지 검사합니다.
- **컨셉 기반 다형성 (`concept`, `impl`, `<T: ClinicalRecord>`)**: 서로 다른 임상 항목 구조체(`LabOrder`, `DiagnosisClaim`, `ProcedureClaim`)가 동일한 `ClinicalRecord` 컨셉을 구현하고, 제네릭 제약 함수를 통해 컴파일 타임 제네릭 특수화(monomorphization)로 안전하게 호출됩니다.
- **#[derive(Clone)] 자동 구현 기반 결정적 복제**: 원본 임상 항목을 변경하지 않고 감사 스냅샷으로 복제합니다.
- **감사 기록 & 추적성 (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: 검증 거부·승인 결과를 감사 스트림에 기록합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `med_coding.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `med_coding.requirements.txt` | 요구사항 ID 4건 (`REQ-COD-PARSE`, `REQ-COD-CONCEPT`, `REQ-COD-CLONE`, `REQ-COD-AUDIT`) |
| `coding/validator.sal` | LOINC·SNOMED·KCD-8·KCD-9 런타임 파싱 및 Order ID 문자 집합 검사 |
| `coding/protocol.sal` | `ClinicalRecord` 컨셉, 3종 구조체(`#[derive(Clone)]` 자동 구현), `impl`, 제네릭 평가 함수 |
| `coding/registry.sal` | 임상 항목 일괄 평가, 복제 스냅샷 비교, `trace::audit` 감사 기록 |
| `main.sal` | 정상·오류 코드 검증, 컨셉 다형성 출력, `#[verifies]` 단위 테스트 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/med_coding/main.sal
compiler/prototype/build/salus run --engine mir examples/med_coding/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/med_coding

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/med_coding/med_coding.salproj
```
