# ADR-017: Execution Engine Consolidation Feasibility Audit (AST Interpreter vs. MIR VM)

> **Language**: **English** | [한국어](adr-017-execution-engine-consolidation.ko.md)

- **Status**: Proposed (Step 1.5 Early Feasibility Audit — [#585](https://github.com/kcenon/salus-lang/issues/585), [#593](https://github.com/kcenon/salus-lang/issues/593); no code deletion in this PR)
- **Date**: 2026-12-27
- **Baseline**: `develop @ cc6e047f`
- **Tracking**: [#585](https://github.com/kcenon/salus-lang/issues/585), [#590](https://github.com/kcenon/salus-lang/issues/590), [#593](https://github.com/kcenon/salus-lang/issues/593)
- **Numbering Note**: Early planning notes referenced ADR-016; ADR-016 was already allocated on 2026-12-21 to stackless coroutine runtime standardization ([#524](https://github.com/kcenon/salus-lang/issues/524)), so this decision record is assigned **ADR-017**.

## 1. Context and Exhaustive Call-Site Audit

Before implementing Phase 2B (`#590`: local integer inference with `i32` default, unified `&T`/`&mut T`, `fn` pointers, immediately-awaited `async fn(&mut self)`), Phase 2C (`#591`: `Box<T>` iterative drop, nested `Vec<T>`, FFI-bounded `unsafe` pointers, `JsonValue` DOM), and Phase 3 (`#592`: pinned-address `Secret<T>`, default `Phi<T>`), this audit conservatively assesses whether the compiler should continue maintaining three full execution engines (AST interpreter, MIR VM, LLVM native AOT) or consolidate dynamic execution onto the single MIR VM documented in [04 §4.2](../04-dual-execution.md#42-why-split-at-mir).

### 1.1 Execution Layer Footprint (`develop @ cc6e047f`)

| Component | Path | Lines (LOC) | Share of Core | Current Role |
|---|---|---:|---:|---|
| AST reference interpreter | `compiler/prototype/typeck/engine_interpreter.cpp` | 4,016 | 22.0% | Default `salus run`, default `salus repl` (`ReplInterpreter`), `--engines=both`, AST replay |
| AST interpreter header | `compiler/prototype/typeck/engine_interpreter.hpp` | 34 | — | `ReplInterpreter` Pimpl declaration |
| MIR lowering | `compiler/prototype/mir/mir_lower.cpp` | 3,523 | 19.3% | Shared lowering from checked AST/Sema (`salus::mir::lower` & `lower_repl_cell`) |
| MIR VM | `compiler/prototype/mir/mir_vm.cpp` | 3,807 | 20.8% | `salus run --engine mir`, `--trace-mir`, `salus debug`, hot reload, native/MIR replay |
| LLVM backend | `compiler/prototype/codegen/mir_llvm.cpp` | 6,916 | 37.9% | `salus build`, `salus run --engine native`, `emit-llvm`, native REPL JIT helper |
| **Total (4 core `.cpp` units)** | **Lowering + 3 execution backends** | **18,262** | **100.0%** | **Plus `engine.cpp` (2,093 LOC) and `cli/repl.cpp` (1,150 LOC) hosting REPL sessions** |

Two critical architectural facts shape consolidation:

1. **Developer tooling already lives exclusively on MIR VM**: `salus debug` (`mir_debug.cpp`), live hot reload (`mir_reload.cpp`), `--trace-mir`, interrupted recordings, and input-boundary recordings already execute strictly on MIR VM and explicitly reject `--engine ast` (`compiler/prototype/cli/main.cpp:1239-1255`, `:2135`). Native and MIR recordings already replay on MIR VM by default (`cli/main.cpp:1252`).
2. **REPL MIR lowering already exists for `--engine native`**: `mir::lower_repl_cell(cell, analysis)` (`compiler/prototype/mir/mir_lower.cpp:3487-3521`) already compiles single REPL cells with `module.repl_binding_outputs`, exercised by `run_native_repl` (`compiler/prototype/cli/repl.cpp:576`).

### 1.2 Exhaustive Call-Site, Test, CI, and Documentation Inventory

| Surface | Verified Locations (`develop @ cc6e047f`) | Coupling to `engine_interpreter.cpp` |
|---|---|---|
| CLI `salus run` & `replay` | `compiler/prototype/cli/main.cpp:461, 723, 766, 1252-1253, 1961, 1970-1977` | `Action::RunAst` is the default for `salus run`; `--explore-schedules` branches AST vs. MIR; `salus replay` falls back to AST unless `r.mir \|\| r.native` |
| CLI `salus repl` & host session | `compiler/prototype/cli/repl.cpp:1080`, `compiler/prototype/typeck/engine.cpp:1392` (`ReplSession::Impl`), `engine_interpreter.cpp:3955-3977` (`ReplInterpreter`) | Default interactive/piped REPL routes every cell through `ReplInterpreter`; `--engine native` uses `lower_repl_cell` (`cli/repl.cpp:576`) for copy bindings only |
| CLI `salus test` & `--engines=both` | `compiler/prototype/cli/cli_test.cpp:180-185, 592, 791-828` | `parse_cli_engines("both")` expands to `{ast=true, mir=true, native=true}` (all 3 engines); `exercise()` compares AST vs. MIR and MIR vs. native |
| Recording driver | `compiler/prototype/cli/cli_recording.cpp:515` | Calls `detail::execute_checked` for AST-backed runs |
| C++ unit tests | `tests/unit/frontend.cpp` (9 calls to `salus::execute` / `detail::execute_checked`) | Directly invokes AST execution on checked programs alongside MIR VM comparisons |
| Claims verification | `tests/claims/test_claims.py` (`PROMOTED` = 15 claims including `CL-62`) | Hardcodes `for engine in ("ast", "mir"):` in both reject and accept test methods |
| G2 differential harnesses | `tests/g2/test_engines.py`, `tests/g2/test_engine_parity.py` (`ENGINES = ("ast", "mir", "native")`) | Cross-checks stdout, stderr audits, exit status, and `--trace-tasks` across all 3 engines |
| Differential fuzzers | `tests/fuzz/differential/ast_vs_mir_fuzz.cc`, `mir_vs_llvm_fuzz.cc:239`, `test_differential_parity.py` | Compares AST vs. MIR (and AST vs. MIR vs. C++ oracle vs. LLVM) |
| Prototype CLI & example suites | `tests/prototype/test_cli.py` (307 matches for `ast`, 471 for `engine`), `test_examples.py` (50), `test_declarative_sal_runner.py` (56), `tests/doc/test_compiler_examples.py` (48), `test_cli_contract.py` (36), `tests/prototype/golden/usage.txt` | Tests default `salus run`, explicit `--engine ast`, REPL semantics, and help output |
| CI & build targets | `compiler/prototype/Makefile:140, 148-149`, `.github/workflows/{ci-matrix,prototype-regression,release-multiplatform,fuzz-nightly,linux-x86-64-g2,linux-arm64-target-approval,macos-arm64-target-approval}.yml` | Runs `salus test --engines=both`, `--engine ast` smoke checks, and `diff_ast_mir` libFuzzer target |
| Bilingual docs & diagrams | `docs/` and `spec/` (**112** file matches, including historical `docs/prereg/` & 6 SVG diagram pairs) | Documents "three execution engines", `salus run` AST default, `--engine ast`, and `CL-62` AST+MIR claim wording |

## 2. Quantitative `salus repl` Migration Effort to MIR VM

Replacing `ReplInterpreter` cleanly requires extending MIR VM with persistent session state beyond single-shot `mir::run`. `mir::lower_repl_cell` (`mir_lower.cpp:3487-3521`) and `ReplCellRollback` (`engine.cpp:1443-1555`) provide the frontend and lowering starting points; the missing pieces reside in `mir_vm.cpp`, `mir_lower.cpp`, and `cli/`.

| Work Item | Primary Files | Estimated Effort (LOC) | Technical Risk & Failure Modes | Test & Suite Impact |
|---|---|---:|---|---|
| **Persistent VM value & RAII ownership store** | `mir/mir_vm.cpp`, `mir/mir.hpp` | 250–350 | **Medium-High**: persist owned/move-only values across cells, preserve `close_cell_scope()` reverse-order destructors, and guarantee `abandon_after_panic()` teardown matches `ReplInterpreter` | `tests/prototype/test_cli.py` REPL owned/drop/panic cases |
| **Incremental cell lowering & binding outputs** | `mir/mir_lower.cpp`, `typeck/engine.cpp` | 100–150 | **Medium**: handle `LetElse` multi-bindings, moved binding tombstones, cell-added closures/method specializations, and atomic rollback alignment with `ReplCellRollback` | REPL `:type`, `:own`, `let ... else`, local struct tests |
| **Persistent cooperative `Scheduler` & async cells** | `mir/mir_vm.cpp`, `typeck/engine.cpp` | 150–200 | **Medium-High**: preserve virtual clock, `IoReactor`/channel state, and `:trace on\|off` task logs across async `<repl>` cell submissions | Async REPL, virtual clock, and `:trace` tests in `test_cli.py` |
| **Protected masking (`CL-46`) & output parity** | `mir/mir_vm.cpp`, `cli/repl.cpp` | 100–150 | **Low-Medium**: mask `str`, `Phi<T>`, `PatientId`, and future `Secret<T>` values before serialization; preserve exact `<Type>` / unit / `Point3` formatting | Masked REPL output & diagnostic position assertions |
| **Subtotal: `MirReplSession` Core** | **compiler MIR + typeck REPL host** | **600–900** | **Medium-High overall** (can land behind parity test gate before cutover) | Must pass 100% of existing REPL tests without regressions |
| **CLI, harness, fuzz, claim & doc cutover** | `cli/{main,repl,cli_test,cli_recording}.cpp`, `tests/`, `docs/` | 400–600 C++ + test/doc updates | **Medium**: coordinate `--engine` CLI contract changes, `test_cli.py` AST cases, `frontend.cpp` (9 sites), `CL-62`, CI workflows, and bilingual docs | ~10 test files, 7 CI workflows, `CL-62`, active `docs/` + 6 SVG pairs |

## 3. Options Comparison (Option A vs. Option B)

Two architectural paths exist going into Phases 2B–4 (`#590`–`#593`):

- **Option A — Consolidate on MIR VM and Retire `engine_interpreter.cpp`**: Migrate `salus run` default and `salus repl` to MIR VM, make `--engines=both` mean 2-engine MIR-vs-Native parity, add a standalone MIR structural/type verifier (`mir::verify`), update `CL-62`, and delete `engine_interpreter.{hpp,cpp}` (`4,050 LOC`).
- **Option B — Retain `engine_interpreter.cpp` as a Differential Oracle**:
  - *Variant B1 (Full 3-engine parity across `#590`–`#592`)*: Implement general `&T`/`&mut T` reborrowing, `fn` pointers, immediately-awaited `async fn(&mut self)`, iterative `Box<T>` drop, nested `Vec<T>`, `unsafe` raw pointers, `JsonValue`, and pinned `Secret<T>` in AST in addition to MIR Lower + MIR VM + LLVM.
  - *Variant B2 (Bounded safe-subset oracle, sunset at `#593`)*: Keep existing safe-subset parity in AST during `#590`–`#592`, fail closed on new systems/raw-pointer constructs if not lowered in AST, and schedule full consolidation for Phase 4 (`#593`).

| Criterion | Option A: Unify on MIR VM & Retire AST | Option B1: Full 3-Engine Parity | Option B2: Bounded Oracle During `#590`–`#592` |
|---|---|---|---|
| **Phase 2B–3 (`#590`–`#592`) Dev Cost** | **Lowest**: avoids ~1,200–1,800 LOC of throwaway AST implementation for new pointer/reborrow/`async &mut self`/`Box`/`Secret` features (after ~1,000–1,500 LOC migration) | **Unsustainable** under `bus factor = 1`: every feature is written and debugged 3x (AST, MIR VM, LLVM) | **Moderate upfront, deferred migration**: avoids new throwaway AST code if gated fail-closed, but still pays REPL + CLI cutover cost at `#593` |
| **TCB & Monolith Size (`#593`)** | **Best**: removes `4,050 LOC` (`-22.0%` of execution layer); leaves `mir_vm.cpp` (already 3,807 LOC) + `mir_lower.cpp` + `mir_llvm.cpp` | **Worst**: retains `4,016+ LOC` monolith permanently and expands it toward 5,500+ LOC | **Converges at `#593`**, identical end-state to Option A |
| **`CL-02` Common-Mode Lowering Risk** | **Higher unless mitigated**: AST vs. MIR currently catches bugs in `mir_lower.cpp` shared by MIR VM and LLVM; retiring AST requires adding `mir::verify` (~350–500 LOC) + retaining external human/UCUM/`mir_vs_llvm_fuzz.cc` C++ oracle | **Preserves AST oracle**, but triple-engine divergence consumes review budget | **Temporary buffer**: keeps AST oracle across `#590` numeric inference & `#591` during transition, then trades up to `mir::verify` at `#593` |
| **`CL-62` (`Evidenced`) & CLI Contract Impact** | Requires updating `CL-62` wording (`spec/claims.{md,ko.md}`), `tests/claims/test_claims.py` (`("ast", "mir")` -> `("mir",)`), `CL-62/evidence.json`, `--engine` CLI golden output, and active docs | None | Unchanged through `#590`–`#592`; updated atomically in `#593` |
| **Alignment with `04 §4.2` ("Why Split at MIR")** | **100% aligned**: toolchain truly splits at Checked MIR ([04 §4.2](../04-dual-execution.md#42-why-split-at-mir)) | Permanent architecture skew (docs say 2-engine MIR split; prototype runs 3 engines) | Transitions from 3-engine prototype to documented 2-engine architecture by `#593` |

## 4. Proposed Decision and Gated Migration Plan

### 4.1 Decision

Recommend **Option A (Consolidate Dynamic Execution on MIR VM and Retire `engine_interpreter.cpp`)**, because maintaining three full execution engines across `#590`, `#591`, and `#592` under `bus factor = 1` multiplies implementation and bug-fix cost while directly contradicting [04 §4.2](../04-dual-execution.md#42-why-split-at-mir), where tooling (debugger, hot reload, trace, recording replay) already runs exclusively on MIR VM and `mir::run` relies on a single IR lowering pipeline (`mir_lower.cpp`).

However, retiring AST **without a structural countermeasure for `mir_lower.cpp` common-mode defects** would weaken [CL-02](../../spec/claims.md) (`Tested`, sampling ceiling). Therefore, Option A is conditioned on **four mandatory verification gates**:

1. **Gate 1 — Independent MIR Verifier (`CL-02` Common-Mode Mitigation)**:
   - Implement `compiler/prototype/mir/mir_verify.cpp` (~350–500 LOC) executing unconditionally after `mir::lower` and before `mir_vm` or `mir_llvm`.
   - Verify SSA/slot type consistency, reachable/well-formed CFG branches, initialized-slot reads, balanced move/drop lifetimes on normal and panic edges, and absence of unlowered sentinel placeholders.
   - Keep external non-Salus oracles mandatory: human-authored expectations (`tests/run`, `tests/claims`), independent C++ arithmetic/reference oracle in `tests/fuzz/differential/mir_vs_llvm_fuzz.cc`, and independent rational oracle in M1 UCUM checks ([08 Common-Mode Defects](../08-roadmap.md#common-mode-defects)).
2. **Gate 2 — `MirReplSession` Feature & Parity Completion**:
   - Build persistent MIR VM session state (~600–900 LOC across `mir_vm.cpp`, `mir_lower.cpp`, `engine.cpp`) supporting owned/move-only bindings, `LetElse`, async cells, virtual clock continuity, `:trace`, `:own`, `:type`, `:reset`, `:load`, panic unwinding without leaked registrations, and `CL-46` protected masking.
   - Gate merge on 100% pass of all existing REPL test cases without relaxing assertions.
3. **Gate 3 — CLI, Differential Fuzz, `CL-62`, and Documentation Cutover**:
   - Switch `salus run` default to MIR VM; switch `salus test --engines=both` (`parse_cli_engines`) to compare MIR VM vs. LLVM native; port `tests/unit/frontend.cpp` (9 callsites) and `tests/fuzz/differential/` (`mir_vs_llvm_fuzz.cc` + independent C++ oracle); update `spec/claims.{md,ko.md}` (`CL-62`), `tests/claims/test_claims.py`, and `tests/claims/CL-62/evidence.json`.
   - Update active `docs/` pages and 6 SVG diagram pairs to reflect the 2-engine Checked MIR architecture while preserving historical `docs/prereg/` and `docs/anomalies.*` records intact.
4. **Gate 4 — Engine Deletion & `#593` TCB Finalization**:
   - Delete `engine_interpreter.{hpp,cpp}` (`4,050 LOC`), remove `Action::RunAst` (fail closed with a clear migration error if `--engine ast` is passed during transition), remove obsolete `diff_ast_mir` CI wiring once superseded by `mir_vs_llvm`, and publish post-consolidation TCB coverage/LOC metrics in `#593`.

### 4.2 Execution Sequencing Note (While Status = `Proposed`)

This ADR makes **zero code changes or deletions** and awaits owner/roadmap sequencing sign-off:

- **Immediate cutover path**: Execute Gates 1–4 before `#590` so Phase 2B (`IntVar`, `&T`/`&mut T`, `fn` pointers, `async &mut self`), Phase 2C (`Box<T>`, nested `Vec<T>`, raw pointers, `JsonValue`), and Phase 3 (`Secret<T>`, `Phi<T>`) are implemented only in `typeck` + `mir_lower` + `mir_vm` + `mir_llvm`.
- **Deferred cutover path (Bounded B2)**: If `#590` starts first, keep existing AST safe-subset tests running and fail closed on newly added unsupported systems primitives at the `extern "C"` / AST boundary (mirroring [04 §4.4.2](../04-dual-execution.md#442-mixed-mode)), then execute Gates 1–4 at the start of Phase 4 (`#593`). Notice that Phase 2B local integer inference (`#590` Part 1/2) resolves AST literal types during `typeck` (`analysis.exprs`), so its incremental burden on AST is small compared to `#590` Part 2/2 and `#591`.

## 5. Consequences and Revisit Triggers

### 5.1 Consequences

- **Positive**: Eliminates `4,050 LOC` (`22.0%` of the execution layer), removes triple-implementation drift across Phases 2B–3, unifies `salus run`, `salus repl`, `salus debug`, and `salus replay` on one checked IR interpreter, and shrinks the Phase 4 (`#593`) TCB audit surface.
- **Negative / Costs**: Requires upfront `~1,000–1,500 LOC` engineering investment (`mir_verify.cpp` + `MirReplSession` + CLI/test cutover), removes the pre-lowering AST differential reference engine (`CL-02` common-mode risk shifted onto `mir::verify` + external oracles), and requires formal updates to `CL-62` and active 3-engine documentation/CI.

### 5.2 Revisit Triggers

Re-evaluate and keep a bounded AST interpreter (Option B2) if any of the following occur during Gate 1–2 implementation:

1. `MirReplSession` requires intrusive invasive hooks in `mir_vm.cpp` that degrade normal `mir::run` determinism or push `mir_vm.cpp` past auditability limits prior to monolith decomposition.
2. `mir::verify` reveals frequent semantic mis-lowering patterns in `#590`–`#591` that AST execution caught earlier and cannot be caught by local MIR structural invariants alone.
3. Schedule constraints require shipping `#590` (`i32` default & `&T`/`&mut T`) before REPL migration can be safely verified across ASan/UBSan and concurrency suites.
