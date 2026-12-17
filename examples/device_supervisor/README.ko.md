# 의료기기 Supervisor 및 장애 복구 (`device_supervisor`)

> **언어**: [English](README.md) | **한국어**

의료기기(주입 펌프·인공호흡기 센서)의 일시적 장애를 감시하고, 지정된 시간 구간(window) 내 재시작 한도를 초과하면 안전 모드로 격상(escalation)하는 Salus 다중 모듈 예제 프로젝트입니다.

## 시연하는 Salus 언어 기능

- **Supervisor 트리 (`task::supervise`)**: `task::supervise(max_restarts, window_ms, child, on_fail).await`로 자식 태스크의 패닉이나 assertion 실패를 포착하고, 지정된 시간 구간 내 재시작 한도 안에서 자동 복구하거나 한도 초과 시 `false`로 격상합니다.
- **불변 설정 공유 (`Arc<T>`)**: `Arc::new(...)`와 `.clone()`으로 여러 Supervisor 실행과 워커 사이에서 읽기 전용 설정을 소유권 복사 없이 안전하게 공유합니다.
- **원자적 카운터 (`AtomicI32`)**: 재시작 이후에도 유지되는 시도 횟수를 데이터 경합 없이 추적합니다.
- **RAII 안전 잠금 (`~DeviceLock`)**: 자식 태스크가 장애로 중단되더라도 실패 콜백(`on_fail`) 이후 소멸자가 결정적으로 실행되어 하드웨어 인터록을 해제합니다.
- **가상 시계 (`time::now`, `time::sleep_until`)**: 시간 구간 내 연쇄 장애(burst)와 구간 밖 간헐 장애(spaced)를 AST·MIR·LLVM 네이티브 3개 실행 엔진에서 동일하게 재현합니다.
- **감사 기록 & 추적성 (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: 모든 장애 알림을 감사 스트림에 남기고 요구사항 4건의 구현·테스트 연결을 검증합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `device_supervisor.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `device_supervisor.requirements.txt` | 요구사항 ID 4건 (`REQ-SUP-CONFIG`, `REQ-SUP-RECOVER`, `REQ-SUP-ESCALATE`, `REQ-SUP-AUDIT`) |
| `sup/config.sal` | `SupervisorConfig` 구조체, `Arc<SupervisorConfig>` 생성·계약 검증 |
| `sup/worker.sal` | RAII `DeviceLock` 소멸자와 3가지 장애 시나리오(일시 복구·연쇄 실패·간헐 복구) 워커 |
| `sup/policy.sal` | `task::supervise` 정책 러너 및 `trace::audit` 실패 콜백 |
| `main.sal` | 3가지 장애 시나리오 실행, 결과 요약 출력, `#[verifies]` 단위 테스트 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/device_supervisor/main.sal
compiler/prototype/build/salus run --engine mir examples/device_supervisor/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/device_supervisor

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/device_supervisor/device_supervisor.salproj
```
