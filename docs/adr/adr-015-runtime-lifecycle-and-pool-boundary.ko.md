# ADR-015: 중립 런타임 핸들 테이블, 프로세스 종료 정리 및 WorkerPool 역할 재정립

> **언어**: [English](adr-015-runtime-lifecycle-and-pool-boundary.md) | **한국어**

- **상태**: 채택됨 (Phase C 아키텍처 개선 — [#525](https://github.com/kcenon/salus-lang/issues/525))
- **일자**: 2026-12-21
- **추적 이슈**: [#525](https://github.com/kcenon/salus-lang/issues/525) · [#516](https://github.com/kcenon/salus-lang/issues/516)

## 배경

보수적 저장소 점검(`#525`)에서 독립 런타임 및 `salus.pool` 전반의 세 가지 아키텍처·수명 주기 결함이 확인되었습니다.

1. **독립 런타임의 `runtime/adapters/` 역의존**: `native_rt_pool.cpp`와 `native_rt_exec.cpp`가 `runtime/adapters/kcenon_handle_registry.hpp`를 포함하여, 외부 의존성 없는 독립 런타임 코어가 선택형 `kcenon` 어댑터 헤더에 결합되어 있었습니다.
2. **레지스트리 및 DICOM SCP 종료 누수**: `PoolRegistry`(`native_rt_pool.cpp`), `ExecRegistry`(`native_rt_exec.cpp`), `ServerRegistry`(`kcenon_pacs_bridge_adapter.cpp`)가 힙 싱글톤(`new ...`)을 해제하지 않아 프로세스 종료 시 워커/실행기 스레드가 join되지 않았습니다. C99 `pacs_bridge_shim.c` 역시 호출자가 `salus_rt_dimse_scp_stop`을 생략할 경우 SCP 수락 스레드와 소켓·TLS 자원이 정리되지 않은 채 종료되었습니다.
3. **`stdlib/salus/pool.sal` 역할 안내 및 RAII 메서드 부족**: 일반 애플리케이션 동시성(`task::scope`, `channel::bounded`, `s.spawn_parallel`)과의 역할 구분을 명확히 하고, `WorkerPool` RAII 구조체에 누락된 상태 조회·취소 메서드를 보완할 필요가 있었습니다.

## 결정

1. **중립 런타임 핸들 테이블 추출 (`runtime/abi/salus_rt_handle_table.hpp`)**:
   - `salus::rt::GenSlotTable<SlotT, kMaxSlots>`(`drain_locked()` 포함)를 `runtime/abi/salus_rt_handle_table.hpp`로 추출했습니다(순수 C 헤더 `runtime/abi/salus_rt_*.h`와 분리된 `.hpp` 사용).
   - `runtime/adapters/kcenon_handle_registry.hpp`는 `salus::kcenon_rt::GenSlotTable`을 `salus::rt::GenSlotTable`로 연결하는 전달 헤더로 축소하여 어댑터 및 `test_gen_slot_table.cpp` 호환성을 유지했습니다.
   - `compiler/prototype/runtime/native_rt_pool.cpp` 및 `native_rt_exec.cpp`가 `salus_rt_handle_table.hpp`를 직접 참조하도록 전환했습니다.

2. **프로세스 종료 시 결정적 레지스트리 및 SCP 스레드 정리**:
   - `native_rt_pool.cpp`와 `native_rt_exec.cpp`의 힙 누수 싱글톤을 `-Wglobal-constructors` 경고를 유발하지 않는 함수 지역 static 레지스트리(`PoolRegistry`, `ExecRegistry`)로 교체해 소멸자에서 남은 슬롯을 비우고 대기 작업을 취소하며 OS 스레드를 join합니다.
   - `stdlib/salus/pacs_bridge_shim.c`(`pthread_once` + `pacs_stop_all_servers_atexit`)와 `runtime/adapters/kcenon_pacs_bridge_adapter.cpp`(`~ServerRegistry` + `SSL_CTX_new` 이후 등록되는 `std::call_once`/`std::atexit`)에 일회성 종료 훅을 추가해 OpenSSL 정리 전 활성 DIMSE SCP 스레드·소켓·TLS 컨텍스트가 모두 해제되도록 했습니다.

3. **`salus.pool` 역할 재정립 및 RAII 완결**:
   - `salus.pool` 모듈 주석에 일반 애플리케이션 동시성에는 내장 구조적 동시성 프리미티브(`task::scope`, `channel::bounded`, `s.spawn_parallel`)를 권장하고, 우선순위 기반 네이티브 CPU 풀 제어 시 `WorkerPool`(`create_raii`)을 사용하도록 명시했습니다(초기 초안의 `salus.async`·`salus.sync`·`task_scope` 표기는 실제 구현된 내장 프리미티브 명칭에 맞게 정정).
   - 기존 C ABI 래퍼 함수를 유지하면서 `WorkerPool::{is_valid, backend_name, peak_active, claims, cancel_pending}` 메서드를 추가하고 `tests/prototype/test_rt_pool_abi.py` 및 `tests/prototype/test_rt_pacs_bridge_abi.py`에 종료 정리 회귀 테스트를 추가했습니다.

## 결과

- 독립 런타임 소스는 `runtime/abi/` 헤더와 표준 C++20에만 의존합니다.
- 워커 풀, 비동기 실행기, 또는 DIMSE SCP 서버를 명시적으로 닫지 않고 종료하더라도 스레드와 핸들이 새니타이저 환경에서 누수 없이 정리됩니다.

## 후속 갱신

- 이후 사용자 코루틴이 `CoroTasks`로 통합되면서 `native_rt_exec.cpp`와 `salus_rt_exec.h`는 [ADR-016](adr-016-async-executor-and-coro-runtime.ko.md)에서 정리되었습니다.
- 프로세스 종료 시 결정론적 레지스트리 해제와 `atexit` 드레인 정리는 6개 `kcenon` 어댑터 레지스트리와 독립 C99 shim 전반으로 확장되었습니다.
