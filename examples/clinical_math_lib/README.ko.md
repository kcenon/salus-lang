# 임상 약동학·생체지표 라이브러리 패키지 (`clinical_math_lib`)

> **언어**: [English](README.md) | **한국어**

`main()` 없는 재사용 가능한 **라이브러리 전용 모듈(`--library`)**과 컴파일 타임에 검증되는 **UCUM 물리 단위**(`cm`, `kg`, `m2`, `mL/min`, `mg`, `h`, `mg/h`) 기반 **네이티브 대화형 REPL(`salus repl --engine native`)** 워크플로를 보여주는 예제 프로젝트입니다.

## 프로젝트 형태

- **형태**: 라이브러리 패키지 + 네이티브 REPL 워크플로
- **특징**:
  - `pk/*.sal`의 각 모듈은 `main()` 없이 `salus check --library`로 독립 검사됩니다.
  - 명시적 UCUM 단위 타입(`f64[cm]`, `f64[kg]`, `f64[m2]`, `f64[mL/min]`, `f64[mg]`, `f64[h]`, `f64[mg/h]`)으로 컴파일 시점에 차원 안전성을 보장합니다.
  - 순수 스칼라·단위 모듈 그래프이므로 macOS/Linux에서 `salus repl --engine native`로 컴파일해 즉시 함수를 호출할 수 있고, 수정 후 `:reload`로 함수 본문을 핫 리로드할 수 있습니다.
  - 모든 공개 함수에 `pre(...)` / `post(r: ...)` 계약과 IEC 62304 추적 태그를 적용했습니다.

## 구성 파일

- `clinical_math_lib.salproj` — 프로젝트 정의 및 요구사항 연결
- `clinical_math_lib.requirements.txt` — 요구사항 목록 (`REQ-PK-001`~`003`)
- `pk/bsa.sal` — 뉴턴법 제곱근, Mosteller 체표면적(`mosteller_bsa`), Devine 이상체중(`devine_ibw`)
- `pk/clearance.sal` — Cockcroft-Gault 크레아티닌 청소율(`cockcroft_gault`) 및 신기능 등급 판정(`renal_tier`)
- `pk/dosing.sal` — 반코마이신 부하 용량 상한(`3000 mg`) 및 신기능별 유지 주입 속도(`mg/h`)
- `demo.sal` — REPL/검증 진입점과 3개 단위 테스트

## 실행 및 검증

```sh
# 1. 라이브러리 모듈 독립 정적 검사
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/bsa.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/clearance.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/dosing.sal

# 2. REPL에서 라이브러리 모듈 직접 불러와 대화형 계산
printf 'mosteller_bsa(160.0[cm], 90.0[kg])\ndevine_ibw(177.8[cm], 0)\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/bsa.sal
printf 'cockcroft_gault(68.0, 72.0[kg], 1.0, 0)\nrenal_tier(20.0[mL/min])\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/clearance.sal
printf 'dosing::vancomycin_loading(70.0[kg])\nevaluate_patient_tier(50.0, 172.0[cm], 70.0[kg], 0.9, 0)\n:quit\n' \
  | compiler/prototype/build/salus repl --engine native examples/clinical_math_lib/demo.sal

# 3. 전체 프로젝트 검증 (추적 + AST/MIR/네이티브 테스트 대조)
compiler/prototype/build/salus verify examples/clinical_math_lib/clinical_math_lib.salproj
```
