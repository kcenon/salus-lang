# ADR-017: Execution Engine Consolidation and Bounded AST Interpreter Freeze

> **Language**: **English** | [한국어](adr-017-execution-engine-consolidation.ko.md)

- **Status**: Accepted (Amended in [#611](https://github.com/kcenon/salus-lang/issues/611) — Bounded Option B2: AST interpreter frozen at the post-`#590` feature set; Phase 4 [#593](https://github.com/kcenon/salus-lang/issues/593) review **Verdict: Keep Frozen**; Gate 2 `MirReplSession` default REPL migration completed)
- **Date**: 2026-12-27 (initial feasibility audit); amended 2026-12-28 ([#611](https://github.com/kcenon/salus-lang/issues/611)); Phase 4 verdict recorded 2026-12-28 ([#593](https://github.com/kcenon/salus-lang/issues/593)); Gate 2 default MIR REPL recorded 2026-12-31
- **Baseline**: Initial audit `develop @ cc6e047f`; amended at `develop @ 8bfbbea4`; Phase 4 `#593` evaluation at `develop @ d8cfa678` (after `#611`, `#608`, `#591`, and `#592`)
- **Tracking**: [#585](https://github.com/kcenon/salus-lang/issues/585), [#590](https://github.com/kcenon/salus-lang/issues/590), [#591](https://github.com/kcenon/salus-lang/issues/591), [#592](https://github.com/kcenon/salus-lang/issues/592), [#593](https://github.com/kcenon/salus-lang/issues/593), [#606](https://github.com/kcenon/salus-lang/issues/606), [#607](https://github.com/kcenon/salus-lang/issues/607), [#609](https://github.com/kcenon/salus-lang/issues/609), [#610](https://github.com/kcenon/salus-lang/issues/610), [#611](https://github.com/kcenon/salus-lang/issues/611)
- **Numbering Note**: Early planning notes referenced ADR-016; ADR-016 was already allocated on 2026-12-21 to stackless coroutine runtime standardization ([#524](https://github.com/kcenon/salus-lang/issues/524)), so this decision record is assigned **ADR-017**.

## 1. Context and Exhaustive Call-Site Audit

Before implementing Phase 2B (`#590`: local integer inference with `i32` default, unified `&T`/`&mut T`, `fn` pointers, immediately-awaited `async fn(&mut self)`), Phase 2C (`#591`: `Box<T>` iterative drop, nested `Vec<T>`, FFI-bounded `unsafe` pointers, `JsonValue` DOM), and Phase 3 (`#592`: pinned-address `Secret<T>`, default `Phi<T>`), the initial 2026-12-27 audit assessed whether the compiler should continue maintaining three full execution engines (AST interpreter, MIR VM, LLVM native AOT) or consolidate dynamic execution onto the single MIR VM documented in [04 §4.2](../04-dual-execution.md#42-why-split-at-mir).

After completing `#590` and the four preparatory issues (`#606`, `#609`, `#610`, `#607`), empirical measurements showed that both extremes fail: implementing every new feature three times is unsustainable, yet deleting the AST interpreter today is not justified by the evidence. This ADR is therefore amended from Option A (scheduled removal) to a **bounded form of Option B2 (freeze without scheduled removal)**.

### 1.1 Execution Layer Footprint (`cc6e047f` Audit vs. Post-`#590` / `8bfbbea4`)

| Component | Path | `cc6e047f` LOC | `8bfbbea4` LOC | Role After `#610` / `#611` |
|---|---|---:|---:|---|
| AST reference interpreter | `compiler/prototype/typeck/engine_interpreter.cpp` | 4,016 | 4,422 (+406) | Frozen comparison engine (`--engine ast`, `salus repl --engine ast`, `--engines=both`, `salus verify`, AST replay) |
| AST interpreter header | `compiler/prototype/typeck/engine_interpreter.hpp` | 34 | 34 | `ReplInterpreter` Pimpl declaration |
| MIR lowering | `compiler/prototype/mir/mir_lower.cpp` | 3,523 | 3,865 | Shared lowering from checked AST/Sema (`salus::mir::lower` & `lower_repl_cell`) |
| MIR verifier | `compiler/prototype/mir/mir_verify.cpp` | — | 1,651 | Structural, CFG, slot, and ownership-transfer verification before VM/LLVM (`#606`, `#609`) |
| MIR VM | `compiler/prototype/mir/mir_vm.cpp` | 3,807 | 4,098 | Default `salus run`, default `salus test`, default `salus repl` (`mir_repl.cpp`), `--trace-mir`, `salus debug`, hot reload, MIR/native replay (`#610`, Gate 2) |
| LLVM backend | `compiler/prototype/codegen/mir_llvm.cpp` | 6,916 | 7,268 | `salus build`, `salus run --engine native`, `emit-llvm`, native REPL JIT helper |

During `#590` alone, the four core execution-layer files (`engine_interpreter.cpp`, `mir_lower.cpp`, `mir_vm.cpp`, `mir_llvm.cpp`) grew by **1,391 lines**, of which **406 lines** went into `engine_interpreter.cpp`. Continuing triple implementation across `#591` (`Box<T>`, nested `Vec<T>`, raw pointers, `JsonValue`) and `#592` (`Secret<T>`, default `Phi<T>`) would repeat that duplication on code that is not the default runtime engine.

### 1.2 Post-Baseline Empirical Evidence Against Immediate Removal (`#606`–`#610`)

Four completed prerequisites changed the evidence picture:

1. **Structural MIR verification (`#606`, `#609`) does not detect wrong-but-well-formed computation**: `mir::verify` (`mir_verify.cpp`) now blocks malformed MIR before `mir_vm`, `mir_llvm`, `mir_reload`, and native REPL execution, eliminating silent verification bypasses. However, in the `#606` mutation study (`1,505` mutations), **852 of 1,505 computation mutations were caught only by value comparison, compared with 0 caught by verifier rules**.
2. **Existing external and generated oracles are narrow**:
   - The C++ oracle in `tests/fuzz/differential/mir_vs_llvm_fuzz.cc` uses one template (integer arithmetic, a fixed array, a loop, and integer `match`).
   - The Python oracle in `tests/fuzz/differential/test_three_engine_fuzz.py` uses one template with 20 seeds (structs, one generic destructor, references, `Vec`, closures, `Option`/`Result`, `Phi`).
   - Neither generates user-defined enums, `async` code, or ownership moves across branches and loops.
   - Freezing AST output as golden files is not an adequate substitute: golden snapshots cover no new programs and enshrine existing AST defects as ground truth.
3. **Default execution has already moved to MIR VM (`#610`)**: `salus run` and `salus test` now default to `mir` (`CL-62` updated accordingly), while developer tooling (`salus debug`, hot reload, `--trace-mir`, interrupted/input-boundary recordings) already runs exclusively on MIR VM.
4. **Test and verification reports record executed engines per case (`#607`)**: `salus test` and `salus verify` now record per-case `engines`, top-level `engine_sets`, `without_ast`, and explicit `unsupported` statuses for `// engines:` exclusions instead of mislabeling partial runs as three-engine comparisons.

### 1.3 Exhaustive Call-Site, Test, CI, and Documentation Inventory

| Surface | Verified Locations | Coupling to `engine_interpreter.cpp` |
|---|---|---|
| CLI `salus run` & `replay` | `compiler/prototype/cli/main.cpp` | `salus run` defaults to `Action::RunMir` (`#610`); explicit `--engine ast` invokes `detail::execute_checked` (guarded pre-execution by `check_ast_program_supported`); `salus replay` uses AST only for legacy AST recordings or explicit `--engine ast` |
| CLI `salus repl` & host session | `compiler/prototype/cli/repl.cpp`, `compiler/prototype/typeck/engine.cpp` (`ReplSession::Impl`), `mir/mir_repl.cpp` (`MirReplInterpreter`), `engine_interpreter.cpp` (`ReplInterpreter`) | Default interactive/piped REPL (`--engine mir`) runs cells on a persistent `MirReplInterpreter` supporting post-freeze features; explicit `salus repl --engine ast` routes cells through `ReplInterpreter` for the frozen feature set, rejecting unsupported features via `check_ast_repl_cell_supported` before committing the cell so prior bindings survive; `--engine native` uses `lower_repl_cell` |
| CLI `salus test` & `--engines=both` | `compiler/prototype/cli/cli_test.cpp`, `cli_report.cpp` | `salus test` defaults to `mir` (`#610`); `--engines=both` and `salus verify` expand to `{ast, mir, native}` on the frozen feature set and intersect with `// engines: mir, native` directives, reporting `without_ast` (`#607`) |
| Recording driver | `compiler/prototype/cli/cli_recording.cpp` | Calls `detail::execute_checked` only when `--engine ast` is requested |
| C++ unit tests | `tests/unit/frontend.cpp` | Directly compares `salus::execute` / `detail::execute_checked` against MIR VM on frozen-subset programs |
| Claims & G2 differential harnesses | `tests/claims/test_claims.py`, `tests/g2/test_engines.py`, `tests/g2/test_engine_parity.py` | Cross-check frozen-subset programs across `ast`, `mir`, and `native` |
| Differential fuzzers | `tests/fuzz/differential/ast_vs_mir_fuzz.cc`, `mir_vs_llvm_fuzz.cc`, `test_differential_parity.py` | Compare AST vs. MIR (and C++ oracle vs. LLVM) on frozen-subset generated programs |

## 2. Quantitative `salus repl` Migration Effort to MIR VM (Deferred Until After `#591`–`#592`)

Replacing `ReplInterpreter` cleanly requires extending MIR VM with persistent session state beyond single-shot `mir::run`. `mir::lower_repl_cell` and `ReplCellRollback` provide the frontend and lowering starting points; the missing pieces reside in `mir_vm.cpp`, `mir_lower.cpp`, and `cli/`. Under the amended decision, this migration (Gate 2) is **deferred until after `#591` and `#592`** and remains one of the four mandatory prerequisites before any future AST removal in `#593`.

| Work Item | Primary Files | Estimated Effort (LOC) | Technical Risk & Failure Modes | Test & Suite Impact |
|---|---|---:|---|---|
| **Persistent VM value & RAII ownership store** | `mir/mir_vm.cpp`, `mir/mir.hpp` | 250–350 | **Medium-High**: persist owned/move-only values across cells, preserve `close_cell_scope()` reverse-order destructors, and guarantee `abandon_after_panic()` teardown matches `ReplInterpreter` | `tests/prototype/test_cli.py` REPL owned/drop/panic cases |
| **Incremental cell lowering & binding outputs** | `mir/mir_lower.cpp`, `typeck/engine.cpp` | 100–150 | **Medium**: handle `LetElse` multi-bindings, moved binding tombstones, cell-added closures/method specializations, and atomic rollback alignment with `ReplCellRollback` | REPL `:type`, `:own`, `let ... else`, local struct tests |
| **Persistent cooperative `Scheduler` & async cells** | `mir/mir_vm.cpp`, `typeck/engine.cpp` | 150–200 | **Medium-High**: preserve virtual clock, `IoReactor`/channel state, and `:trace on\|off` task logs across async `<repl>` cell submissions | Async REPL, virtual clock, and `:trace` tests in `test_cli.py` |
| **Protected masking (`CL-46`) & output parity** | `mir/mir_vm.cpp`, `cli/repl.cpp` | 100–150 | **Low-Medium**: mask `str`, `Phi<T>`, `PatientId`, and `Secret<T>` values before serialization; preserve exact `<Type>` / unit / `Point3` formatting | Masked REPL output & diagnostic position assertions |
| **Subtotal: `MirReplSession` Core** | **compiler MIR + typeck REPL host** | **600–900** | **Medium-High overall** (deferred until after `#591` and `#592`) | Must pass 100% of existing REPL tests without regressions |

## 3. Options Comparison (Option A vs. Option B1 vs. Amended Bounded Option B2)

- **Option A — Unify on MIR VM and Schedule Immediate Removal**: Delete `engine_interpreter.cpp` on a fixed schedule after `mir::verify` and `MirReplSession`.
- **Option B1 — Full 3-Engine Parity Across `#590`–`#592`**: Implement `Box<T>`, nested `Vec<T>`, FFI raw pointers, `JsonValue`, and pinned `Secret<T>` in AST in addition to MIR Lower + MIR VM + LLVM.
- **Bounded Option B2 (Adopted in `#611`) — Freeze AST Interpreter With No Scheduled Removal**: Freeze `engine_interpreter.cpp` at its post-`#590` feature set, implement new features strictly in `typeck` + `mir_lower` + `mir_vm` + `mir_llvm` with pre-execution `E_AST` rejection, retain 3-engine AST-vs-MIR-vs-native comparison on the frozen feature set, and make future removal a separate evidence-gated decision in `#593`.

| Criterion | Option A: Scheduled Removal | Option B1: Full 3-Engine Parity | Bounded Option B2 (Adopted) |
|---|---|---|---|
| **Phase 2C–3 (`#591`–`#592`) Dev Cost** | Moderate upfront (`600–900` LOC `MirReplSession` before `#591`), zero AST feature growth | **Unsustainable** under `bus factor = 1` (`+406` LOC in `#590` alone, repeated for `#591`–`#592`) | **Lowest immediate cost**: zero AST feature growth in `#591`–`#592`; `MirReplSession` deferred until after `#591`–`#592` |
| **`CL-02` Lowering-Bug Detection** | **Weakened today**: loses the only pre-MIR-lowering reference engine while `mir::verify` catches `0/852` computation mutations and generated oracles are narrow | Preserves AST oracle, but triple-engine work consumes review budget | **Preserved on the frozen feature set** (`--engines=both`, `salus verify`, fuzzers); new features use MIR-vs-native + mandatory hand-derived expected output |
| **Removal Discipline** | Commits to deletion before replacement oracle evidence exists | Never removes AST even if evidence later justifies it | **No scheduled removal**: removal happens in `#593` only if all four evidence criteria are met; otherwise AST stays frozen |
| **REPL Ergonomics** | Full REPL support after Gate 2 | Full REPL support | Default REPL covers frozen feature set and rejects post-freeze cells pre-commit (`E_AST`) without losing earlier bindings |

## 4. Amended Decision (Bounded Option B2 — Freeze Without Scheduled Removal)

### 4.1 Decision

Adopt **Bounded Option B2: freeze `compiler/prototype/typeck/engine_interpreter.cpp` at its post-`#590` feature set (`develop @ 8bfbbea4`), with no scheduled removal**:

1. **No further feature growth in `engine_interpreter.cpp`**: New language features (`#591`, `#592`, and later additions) are implemented only in `typeck`, `mir_lower`, `mir_vm`, and `mir_llvm`. Only security fixes, crash fixes, or freeze-gate maintenance may touch `engine_interpreter.cpp`.
2. **Pre-execution `E_AST` rejection**: Any post-freeze language construct reachable from the entry function is rejected statically by `--engine ast` (including `salus run --engine ast`, `--explore-schedules`, `replay --engine ast`, and `salus test --engines=ast`) with diagnostic `[E_AST]` **before any program output** and naming the engine to use (`--engine mir` / default `salus run`, or `salus build`).
3. **Persistent MIR default `salus repl` and pre-commit rejection in `--engine ast`**: Default `salus repl` (`--engine mir`) runs on a persistent MIR VM session (`mir/mir_repl.cpp`), evaluating both frozen and post-freeze features (`#591`, `#592`, `#629`) while preserving RAII drops, cooperative async scheduling, and protected masking (`<masked>` / `<secret>`). Explicit `salus repl --engine ast` remains backed by `ReplInterpreter` for the frozen feature set; unsupported post-freeze constructs are rejected with `[E_AST]` **before the cell is committed or executed**, naming `salus run` (`--engine mir`), default `salus repl`, or `salus repl --engine native`, so `ReplCellRollback` discards the cell cleanly and all earlier session bindings (including owned values with destructors) remain usable.
4. **Two-engine testing with mandatory hand-derived expected output**: Tests exercising post-freeze features declare `// engines: mir, native` and **must** include hand-derived expected output (`// expect-stdout:`, `// expect-audit:`, or explicit hand-calculated assertions) because they no longer have an AST comparison. `salus test` and `salus verify` record executed engines per case and report `without_ast` counts truthfully (`#607`).
5. **Preserved 3-engine comparison on the frozen feature set**: `--engines=both`, `salus verify`, G2 differential suites, and `ast_vs_mir_fuzz` continue comparing all three engines (`ast`, `mir`, `native`) on every program within the frozen feature set.

### 4.2 Criteria for Any Future Removal Decision (Tracked in `#593`)

Removal is **not scheduled**. Reopening removal in `#593` requires **all four** of the following pieces of evidence; if any single item is missing, the AST interpreter remains frozen:

1. An oracle independent of every Salus execution engine that also covers **user-defined enums, `async` code, and ownership moves across branches and loops** (which `mir_vs_llvm_fuzz.cc` and `test_three_engine_fuzz.py` do not currently cover).
2. Detection results measured on **held-out programs** that were not used to construct or tune that oracle.
3. The **AST-only lowering defect log** (Section 4.3 below), explicitly reporting the time/commit period and volume of `mir_lower.cpp` changes covered.
4. A working MIR-based `salus repl` (Gate 2, `MirReplSession`) together with replay support for existing AST `.salrec` recordings.

Golden files captured by freezing AST output do **not** count as replacement oracle evidence.

### 4.3 AST-Only Lowering Defect Ledger (Evidence for `#593`)

Every `mir_lower.cpp` defect discovered uniquely by comparing AST execution against MIR/native execution (i.e., passing `typeck`, `mir::verify`, and MIR-vs-native agreement while failing AST-vs-MIR comparison) must be appended here with commit SHA, symptom, and affected lowering scope:

| Date | Commit / PR | Period & `mir_lower.cpp` Churn Covered | Defect Summary | Caught Only by AST Comparison? |
|---|---|---|---|---|
| 2026-12-28 | Baseline (`8bfbbea4`, `#611`) | Ledger initialized at AST freeze baseline | No post-freeze entries yet; append each lowering defect found uniquely by AST comparison during `#591`–`#593` | Baseline |
| 2026-12-28 | Phase 4 audit (`8bfbbea4..d8cfa678`, `#608`, `#591`, `#592`) | 3 commits touching `mir_lower.cpp` (`6f52a2fb`, `dbefbb7f`, `d8cfa678`): `+669 / -189` LOC (`858` changed lines); `engine_interpreter.cpp` `+280 / -0` LOC (`4,422 -> 4,702`) strictly for `E_AST` freeze gates | `0` AST-only lowering defects observed on the frozen feature subset across `#608`, `#591`, and `#592` | None (0 defects) |
| 2027-01-01 | Post-M24 audit (`d8cfa678..f9ff8c4e`, `#620`, `#631`, `#633`, `#634`, `#635`, `#639`) | 5 commits touching `mir_lower*` (`c593e038`, `49ccf664`, `ec21278d`, `8abb16d7`, `e6a8cd7f`), modularizing into `mir_lower.cpp` / `mir_lower_expr.cpp` / `mir_lower_internal.hpp`: `+4,351 / -3,854` LOC (`8,205` changed lines); `engine_interpreter.cpp` `+26 / -1` LOC (`4,702 -> 4,727`) strictly for `E_AST` freeze gates | `0` AST-only lowering defects observed on the frozen feature subset across `#620`–`#639` | None (0 defects) |

### 4.4 Phase 4 (`#593`) Removal-Criteria Evaluation and Keep-Frozen Verdict

All four mandatory removal criteria in Section 4.2 were evaluated at `develop @ d8cfa678` and re-evaluated post-M24 after adding the independent external oracle (`tests/fuzz/differential/test_independent_oracle.py`):

| # | Mandatory Criterion (Section 4.2) | Post-M24 Status | Evidence |
|---|---|---|---|
| 1 | Independent external oracle covering user-defined enums, `async` code, and cross-branch/loop ownership moves | **Baseline established** | `tests/fuzz/differential/test_independent_oracle.py` (registered in `tools/verify.py` `safety-pr` and `.github/workflows/prototype-quality.yml`) evaluates synthesized Salus programs combining user-defined unit/tuple/struct payload `enum`s, deterministic `async fn` + `task::scope`, cross-branch/loop RAII `~Lease()` ownership moves, and `.checked_div()` against a standalone pure-Python reference evaluator across MIR, Native Debug, and Native `--release` |
| 2 | Held-out program detection results measured on programs outside oracle construction/tuning | **Baseline established (`60/60`)** | Disjoint deterministic seeds (`20270101` construction: `12` programs; `20270999` held-out: `12` unseen programs) show 100% MIR/Native/Release agreement with the independent Python oracle and `60/60` (`100%`) detection across 5 synthetic fault classes (enum payload, `.checked_div()`, RAII drop omission/reordering, loop arithmetic, async task omission) |
| 3 | AST-only lowering defect ledger with period and `mir_lower.cpp` churn | **Recorded (`0` defects)** | `8bfbbea4..f9ff8c4e` covered 8 `mir_lower*` commits (`8bfbbea4..d8cfa678`: 3 commits, `+669 / -189` LOC; `d8cfa678..f9ff8c4e`: 5 commits, `+4,351 / -3,854` LOC across `mir_lower.cpp`, `mir_lower_expr.cpp`, `mir_lower_internal.hpp`) with `0` AST-only lowering defects on the frozen subset |
| 4 | Working MIR-based `salus repl` (`MirReplSession`, Gate 2) plus replay support for existing AST `.salrec` recordings | **Met (Gate 2 complete)** | Default `salus repl` (`--engine mir`) executes on a persistent MIR VM session (`mir/mir_repl.cpp`) covering post-freeze features (`#591`, `#592`, `#629`, `#633`, `#635`, `#639`), while `salus repl --engine ast` and `salus replay --engine ast` continue supporting the frozen subset and legacy AST recordings |

**Verdict — Keep Frozen**: Although all four criteria now have concrete baseline implementations and CI coverage (Criteria 1–2 established via `test_independent_oracle.py`, Criterion 3 recorded across `8bfbbea4..f9ff8c4e`, Criterion 4 complete via `MirReplSession`), `compiler/prototype/typeck/engine_interpreter.cpp` (`4,727` LOC) **remains frozen (`Keep Frozen`)** with no immediate removal scheduled so the new independent oracle accumulates longitudinal post-M24 observation across future lowering changes while the frozen AST engine remains available as a zero-maintenance pre-lowering differential cross-check on the frozen subset.

- `CL-62` reflects MIR VM as the default engine for `salus run`, `salus test`, and `salus repl` (`#610`, Gate 2), while `--engines=both`, `salus verify`, and explicit `salus repl --engine ast` continue using the frozen AST engine on the pre-freeze subset.
- `tools/check_boundary.py` (`TCB_SOURCE_LINE_EXEMPTIONS`) records an explicit exemption for frozen `compiler/prototype/typeck/engine_interpreter.cpp` from the `#593` `2,500`-LOC monolith ceiling so no mechanical churn is introduced into frozen code.

## 5. Consequences and Known Limits

### 5.1 Consequences

- **Positive**: Stops triple-engine feature duplication across `#591` and `#592`, keeps `salus run` and `salus test` defaulting to Checked MIR VM (`#610`) with truthful engine reporting (`#607`), preserves the only pre-MIR-lowering differential comparison on the existing language surface, and guarantees fail-closed pre-execution rejection (`E_AST`) without losing REPL session state.
- **Costs**: `engine_interpreter.cpp` (~4.5k LOC) remains in the repository as a frozen comparison engine (explicitly exempted from the `#593` ~2,500 LOC monolith ceiling while frozen), and contributors must maintain `// engines: mir, native` + hand-derived expected output for post-freeze features.

### 5.2 Known Limits

- **Explicit `--engine ast` REPL stays frozen**: Post-freeze features (`#591`, `#592`, `#629`) execute interactively in default `salus repl` (`--engine mir`), while explicit `salus repl --engine ast` remains limited to the pre-freeze comparison subset with pre-commit `[E_AST]` rollback.
- **Shared pre-lowering frontend**: The AST interpreter is independent **only** of MIR lowering (`mir_lower.cpp`). It shares parsing, type checking, constant folding, unit conversion, and the cooperative scheduler with the MIR path, so AST-vs-MIR comparison cannot detect common-mode defects in those shared layers.
