# ADR-016: Stackless Coroutine Runtime Standardization and Retirement of `salus_rt_exec_*`

> **Language**: **English** | [한국어](adr-016-async-executor-and-coro-runtime.ko.md)

- **Status**: Accepted (Phase C Architecture Remediation — [#524](https://github.com/kcenon/salus-lang/issues/524))
- **Date**: 2026-12-21
- **Tracking**: [#524](https://github.com/kcenon/salus-lang/issues/524)

## Context

Prior to Phase C remediation (`#524`), the runtime layer exposed two separate async task execution mechanisms:

1. **Active compiler-wired runtime (`CoroTasks`, `Scheduler`, `IoReactor`)**: Compiler-emitted stackless coroutine state machines (`emit_coro_frame_and_ctor` / `emit_coro_task_callback` in `mir_llvm.cpp`) executed natively through `CoroTasks::run` (`task_runtime.cpp`), cooperative `Scheduler` (`scheduler.cpp`), `IoReactor` readiness multiplexing (`io_reactor.cpp`), and `CpuJobPool` (`cpu_job_pool.cpp`) for `task::spawn_parallel`.
2. **Unwired C ABI shim (`salus_rt_exec_*`)**: `runtime/abi/salus_rt_exec.h`, `compiler/prototype/runtime/native_rt_exec.cpp`, and the executor section of `runtime/adapters/kcenon_thread_pool.cpp` defined a separate C executor API (`salus_rt_exec_{create,destroy,spawn_local,spawn_send,run_until_idle,...}`).

A repository-wide code audit confirmed that **zero compiler codegen paths, stdlib modules, or native runtime call sites wired `salus_rt_exec_*`**: all async `.sal` programs compile exclusively to `CoroTasks` + `Scheduler` + `IoReactor`, while bounded CPU worker offloading uses `salus_rt_pool_*` (`runtime/abi/salus_rt_pool.h`). Maintaining a second uncalled executor implementation and ABI header created dead C/C++ surface area, duplicate adapter code, and misleading header counts without production value.

## Decision

1. **Standardize async execution on `CoroTasks` + `Scheduler` + `IoReactor`**:
   - Compiler-emitted stackless coroutines remain driven cooperatively on the single-worker `CoroTasks` scheduler (`task_runtime.cpp` + `scheduler.cpp`) with OS socket/pipe readiness multiplexed by `IoReactor` (`io_reactor.cpp`) and blocking DNS offloaded cleanly via `ConnectAddrAsyncOp`'s bounded resolver pool (`live_io.cpp`).
   - Explicit prioritized native CPU job offloading remains behind `runtime/abi/salus_rt_pool.h` (`native_rt_pool.cpp` / `kcenon_thread_pool.cpp`).
2. **Retire `salus_rt_exec_*`**:
   - Remove `runtime/abi/salus_rt_exec.h`, `compiler/prototype/runtime/native_rt_exec.cpp`, and the `salus_rt_exec_*` implementation from `runtime/adapters/kcenon_thread_pool.cpp`, `compiler/prototype/Makefile`, and `compiler/prototype/CMakeLists.txt`.
   - Update runtime ABI documentation and `tools/doccheck/parity.py` alignment from **9** to **8** flat C ABI headers (`salus_rt_{bytes,db,ksx1001,net,observability,pacs,pool,sha256}.h`).
   - Retain `StackTasks::run` strictly as a legacy compatibility path for direct C++ harness tests (`tests/g2/cpu_job_pool.cpp`) while `native_tasks.cpp` uses `CoroTasks` for all Salus coroutine entry points.

## Consequences

- Eliminates dead unwired executor code (`native_rt_exec.cpp`, `salus_rt_exec.h`, and 670 lines of unwired executor logic in `kcenon_thread_pool.cpp`).
- Reduces the C ABI header contract surface from 9 headers to 8 (`23` runtime core `.cpp` files in `libsalus_rt.a`).
- Keeps `salus_rt_pool_*` (`stdlib/salus/pool.sal` and `WorkerPool`) and `kcenon::thread` pool live-linking intact.

## Subsequent Updates

- `runtime/abi/salus_rt_crypto.h` was subsequently added for built-in cryptography primitives (`stdlib/salus/crypto.sal`), bringing the active flat C ABI contract surface to **9** `salus_rt_*.h` headers (plus the C++ header-only `salus_rt_handle_table.hpp` in `runtime/abi/`).
