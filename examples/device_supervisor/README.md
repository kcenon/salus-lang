# Medical Device Supervisor & Fault Recovery (`device_supervisor`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project that supervises transient faults in medical devices (infusion pumps and ventilator sensors) and escalates to a safe mode when restarts exceed the limit within a time window.

## Salus Language Features Demonstrated

- **Supervision tree (`task::supervise`)**: Captures child task panics/assertion failures with `task::supervise(max_restarts, window_ms, child, on_fail).await`, automatically recovering within the restart budget for the configured time window or escalating with `false` when the limit is exceeded.
- **Shared immutable configuration (`Arc<T>`)**: Safely shares read-only configuration across supervisor runs and workers without ownership copying using `Arc::new(...)` and `.clone()`.
- **Atomic counters (`AtomicI32`)**: Tracks attempt counts persisted across restarts without data races.
- **RAII safety lock (`~DeviceLock`)**: Even when a child task aborts on a fault, the destructor runs deterministically after the failure callback (`on_fail`) to release the hardware interlock.
- **Virtual clock (`time::now`, `time::sleep_until`)**: Reproduces burst faults inside the time window and spaced intermittent faults outside the window identically across the AST, MIR, and LLVM native engines.
- **Audit logging & traceability (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: Records every fault notification to the audit stream and verifies implementation-to-test linkage for all 4 requirements.

## File Layout

| File | Role |
| --- | --- |
| `device_supervisor.salproj` | Project entry point, check directories, and requirements list |
| `device_supervisor.requirements.txt` | 4 requirement IDs (`REQ-SUP-CONFIG`, `REQ-SUP-RECOVER`, `REQ-SUP-ESCALATE`, `REQ-SUP-AUDIT`) |
| `sup/config.sal` | `SupervisorConfig` struct, `Arc<SupervisorConfig>` construction, and contract checks |
| `sup/worker.sal` | RAII `DeviceLock` destructor and workers for 3 fault scenarios (transient recovery, burst failure, spaced recovery) |
| `sup/policy.sal` | `task::supervise` policy runner and `trace::audit` failure callback |
| `main.sal` | Runs all 3 fault scenarios, prints summary output, and defines `#[verifies]` unit tests |

## Run and Verify

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/device_supervisor/main.sal
compiler/prototype/build/salus run --engine mir examples/device_supervisor/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/device_supervisor

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/device_supervisor/device_supervisor.salproj
```
