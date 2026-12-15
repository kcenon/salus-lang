# Performance Guarantee Tests, Hot-Path Optimizations, and 3-Engine Benchmark Record

> **Language**: **English** | [한국어](perf-guarantees-and-benchmarks.ko.md)

This document records the design and baseline measurements of the deterministic performance guarantee tests (`tests/perf/test_perf_guarantees.py`), compiler/runtime hot-path optimizations (`mir_llvm.cpp`, `mir_vm.cpp`), and the 3-engine, parallel worker-pool, and compiler throughput benchmark harness (`tools/bench.py`, `tests/bench/*.sal`) introduced in issue `#123`.

## 1. Deterministic Performance Guarantee Tests (`perf-guarantees` Stage)

Because wall-clock measurements can flake under shared CI runner load, the `perf-guarantees` stage of `tools/verify.py --fast` consists of 14 tests ([test_perf_guarantees.py](../../tests/perf/test_perf_guarantees.py)) that assert structural performance guarantees independent of timing noise.

| Category | Test Cases | Verified Guarantee | Related Claims / Issues |
| --- | --- | --- | --- |
| Zero-cost unit IR | `test_f64_unit_arithmetic_matches_raw_f64_ir`, `test_i32_unit_arithmetic_matches_raw_i32_ir` | `f64[mg]` and `i32[ms]` arithmetic generate LLVM IR function bodies identical to raw `f64` and `i32` after normalization | [CL-17](../../spec/claims.md) |
| Minimal conversion instructions | `test_unit_conversions_emit_minimal_ops`, `test_quantity_polymorphic_function_erases_units`, `test_unit_alias_and_phi_wrapper_zero_allocation` | `g→mg` emits 1 `fmul`, `Cel→K` emits 1 `fadd`, `s→ms` emits 1 `mul nsw i64`; no heap allocation (`@salus_owned_new`) for `<Q: Quantity>` monomorphization, unit aliases (`mcg`/`ug`), or `Phi<str>` | [CL-17](../../spec/claims.md) |
| Optimization safety (`-O0` vs `-O2`) | `test_panic_helpers_marked_cold_noreturn`, `test_o0_and_o2_preserve_integer_overflow_and_float_div_zero`, `test_o0_and_o2_preserve_effect_order_across_panic` | `@salus_fail` marked `cold noreturn`; linking the same IR at `-O0` and `-O2` preserves `i32` overflow, float div-by-zero, pre/post-panic output, and destructor (`~Guard`) order | [CL-06](../../spec/claims.md), [CL-73](../../spec/claims.md) |
| Linear compiler scaling | `test_function_count_ir_scales_linearly`, `test_quantity_monomorphization_deduplicates_same_unit`, `test_concept_impl_and_derive_clone_scale_linearly`, `test_broken_attribute_impl_recovery_terminates_quickly` | IR growth $\le 4.5\times$ as function count ($100 \to 400$) and `#[derive(Clone)]` field count ($32 \to 128$) quadruple; 0 duplicate monomorphizations for same-unit `<Q: Quantity>` calls; 200 `concept`/`impl` pairs pass cleanly; broken attribute+`impl` recovery terminates within 2s | Frontend & monomorphization regression prevention |
| Bounded memory & unwind | `test_windowed_parallel_jobs_bound_peak_capture_bytes`, `test_mir_frame_pooling_preserves_deep_call_and_unwind` | At window size 4, increasing input chunks 16→64 (4x) keeps `--job-stats` `peak-pending <= 4` and `peak-capture-bytes` growth $\le 1.25\times$; recursive destructor unwind with MIR frame pooling matches native | [thread-pool-jobs.md](thread-pool-jobs.md) |

Reproduction command:

```bash
python3 -IB tests/perf/test_perf_guarantees.py compiler/prototype/build/salus -v
```

## 2. Compiler & Runtime Hot-Path and Structural Optimizations

### 2.1 Initial Hot-Path Optimizations (`#123`)

- **LLVM panic-path `cold noreturn` hints** ([mir_llvm.cpp](../../compiler/prototype/mir_llvm.cpp)): Added `cold noreturn` to `@salus_fail`/`@salus_raise` declarations and the REPL `@salus_fail` definition so LLVM `-O2` prioritizes the happy path for code layout and register allocation across all overflow, div-by-zero, and finiteness check branches.
- **MIR VM frame-slot pooling and inline `i32` checks** ([mir_vm.cpp](../../compiler/prototype/mir_vm.cpp)): Hoisted `try/catch` outside the `run_frames()` loop, inlined 64-bit `checked_i32()`, and introduced `Machine::slot_pool_`.

### 2.2 Structural Executor Optimizations (`perf/structural-vm-ast-compiler-opt`)

Eliminated structural bottlenecks across all three execution tiers while preserving 100% of functional and safety goals (`CL-06` overflow/div-by-zero checks, `std::isfinite` checks, RAII drop order, recursion depth limits, and debugger/`--trace-mir` observability).

- **MIR VM pre-decoded bytecode cache + object pool** ([mir_vm.cpp](../../compiler/prototype/mir_vm.cpp)):
  1. Lazily compiles `Function::code` on first execution into a 24-byte fixed-size `FastInst` (`FastOp`) array cached in `fast_cache_`. On normal runs with debugger (`debugger_`) and MIR tracing (`hits_`) disabled, `run_fast()` eliminates `frames_.back()`, `std::string` operator comparisons, `std::vector::at()`, and redundant `std::variant` reconstructions, updating slots in place (`set_i32`/`set_f64`/`set_bool`).
  2. Handles scalar arithmetic/comparisons (`I32`/`U16`/`F64`/`Bool`), unit `Scale`, `Branch`/`Jump`, `RangeHasNext`/`RangeTake`, `TextParseIntOk`/`TextParseIntValue`, `Field`, `Guard`, and `CallSimple`/`ReturnSimple` with dedicated opcodes, falling back safely to `step()` for all other instructions.
  3. Added `Machine::object_pool_` to reuse destroyed uniquely owned (`use_count() == 1`) `Object` instances and `children` buffer capacity, eliminating heap allocations in enum/struct create-and-drop loops.
- **AST interpreter synchronous fast path (`eval_sync` / `call_sync`)** ([engine.cpp](../../compiler/prototype/engine.cpp)):
  1. `is_sync_fn()` statically verifies and caches (`sync_fn_cache_`) that a function's AST and call graph contain no suspension points (`Scope`, `Timeout`, `Await`, `for await`, `SleepUntil`, `TaskSupervise`, `Spawn*`, `Channel*`, `NextJob`, `Atomic*`).
  2. Synchronous functions execute directly on the C++ call stack (`call_sync`→`invoke_sync`→`eval_block_sync`→`eval_sync`) without C++20 coroutine (`coop::Routine<Value>`) heap frame allocations, and eliminate per-iteration `Env` hashmap allocations and empty `drain()` calls in simple `while`, `for x in a..b`, binding-free `Block`, and guard/binding-free `match`.
- **LLVM IR emitter string-allocation reduction** ([mir_llvm.cpp](../../compiler/prototype/mir_llvm.cpp)): Switched `line()`, `start_block()`, and `store()` to `std::string_view`, wrote `load()`/`store()` directly to the output stream, and used C++20 `body.view()` instead of copying `body.str()` when assembling modules.

### 2.3 Before vs. After Structural Optimization (vs. `56b3e02` baseline, `Darwin arm64`, median of 7 runs excl. warmup)

| Workload | AST Before → After (Δ) | MIR Before → After (Δ) | Native `-O2` (After) | MIR/Nat (After) | AST/Nat (After) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `unit_loop` (200k `f64[mg]`) | 326.64 → **56.68 ms** (**-82.6%**) | 33.22 → **11.55 ms** (**-65.2%**) | 6.69 ms | 1.73x | 8.47x |
| `int_arith` (200k `i32`) | 456.16 → **86.39 ms** (**-81.1%**) | 45.52 → **15.73 ms** (**-65.4%**) | 7.10 ms | 2.22x | 12.17x |
| `call_loop` (50k calls) | 152.89 → **36.92 ms** (**-75.9%**) | 15.73 → **10.17 ms** (**-35.3%**) | 6.88 ms | 1.48x | 5.37x |
| `range_deserialize` (20k `from_str`) | 43.20 → **17.06 ms** (**-60.5%**) | 16.43 → **11.07 ms** (**-32.6%**) | 9.94 ms | 1.11x | 1.72x |

Verification evidence: `python3 -IB tools/lint.py` (44 files, 0 warnings), `tests/perf/test_perf_guarantees.py` (14/14 passed), `tests/g2/test_native_lifecycle_asan.py` (3/3 passed), `tests/g2/test_engines.py` (108 cases: 107 passed / 1 skipped, 0 failed), `tools/verify.py --fast` (43 stages + 55/55 verification cases passed). Linux x86-64 and Rust CI stages were not run on local macOS arm64.

## 3. 3-Engine, Parallel Pool, and Compiler Throughput Baseline (`tools/bench.py`)

Environment: `Darwin arm64`, 8 cores, median of 5 runs after 1 discarded warmup per workload ([bench.py](../../tools/bench.py), [tests/bench/](../../tests/bench/)).

### 3.1 3-Engine Execution Time

| Workload | AST (median) | MIR (median) | Native `-O2` (median) | MIR / Native | AST / Native |
| --- | ---: | ---: | ---: | ---: | ---: |
| `unit_loop` (200k `f64[mg]`) | 272.68 ms | 32.41 ms | 7.23 ms | 4.48x | 37.72x |
| `int_arith` (200k `i32`) | 437.09 ms | 45.37 ms | 8.02 ms | 5.66x | 54.50x |
| `call_loop` (50k calls) | 150.57 ms | 15.94 ms | 7.32 ms | 2.18x | 20.57x |
| `range_deserialize` (20k `from_str`) | 42.98 ms | 15.90 ms | 9.18 ms | 1.73x | 4.68x |

### 3.2 Native Parallel Worker Scaling (`s.spawn_parallel`, 4 CPU Jobs)

| Workers | median | p95 | Speedup vs. 1 Worker | `peak-active` |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 256.13 ms | 257.85 ms | 1.00x | 1 |
| 2 | 146.62 ms | 166.18 ms | 1.75x | 2 |
| 4 | 72.16 ms | 73.81 ms | 3.55x | 4 |

### 3.3 Compiler Throughput (500-Function Synthetic Module)

- `salus check`: **5.42 ms** (median)
- `salus emit-llvm`: **7.92 ms** (median)

Reproduction and baseline comparison commands:

```bash
python3 -IB tools/bench.py --runs 5 --json /tmp/salus-bench.json
python3 -IB tools/bench.py --runs 5 --compare /tmp/salus-bench.json
```

### Reading new benchmark reports

The report separates the checkout revision from the compiler identity. The JSON records SHA-256 digests of the harness, compiler, adjacent native runtime when available, and each workload. A comparison skips a workload when the recorded source digests differ. Older baselines without digests still require a manual check.

Before measuring compiler throughput, the harness checks that the compiler rejects a type error. It checks the emitted IR for the 500 helper definitions, main and the entry point after each timed invocation.

Discard one warmup for each engine or worker count. The JSON retains measured samples in order and uses nearest rank for p95. The four jobs must sum to `3999470` and each run must report one pool summary for the selected worker count and four dispatched jobs. The peak columns take the maximum over measured runs. These measurements describe the host and workload used for the run.

## 4. Remaining Boundaries

- **Formal MLLP loopback 250 ms ACK determination (`#12`, `#55`)**: Reference environment is Linux x86-64 and requires a `rustc` comparison group, so it is measured under separate issues.
- **Constant-time comparison instrumentation (`CL-43`, `Secret<T>`)**: To be added with statistical timing analysis after P3 `med.phi` implementation.
- **Allocation-free Class C (`CL-18`) and safe imaging codec performance (`#87`)**: Long-term roadmap scope.
- **Claim promotion**: Status updates for `CL-17`, `CL-06`, and `CL-73` in `spec/claims.md` follow formal P2/G2 review and owner (`kcenon`) determination.
