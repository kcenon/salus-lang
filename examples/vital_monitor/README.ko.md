# 생체신호 조기경보 모니터 (`vital_monitor`)

> **언어**: [English](README.md) | **한국어**

병동·ICU 환자의 생체신호를 검증하고 NEWS2(National Early Warning Score 2) 스타일의 조기경보 점수와 대응 등급을 산출하는 다중 모듈 Salus 예제 프로젝트다.

## 다루는 Salus 기능

- **범위 타입**: `HeartRate = u16 in 0..=350`, `SpO2 = f32[%] in 0.0..=100.0`, `SystolicBp = u16 in 0..=300`으로 장치 측정 가능 범위를 타입으로 고정하고, 범위 밖 입력은 `Result`의 `Err`로 거절한다.
- **단위 수량과 온도 구분**: 체온은 온도점(`f64[Cel]`)과 온도 차이(`f64[K]`)를 구분하고 화씨(`as f64[[degF]]`)로 명시 환산한다. 혈압은 `f64[mm[Hg]]` 단위를 쓴다.
- **의료 코드 체계**: LOINC(`loinc!`), SNOMED CT(`snomed!`), KCD-9(`kcd!`) 리터럴의 철자와 체크 숫자를 컴파일 시점에 검증한다.
- **보호 값(PHI)과 감사 기록**: 환자 식별자는 `Phi::new(...)`로 감싸 평문 출력·로그 유출을 컴파일 타임(`E_PHI`)에 막고, 비식별 이벤트 코드만 `trace::audit`로 기록한다.
- **소유권과 소멸자(RAII)**: `MonitorSession` 소멸자(`~MonitorSession()`)로 세션 종료 감사 기록을 보장한다.
- **요구사항 추적성과 위험 통제**: `#[req]`, `#[risk_control]`, `#[verifies]`와 `vital_monitor.requirements.txt`를 `salus verify`로 대조한다.

## 파일 구성

- `vital_monitor.salproj`: 프로젝트 진입점, 검사 범위, 요구사항 파일 정의
- `vital_monitor.requirements.txt`: 추적 대상 요구사항 ID 5개
- `vitals/types.sal`: 범위 타입, 의료 코드 상수, 경보 등급 열거형 및 오류 타입
- `vitals/news2.sal`: 생체신호별 점수 계산, 체온 변화량(`f64[K]`), `pre`/`post` 계약
- `vitals/alert.sal`: 경보 등급 분류, PHI 비노출 감사 기록, `MonitorSession` RAII 가드
- `main.sal`: 예제 실행 흐름 및 세 실행기 대조용 `#[test]` 5건

## 실행과 검증

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/vital_monitor/main.sal
"$salus" run --engine mir examples/vital_monitor/main.sal
"$salus" verify examples/vital_monitor/vital_monitor.salproj
```
