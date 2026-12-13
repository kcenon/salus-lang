# P3 Borrow Checker Pass 2 (`#20`) and Bytecode VM Adoption Decision (`#55`)

> **Language**: **English** | [한국어](p3-borrowck2-and-vm.ko.md)

As of 2026-12-07 at commit `75098fd` (macOS arm64), this document records two core P3 language and performance decisions.

## 1. Scoped Async Borrows (Borrow Checker Pass 2) Scope and Fallback Alternative (`#20`, `CL-15`)

- **Allowed scope (borrowck-2 target)**: Inside `task::scope(async |s| { ... }).await`, passing an immutable shared borrow (`&T`, where `T: Sync` or within a single-threaded cooperative task) from outside the scope via `s.spawn(f(&x))` is permitted when `x` is neither moved nor mutably borrowed for the duration of the scope, because all child tasks join before the scope closes.
- **Rejection boundaries**: (1) reject capturing `&T` in unstructured tasks that escape the scope or in `async move` futures (`E_LIFETIME`/`E_BORROW`), (2) reject passing non-`Sync` shared borrows to `s.spawn_parallel` (`E_TYPE`, `CL-07`), and (3) reject conflicting moves or `&mut` borrows of `x` while borrowed inside the scope body (`E_BORROW`).
- **Current prototype state and P3b finalized form**: The current checker (`engine.cpp`) stays consistent with the `// expect-error: E_BORROW` expectation at `docs/02-syntax.md:288` and rejects shared struct borrows in `s.spawn`. The finalized form for the P3b imaging gateway is **passing `Copy` scalars / `Channel<i32>` / `AtomicI32` (`s.spawn`) + `Arc<T>` shared handles + `task::scope` join and parent-drop ordering guarantees**, and `tests/prototype/test_scoped_async_borrow.py` pins same-thread scope join and parent-drop order (3-engine AST/MIR/Native parity) as well as escaping-borrow rejection diagnostics.

## 2. Interpreter Performance Measurements and Bytecode VM Adoption Decision (`#55`)

In PR #147 (`56b75c6`, Darwin arm64, 8 CPUs, `--runs 7`), a **24-byte pre-decoded bytecode cache (`FastInst` / `run_fast`) + object pool** was integrated into the MIR VM, and a **synchronous fast path (`eval_sync` / `call_sync`)** was integrated into the AST interpreter.

| Workload | AST Before → After (ms) | MIR VM Before → After (ms) | Native (ms) | MIR / Native |
|---|---:|---:|---:|---:|
| `unit_loop` | 326.64 → **56.68** (-82.6%) | 33.22 → **11.55** (-65.2%) | 6.69 | **1.73x** |
| `int_arith` | 456.16 → **86.39** (-81.1%) | 45.52 → **15.73** (-65.4%) | 7.10 | **2.22x** |
| `call_loop` | 152.89 → **36.92** (-75.9%) | 15.73 → **10.17** (-35.3%) | 6.88 | **1.48x** |
| `range_deserialize` | 43.20 → **17.06** (-60.5%) | 16.43 → **11.07** (-32.6%) | 9.94 | **1.11x** |

- Compiler throughput (500 functions): `check = 5.25ms`, `emit-llvm = 7.85ms`.
- Parallel worker scaling (`s.spawn_parallel`, 4 CPU jobs): 1 worker `252.51ms` → 4 workers `72.29ms` (`3.49x` speedup).
- **Final decision**: The pre-decoded bytecode cache built into the MIR VM (`run_fast`) achieves **1.11x–2.22x** of native (near the process-startup floor), while debugger and `--trace-mir` paths remain fully compatible via the existing `step()`. Accordingly, **no separate external bytecode VM layer will be introduced; the current MIR pre-decoded bytecode cache architecture is finalized as the v1 standard.** (Official Linux x86-64 target measurements are supplemented in CI.)
