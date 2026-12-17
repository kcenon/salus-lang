# 스마트 주입 펌프 상태 머신 및 약물 용량 가드레일 (`infusion_pump`)

> **언어**: [English](README.md) | **한국어**

체중 기반 약물 용량 계산에 Salus의 복합 UCUM 물리 단위(`kg`, `mg`, `mL`, `h`, `mg/mL`, `mL/h`, `mg/h`, `mg/kg`)를 적용하고, DERS(Dose Error Reduction System) 연성·경성 한도 가드레일과 exhaustive `match` 상태 머신으로 허용되지 않은 상태 전이를 차단하는 다중 모듈 예제 프로젝트입니다.

## 시연하는 Salus 언어 기능

- **복합 UCUM 차원 연산 (`f64[kg]`, `f64[mg/kg]`, `f64[mg/mL]`, `f64[mL/h]`, `f64[mg/h]`, `f64[h]`)**: 체중 × 단위 체중당 용량 → 총 용량(`mg`), 총 용량 ÷ 농도(`mg/mL`) → 주입 부피(`mL`), 주입 부피 ÷ 시간(`h`) → 유속(`mL/h`)을 컴파일 타임 차원 검사로 검증합니다.
- **DERS 용량 가드레일 (`GuardVerdict`)**: 약물 라이브러리의 연성 한도(Soft Limit: 경고 후 진행 가능)와 경성 한도(Hard Limit: 주입 시작 원천 차단)를 판정합니다.
- **명시적 상태 머신 (`PumpState`, `PumpCommand`, `Result<PumpState, TransitionError>`)**: `Idle → Primed → Infusing ↔ Paused / Alarmed → Stopped` 전이표를 exhaustive `match`로 구현해, 프라이밍 없이 주입을 시작하거나 알람 상태에서 무단으로 재개하는 등 허용되지 않은 전이를 오류 값으로 거부합니다.
- **RAII 안전 클램프 (`~ValveClamp`) & 감사 스트림 (`trace::audit`)**: 주입 세션 종료 시 밸브 클램프를 결정적으로 닫고, 모든 상태 전이와 경성 한도 차단을 감사 스트림에 기록합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `infusion_pump.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `infusion_pump.requirements.txt` | 요구사항 ID 4건 (`REQ-PUMP-DOSE`, `REQ-PUMP-GUARD`, `REQ-PUMP-STATE`, `REQ-PUMP-AUDIT`) |
| `pump/dosing.sal` | 복합 UCUM 단위 용량·유속 계산 및 DERS 연성/경성 한도 분류 |
| `pump/state.sal` | 6-상태 펌프 상태 머신 전이표 및 허용되지 않은 전이 오류 열거형 |
| `pump/controller.sal` | 가드레일 연동 주입 시작 제어, RAII `ValveClamp`, `trace::audit` 감사 기록 |
| `main.sal` | 정상 주입·연성 경고·경성 차단·허용되지 않은 전이 시나리오 및 `#[verifies]` 단위 테스트 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/infusion_pump/main.sal
compiler/prototype/build/salus run --engine mir examples/infusion_pump/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/infusion_pump

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/infusion_pump/infusion_pump.salproj
```
