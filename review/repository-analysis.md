# Salus Repository Analysis

> **Language**: **English** | [한국어](repository-analysis.ko.md)

For the later review, see [the 2026-12-15 findings, implementation plan and measurements through `d41e7d1`](quality/quality-d41e7d1.md).

Point-in-time record as of 2026-12-06 at `eb01755` on `develop`. The previous edition was based on `5003b86` on `main` (2026-11-25); the largest changes since then are promoting 11 claims to "tested" and adding toolchain quality tools (coverage, mutation, acceptance scenarios, metric collection). Tests were run on macOS arm64. Because this machine has no Rust toolchain, stages requiring Rust were not executed. Raw figures are in [Quality Metrics Baseline `eb01755`](quality/quality-eb01755.md).

> [!NOTE]
> **Historical Snapshot Notice**: This document preserves the 2026-12-06 (`eb01755`) baseline metrics. Subsequent tracks modularized `engine.cpp` into `engine_checker*.{hpp,cpp}` and `engine_interpreter.cpp` (~54k C++ compiler lines), added 23 `stdlib/salus/` modules plus `runtime/abi/` C99 shims and `kcenon` C++20 adapters, promoted **23 claims to `Evidenced`**, and formally closed all **12 anomalies (`ANO-001`–`ANO-012`)**. For current status and live links, see [Current Status](../docs/guide/status.md) and [P1a Exit Evidence](../docs/prereg/p1a-exit-evidence.md). Source file links in the table below have been updated to the modularized file layout.

## Current Stage

Salus is a safety-first systems language targeting medical systems first. It has design draft v0.1.6 and a working prototype. The official stage is P1a, covering types and simple borrows. G0 pass and P0 completion are recorded; there is no pass record yet for the next gate, G1. Among 78 entries in the claims ledger, 11 are "tested" with explicit scope, 67 are "design-only," and 0 are "evidenced." There are 99 open issues (#8–#106), 16 of which are in the P1a milestone. [Current status](../docs/guide/status.md#one-line-summary) · [Roadmap](../docs/08-roadmap.md#where-to-resume-in-the-next-session) · [Claims ledger](../spec/claims.md) · [Phase tracking issue #32](https://github.com/kcenon/salus-lang/issues/32)

## Implementation Architecture

| Layer | Implementation |
|---|---|
| Frontend | A C++20 parser and module linker parse `.sal` sources into an AST. `Checker` resolves names, types, and effects and invokes move checking. Analysis results are shared by both AST execution and MIR lowering. [CLI entry](../compiler/prototype/cli/main.cpp) · [Type checking](../compiler/prototype/typeck/engine_checker.hpp) · [Move checking](../compiler/prototype/typeck/ownership.cpp) |
| Execution | The AST interpreter executes the checked tree directly. The MIR interpreter executes lowered instructions. Native builds lower the same MIR to LLVM IR text and link the static runtime with `clang++`. [AST execution](../compiler/prototype/typeck/engine_interpreter.cpp) · [MIR lowering](../compiler/prototype/mir/mir_lower.cpp) · [MIR execution](../compiler/prototype/mir/mir_vm.cpp) · [Native build](../compiler/prototype/codegen/native_build.cpp) |
| Developer tools | `.salproj` specifies entry points and verification scope. The CLI and VS Code extension connect diagnostics, tests, go-to-definition, MIR debugging, and execution recording/replay. Requirement IDs can also be traced to implementation and verification tests for change-impact analysis. [Tools guide](../docs/guide/tools.md) · [VS Code](../editors/vscode/README.md) |
| Verification assets | `spec/` manages design grammar, diagnostics, hazards, and guarantees. `review/` holds independent unit oracles, ownership semantics models, Rust comparison implementations, and medical protocol rehearsals. `tests/claims` holds reject/accept cases for "tested" claims, and `tests/acceptance` holds acceptance scenarios for hazard controls. [Verification strategy](../docs/08-roadmap.md#86-verification-strategy) · [Prototype CI](../.github/workflows/prototype-units.yml#L24) |
| Toolchain quality tools | `tools/verify.py` runs case and regression stages (`--fast`, `--changed`, `--full`), while `tools/coverage.py`, `tools/mutate.py`, and `tools/acceptance.py` measure line/branch coverage, source mutation, and acceptance scenarios. `tools/quality.py` aggregates these results with provenance into a single table. [Toolchain quality metrics](../docs/prereg/toolchain-quality.md) |

The prototype C++ source is about 39k lines. `engine.cpp` (9,890 lines) combines the type checker `Checker`, AST interpreter, and REPL session, followed by `parse.cpp` (3,734 lines) and `mir_llvm.cpp` (3,279 lines). MIR instructions directly include operations for units, protected values, coordinate frames, jobs, and `Vec`, such as `Scale`, `Protect`, `AffineFlip`, `SpawnJob`, and `VecRetainKeep`. [MIR instructions](../compiler/prototype/mir/mir.hpp#L74)

Units and coordinate frames are type-checked, and outputting protected strings or reusing moved values is rejected. Contracts, array bounds, drop order, and task scheduling can also be verified on executable cases. Since the previous edition, `Option` and `?.`, user-declared error types, range types and code systems, tuples, `&mut self`, `move` closures, `for await`, `Arc<T>`, `loop` and `%`, and `Vec` indexing, removal, and `retain` have been added. [Recent changes](../docs/guide/status.md#recent-changes) · [`Vec` regression test](../tests/prototype/test_cli.py#L5765)

## Verification Results

Results of running `python3 -B tools/verify.py --full --json` outside the sandbox at `eb01755` (about 35 minutes). Declaring `cargo` and `rustc` absent omitted 7 stages (`rust`, `m2-live`, `m2-salus`, `m2-network`, `m2-restart`, `comparison`, `pilot`) with reasons, and all 47 executed stages passed. Figures reflect executed stages only; omitted stages are not counted as passing.

| Stage | Result |
|---|---|
| Core acceptance cases | 55/55 passed. P0 hazard controls: 13 verified by execution, 10 verified by design linkage only |
| `cli` (`tests/prototype/test_cli.py`) | 693 tests, 11 skipped, 0 failed |
| `g2-engines` · `g2-parity` (executor parity) | 108 tests (1 skipped) and 15 tests, 0 mismatches |
| `claims` · `claims-harness` | Cases for 11 "tested" claims passed. 17 harness tests verifying detection of mismatched expectations and faulty compiler behavior (including 1 unchanged control) passed |
| `acceptance` (hazard-control acceptance scenarios) | 160 expanded scenarios passed. 2 of 35 clauses ungrounded, 10 controls without scenarios |
| Prototype check of documentation examples | Of 157 items: 114 passed, 14 expected-diagnostic match, 22 blocked, 7 deferred. All 50 guide examples have zero blocks |
| 5 sanitizer stages | All passed, 0 findings (including `sanitizer-cli` 693 tests and `sanitizer-engines` 108 tests) |
| 4 VS Code extension stages | `editor-lint` 9, `debug-adapter` 174, `test-explorer` 8, `editor-modules` 37 passed. Source manifest is `0.39.0`; the last installed build verified is `0.33.0`. [Source manifest](../editors/vscode/package.json#L5) · [Installed baseline](../docs/08-roadmap.md#L28) |

Coverage measured at the same commit and prior mutation results are as follows.

| Metric | Value |
|---|---|
| Line/branch coverage, 8 default suites | Line 73.1% (21542/29455), branch 59.5% (14226/23923). [JSON](quality/coverage-eb01755-default.json) |
| Line/branch coverage, default + `cli` (excluding 1 pty test) | Line 95.2% (28036/29455), branch 85.4% (20433/23923). [JSON](quality/coverage-eb01755-with-cli.json) |
| `ownership.cpp` mutation | Post-triage score 97.7% (334/342), 8 survived, 12 recorded equivalent. From `08cacaa`. The target file is unchanged, but `engine.cpp` and tests changed after measurement, so the value is stale |
| `units.cpp` mutation | Post-triage score 97.9% (228/233), 5 survived, 5 recorded equivalent. Stale under the same conditions |

Coverage indicates only that a line executed at least once, not that a test verified its behavior. No thresholds are registered.

## Identified Gaps

1. **P1a exit evidence remains incomplete.** Of 107 design examples, the prototype cannot check 22 to completion and 7 are deferred as long-term items. Each of the 22 blocked originals is linked to a tracking issue. Some unblock by adding doc-check declarations (`Scp.accept` #8, `v251` input types #15, input contexts #93, #96, #98), some require compiler features (dereference in pattern guards #92, `move` closures as method arguments #9, `concept` #34, `derive` #29), and the rest belong to later phases (standard/medical libraries, supervisor, debugger API module boundaries, safety-class profiles). Second-pass hazard analysis and exit-decision evidence consolidation (#16) also remain. [Blocked originals and tracking issues #35](https://github.com/kcenon/salus-lang/issues/35) · [P1a exit criteria](../docs/08-roadmap.md#sequence-of-next-tasks)
2. **Known gaps exist outside the scope of "tested" claims.** Reassigning a `var` holding an unread `Result` silently discards the failure of the first call without a diagnostic (#14). Rejecting discarded `Result` (CL-08) is marked "tested," but this path is not in the test cases. Data-race prevention (CL-07) and deserialization checks for range types (CL-12) lack verification mechanisms and remain "design-only" (#11, #10).
3. **Both the analysis shared by all three executors and per-executor implementations must be verified separately.** Even a single `Vec.push` is affected by type checking and move rules and has separate execution implementations in AST, MIR, and native. Output-parity tests catch divergence across paths, while independent oracles and expected-diagnostic tests are needed to catch bugs shared across paths. [MIR `Vec` execution](../compiler/prototype/mir/mir_vm.cpp#L970) · [Native `Vec` lowering](../compiler/prototype/codegen/mir_llvm.cpp#L1821) · [Independent oracle CI](../.github/workflows/prototype-units.yml#L58)
4. **A large share of coverage comes from the single CLI test suite.** Omitting `cli` drops line coverage from 95.2% to 73.1%. `scheduler.cpp` stays at 75.7% line / 64.7% branch even with `cli` included. In mutation testing, the 8 surviving mutants in `ownership.cpp` are killed by the full `cli` suite but lie outside the selected judgment suite. [Handling surviving mutants](../docs/prereg/toolchain-quality.md#processing-measurement-1-survivors)
5. **Some stages are unverified on this machine.** The 7 Rust comparison and M2-series stages were again not run. CI runs only on pull requests targeting `main`. Linux x86-64 QEMU observations still have 1 ACK exceeding 250 ms (ANO-003, #12) and an out-of-memory termination of an instrumented native test (ANO-004, #13), which were not re-run for this analysis. [Anomalies list](../docs/anomalies.md#L20)
6. **Fixed anomalies have no closure records.** Of 8 open anomalies, 7 are "awaiting fix verification" and 0 are closed (#100).
7. **Human observations and expert reviews stand at zero.** All evidence so far comes from automated tests and technical rehearsals. HL7 A01 processing and DICOM loopback are synthetic-data experiments; production medical libraries, release hardening, and regulatory evidence packages remain planned. [Library and toolchain scope](../docs/guide/status.md#what-is-still-missing)
