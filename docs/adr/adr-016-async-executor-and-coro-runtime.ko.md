# ADR-016: 스택리스 코루틴 런타임 표준화 및 `salus_rt_exec_*` 폐기

> **Language**: [English](adr-016-async-executor-and-coro-runtime.md) | **한국어**

- **상태**: 채택됨 (Phase C 아키텍처 개선 — [#524](https://github.com/kcenon/salus-lang/issues/524))
- **일자**: 2026-12-21
- **추적 이슈**: [#524](https://github.com/kcenon/salus-lang/issues/524)

## 배경

Phase C 아키텍처 점검(`#524`) 이전까지 Salus 런타임 계층에는 두 가지 비동기 태스크 실행 경로가 공존했습니다:

1. **컴파일러가 실제로 연결하는 async 런타임(`CoroTasks`, `Scheduler`, `IoReactor`)**: LLVM 백엔드(`mir_llvm.cpp`의 `emit_coro_frame_and_ctor`·`emit_coro_task_callback`)가 생성하는 스택리스(stackless) 코루틴 상태 머신이 `CoroTasks::run`(`task_runtime.cpp`), 협력적 `Scheduler`(`scheduler.cpp`), `IoReactor` I/O 다중화(`io_reactor.cpp`), 그리고 `task::spawn_parallel`용 `CpuJobPool`(`cpu_job_pool.cpp`)을 통해 실행됩니다.
2. **미연결 C ABI shim (`salus_rt_exec_*`)**: `runtime/abi/salus_rt_exec.h`, `compiler/prototype/runtime/native_rt_exec.cpp` 및 `runtime/adapters/kcenon_thread_pool.cpp`의 `salus_rt_exec_*` 구현부가 별도의 C 비동기 작업 큐 API(`salus_rt_exec_{create,destroy,spawn_local,spawn_send,run_until_idle,...}`)를 노출하고 있었습니다.

저장소 전체 감사 결과 **컴파일러 코드 생성기, 표준 라이브러리, 네이티브 런타임 어디에서도 `salus_rt_exec_*`를 호출하지 않았습니다**. 모든 Salus 비동기 프로그램은 `CoroTasks` + `Scheduler` + `IoReactor`로 컴파일·실행되며, 우선순위 기반 CPU 작업 풀은 `salus_rt_pool_*`(`runtime/abi/salus_rt_pool.h`)를 사용합니다. 호출되지 않는 두 번째 비동기 API와 어댑터 코드는 유지보수 부담과 불필요한 ABI 표면만 늘리는 중복 자산이었습니다.

## 결정

1. **비동기 실행을 `CoroTasks` + `Scheduler` + `IoReactor`로 표준화**:
   - 컴파일러가 생성하는 스택리스 코루틴은 단일 워커 협력형 `CoroTasks` 스케줄러(`task_runtime.cpp`, `scheduler.cpp`)에서 실행하며, 소켓·파이프 I/O는 `IoReactor`(`io_reactor.cpp`)로 다중화하고 호스트명 DNS 조회는 `ConnectAddrAsyncOp`의 제한된 스레드 풀(`live_io.cpp`)로 비블로킹 처리합니다.
   - 명시적 우선순위 기반 네이티브 CPU 작업 오프로딩은 `runtime/abi/salus_rt_pool.h`(`native_rt_pool.cpp` / `kcenon_thread_pool.cpp`)를 계속 사용합니다.
2. **`salus_rt_exec_*` API 및 미연결 코드 폐기**:
   - `runtime/abi/salus_rt_exec.h`, `compiler/prototype/runtime/native_rt_exec.cpp`를 삭제하고 `runtime/adapters/kcenon_thread_pool.cpp`, `compiler/prototype/Makefile`, `compiler/prototype/CMakeLists.txt`에서 `salus_rt_exec_*` 구현을 제거합니다.
   - 런타임 ABI 문서와 `tools/doccheck/parity.py` 정합성 기준의 flat C ABI 헤더 수를 **9종 → 8종**(`salus_rt_{bytes,db,ksx1001,net,observability,pacs,pool,sha256}.h`)으로 갱신합니다.
   - `StackTasks::run`은 C++ 하니스 회귀 테스트(`tests/g2/cpu_job_pool.cpp`) 호환 경로로만 남기며, 모든 Salus 코루틴 진입점은 `CoroTasks`를 사용합니다.

## 결과

- 미연결 dead code(`native_rt_exec.cpp`, `salus_rt_exec.h` 및 `kcenon_thread_pool.cpp` 내 670줄의 미사용 executor 구현)가 제거되었습니다.
- flat C ABI 헤더 수가 9종에서 8종으로 축소되었고, `libsalus_rt.a` 런타임 코어 `.cpp` 소스 수도 24개에서 23개로 단순화되었습니다.
- `salus_rt_pool_*`(`stdlib/salus/pool.sal`, `WorkerPool`) 및 `kcenon::thread` 풀 live-link 지원은 그대로 유지됩니다.

## 후속 갱신

- 이후 내장 암호 프리미티브(`stdlib/salus/crypto.sal`)용 `runtime/abi/salus_rt_crypto.h`가 추가되어 현재 활성 flat C ABI 계약 표면은 `salus_rt_*.h` **9종**(및 헤더 전용 C++ `runtime/abi/salus_rt_handle_table.hpp`)입니다.
