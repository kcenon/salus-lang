# 임상병리 검체 분석 파이프라인 (`lab_pipeline`)

> **언어**: [English](README.md) | **한국어**

검체 배치(batch)의 시약 희석 농도를 계산하고, 측정값 컬렉션(`Vec<i32>`)에서 이상치를 걸러내며, 파이프 연산자(`|>`)와 선택 값(`T?`)으로 품질 요약을 생성하는 다중 모듈 Salus 예제 프로젝트다.

## 다루는 Salus 기능

- **단일 타입 인자 제네릭 구조체**: `Tagged<T>`로 검사 결과와 배치 번호를 묶고 동기 수신자 메서드로 읽는다.
- **동적 컬렉션 `Vec<T>`와 클로저**: `Vec::<i32>::new()`, `push`, `len`, 첨자 읽기 `v[i]`, 공유 순회 `for x in &v`, 조건 필터링 `retain(|x| ...)`, 원소 제거 `remove(i)`를 사용한다.
- **파이프 연산자(`|>`)와 기본값/이름 있는 인자**: 수치 보정 단계를 `raw |> adjust_offset(offset: 2) |> scale_value(factor: 2)`처럼 읽기 쉽게 연결한다.
- **`constexpr fn`과 모듈 `const`**: 기준 임계값을 컴파일 타임 상수로 계산한다.
- **구조체 갱신 리터럴과 메서드 수신자**: `Specimen { urgent: true, ..base }`, `&self`, `&mut self`, 소유권을 소비하는 `self` 메서드를 구분해 사용한다.
- **튜플과 선택 값(`T?`)**: `(i32, i32)` 튜플 반환·분해, `Option<i32>`(`i32?`), `??`, `?.` 체이닝을 사용한다.
- **질량·부피 단위 수량**: `f64[mg]`, `f64[g]`, `mcg`(`ug` 별칭), `f64[mL]`, `f64[L]`, 파생 농도 단위 `f64[mg/mL]`를 명시 환산(`as`)으로 계산한다.

## 파일 구성

- `lab_pipeline.salproj`: 프로젝트 설정 파일
- `lab_pipeline.requirements.txt`: 요구사항 추적 ID 4건
- `lab/sample.sal`: `Specimen` 구조체(연관 함수, `&self`/`&mut self`/`self` 메서드), `Tagged<T>` 제네릭 구조체, 희석 농도 계산
- `lab/analyzer.sal`: `constexpr fn`, 파이프 기반 보정 함수, `Vec<i32>` 품질 필터(`retain`/`remove`), 튜플 집계
- `lab/report.sal`: 선택 값(`T?`, `??`, `?.`)을 활용한 배치 요약 보고서 생성
- `main.sal`: 실행 진입점과 세 실행기 대조용 `#[test]` 4건

## 실행과 검증

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/lab_pipeline/main.sal
"$salus" run --engine mir examples/lab_pipeline/main.sal
"$salus" verify examples/lab_pipeline/lab_pipeline.salproj
```
