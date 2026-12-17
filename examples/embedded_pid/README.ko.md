# 런타임 없는 임베디드 PID 온도 제어 커널 (`embedded_pid`)

> **언어**: [English](README.md) | **한국어**

`libsalus_rt.a` 런타임 아카이브 없이 독립 링크되는 **런타임 없는(freestanding) LLVM IR** 형태의 Salus 예제 프로젝트입니다.
신생아 인큐베이터 및 혈액가온기의 폐루프 PID 온도 제어기와 비상 과온 차단(over-temperature cutoff) 로직을 순수 스칼라 연산만으로 구성합니다.

## 프로젝트 형태

- **형태**: 런타임 없는(freestanding) 임베디드 제어 커널(`salus emit-llvm --no-salus-runtime`) + 다중 모듈 PID 검증 스위트
- **특징**: `standalone_cutoff.sal`은 `io::println`, `trace::audit`, 태스크, 런타임 패닉이 전혀 없어 `libsalus_rt.a` 없이 `emit-llvm --no-salus-runtime`으로 직접 링크되며, `main.sal`은 4틱 PID 폐루프 불변식을 검증하고 `pid-cycle ticks=4 overtemp-cutoff=true recovery=true status=0`을 출력합니다.

## 구성 파일

- `embedded_pid.salproj` — 프로젝트 진입점, 검사 범위, 요구사항 목록 정의
- `embedded_pid.requirements.txt` — 추적 요구사항(`REQ-PID-001`~`003`)
- `pid/gains.sal` — 인큐베이터/혈액가온기 PID 계수(gain) 및 과온 차단 임계값
- `pid/clamp.sal` — 듀티율 클램핑(saturation), 안티-와인드업(anti-windup) 적분 클램핑, 비상 과온 차단
- `pid/step.sal` — 이산 시간 PID 1스텝 상태 전이 함수
- `main.sal` — 다중 모듈 4틱 폐루프 시뮬레이션 진입점(`pid-cycle ... status=0` 출력) 및 4개 단위 테스트
- `standalone_cutoff.sal` — `libsalus_rt.a` 없이 단독 링크되는 런타임 없는(`--no-salus-runtime`) 3중 서미스터 과온 차단 워치독 커널

## 실행 및 검증

```sh
# 1. 프로젝트 전체 검증 (정적 검사 + 요구사항 추적 + AST/MIR/네이티브 테스트 대조)
compiler/prototype/build/salus verify examples/embedded_pid/embedded_pid.salproj

# 2. 런타임 없는 독립 LLVM IR 생성 및 libsalus_rt.a 없이 직접 링크
compiler/prototype/build/salus emit-llvm --no-salus-runtime examples/embedded_pid/standalone_cutoff.sal > /tmp/cutoff.ll
clang++ -Wno-override-module /tmp/cutoff.ll -o /tmp/cutoff && /tmp/cutoff

# 3. 세 엔진 실행 확인
compiler/prototype/build/salus run examples/embedded_pid/main.sal
compiler/prototype/build/salus run --engine mir examples/embedded_pid/main.sal
compiler/prototype/build/salus run examples/embedded_pid/standalone_cutoff.sal
```
