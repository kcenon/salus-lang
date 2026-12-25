# ADR-015: Neutral Runtime Handle Table, Process-Exit Teardown, and WorkerPool Repositioning

> **Language**: **English** | [한국어](adr-015-runtime-lifecycle-and-pool-boundary.ko.md)

- **Status**: Accepted (Phase C Architecture Remediation — [#525](https://github.com/kcenon/salus-lang/issues/525))
- **Date**: 2026-12-21
- **Tracking**: [#525](https://github.com/kcenon/salus-lang/issues/525) · [#516](https://github.com/kcenon/salus-lang/issues/516)

## Context

Conservative repository review (`#525`) identified three architectural and lifecycle defects across the standalone runtime and `salus.pool`:

1. **Standalone runtime coupling to `runtime/adapters/`**: `native_rt_pool.cpp` and `native_rt_exec.cpp` included `runtime/adapters/kcenon_handle_registry.hpp`, coupling the zero-external-dependency standalone runtime directly to opt-in `kcenon` adapter headers.
2. **Process-exit leaks in native registries and DICOM SCP threads**: `PoolRegistry` (`native_rt_pool.cpp`), `ExecRegistry` (`native_rt_exec.cpp`), and `ServerRegistry` (`kcenon_pacs_bridge_adapter.cpp`) allocated leaked heap singletons (`new ...`), leaving active worker/executor threads unjoined on process exit. Likewise, `stdlib/salus/pacs_bridge_shim.c` spawned detached-like `pthread` SCP accept loops without an `atexit` drain/join hook when callers omitted `salus_rt_dimse_scp_stop`.
3. **`stdlib/salus/pool.sal` positioning and RAII gaps**: Application guidance needed clear repositioning toward built-in structured concurrency (`task::scope`, `channel::bounded`, `s.spawn_parallel`) while completing RAII wrapper methods (`is_valid`, `backend_name`, `peak_active`, `claims`, `cancel_pending`) on `WorkerPool`.

## Decision

1. **Neutral C ABI Runtime Handle Table (`runtime/abi/salus_rt_handle_table.hpp`)**:
   - Extracted `salus::rt::GenSlotTable<SlotT, kMaxSlots>` (with `drain_locked()`) into `runtime/abi/salus_rt_handle_table.hpp` (using `.hpp` outside the pure-C `salus_rt_*.h` headers).
   - Reduced `runtime/adapters/kcenon_handle_registry.hpp` to a lightweight forwarding header aliasing `salus::kcenon_rt::GenSlotTable` to `salus::rt::GenSlotTable` for adapter and `test_gen_slot_table.cpp` compatibility.
   - Switched `compiler/prototype/runtime/native_rt_pool.cpp` and `native_rt_exec.cpp` to `salus_rt_handle_table.hpp` directly.

2. **Deterministic Registry and SCP Teardown on Process Exit**:
   - Replaced heap-leaked singletons in `native_rt_pool.cpp` and `native_rt_exec.cpp` with function-local static registries (`PoolRegistry`, `ExecRegistry`) whose destructors drain active slots, cancel pending jobs/tasks, and join OS worker threads without triggering `-Wglobal-constructors`.
   - Added thread-safe one-time `atexit` shutdown in `stdlib/salus/pacs_bridge_shim.c` (`pthread_once` + `pacs_stop_all_servers_atexit`) and `~ServerRegistry()` + `std::call_once` / `std::atexit` cleanup in `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` registered after TLS `SSL_CTX_new` initialization so active DIMSE SCP accept threads join and free sockets/TLS contexts before OpenSSL teardown.

3. **`salus.pool` Documentation Repositioning and RAII Completeness**:
   - Documented `salus.pool` as a low-level native `salus_rt_pool_*` wrapper for explicit prioritized CPU pools while recommending built-in `task::scope` / `channel::bounded` / `s.spawn_parallel` primitives for structured application concurrency (note: early draft text mentioning `salus.async` / `salus.sync` / `task_scope` was updated to match the implemented built-in primitives).
   - Preserved existing `pool::create`/`destroy`/`run_i32` exports for compatibility while adding `WorkerPool::{is_valid, backend_name, peak_active, claims, cancel_pending}` methods and regression tests in `tests/prototype/test_rt_pool_abi.py` and `tests/prototype/test_rt_pacs_bridge_abi.py`.

## Consequences

- Standalone runtime sources depend only on `runtime/abi/` headers and standard C++20.
- Programs leaving worker pools, async executors, or DICOM SCP servers active until exit now drain and join threads deterministically instead of leaking live threads or resources under sanitizers.

## Subsequent Updates

- `native_rt_exec.cpp` and `salus_rt_exec.h` were subsequently retired in [ADR-016](adr-016-async-executor-and-coro-runtime.md) when user coroutines unified onto `CoroTasks`.
- Deterministic process-exit registry teardown and `atexit` draining were extended across all six `kcenon` adapter registries and standalone C99 shims.
