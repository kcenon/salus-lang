# Current Status

> **Language**: **English** | [한국어](status.ko.md)

Based on the 2026-11-26 verification baseline (claims register counts and statuses as of 2026-11-30; gate criteria as of 2026-12-06). This page summarizes **what you can rely on today and what is still planned** in one place. Evidence and detailed decisions live in the [Roadmap](../08-roadmap.md); if this page disagrees with the roadmap, the roadmap is authoritative.

## One-Line Summary

Salus is at the **language design draft (v0.1.6) and experimental prototype** stage. You can write, check, run, debug, and build programs with the prototype, but it is not a product (v1) and **must not be used for medical device software or real patient data.**

- Official phase: Track L (language) **P1a (types and simple borrows)**. P0 (syntax experiment) is complete.
- Gates passed: **G0 (kickoff)** only. No gate from G1 (investment decision) onward has a recorded pass.
- Of 78 claims in the claims register, **11 are "Tested"** and 67 are "Design-only"; none is "Evidenced". The tested claims cover unit dimensions, discarded `Result` and futures, coordinate-frame mixing, exhaustive `match` with no null/exceptions, temperature points vs. differences, moves and borrows, numeric conversions, contracts, module boundaries, running only checked programs, and panics on out-of-bounds indexing and integer division by zero—each within a defined scope. Discarded `Result` (CL-08) was promoted after fixing a counterexample surfaced in cross-review. Coordinate-frame mixing (CL-11), contracts (CL-35), and panics on out-of-bounds indexing and division by zero (CL-70) had additional cases added on 2026-11-27, and on 2026-11-30 the owner directed proceeding per control recommendations and updated the pass criteria to promote them. Because their test phases extend beyond P1a, later-phase scope such as DICOM core coordinate values, release comparison, and optimizer configuration was not tested; they were promoted without narrow re-verification and then re-verified by a separate session before commit the same day. Expected-value sources and status-column scopes were checked across 30 cases, and all 22 mutations injected into a copy of the toolchain failed their corresponding cases, with no blocking findings. [Tested claims](../prereg/claims-p1a-tested.md)
- Real participant experiments and medical-domain / regulatory expert reviews stand at 0. All evidence to date comes from automated tests and technical rehearsals. By a 2026-12-06 decision, participant experiments are no longer a gate condition, leaving the value they were meant to test (that the new language's diagnostics are easier to read) as an unproven hypothesis.

## Recent Changes

Many language features have been added since the initial edition of this guide (2026-11-25). On the tooling side, `check --max-errors` now continues checking after errors inside local function bodies, and `run`, recording, and replay reflect `main`'s `Result` return value in the exit code. Usage of the other tools and the VS Code extension is unchanged.

| Area | Newly available | Guide |
|---|---|---|
| Potentially absent values | `Option<T>` / `T?`, `??`, `?.` | [Safety: Optional Values](safety.md#optional-values) |
| Failures | User-defined error types, unqualified `Ok` / `Err`, `Result<void>` return from `main`, rejecting unused `Result` / future bindings | [Safety: Result and ?](safety.md#failures-as-values-result-and-) |
| Medical types | Range types, LOINC / SNOMED CT / KCD codes, integer quantities and `Duration`, `f32`, unit exponents, `mcg` alias and `cc` ban | [Types for Safety](safety.md) |
| Data | Tuples, struct update literals, single-type-parameter structs, `Vec` iteration / removal / `retain` | [Language Tour](language.md#tuples) |
| Methods | `&mut self`, value receiver `self`, async `&self`, type parameters and `Fn` callbacks | [Language: Structs](language.md#structs) |
| Functions | `move` closures, pipe `\|>`, `constexpr fn`, module constants, `return` in expression position | [Language: More on Functions](language.md#more-on-functions) |
| Control flow and arithmetic | `loop` with valued `break`, `i32` remainder `%` / `%=`, `Vec` index reads `v[i]` | [Language: Control Flow](language.md#control-flow) |
| Concurrency | `for await`, `async move`, `Arc<T>`, async functions taking shared struct / `&PatientId` parameters (awaited at call site) | [Concurrency](concurrency.md#async-iteration) · [Safety: Borrowing](safety.md#borrowing) |
| DICOM exercises | Study Root query/retrieve (C-FIND / C-MOVE / C-GET) receiver and request samples, loopback connection built-ins returning failures as values | [DICOM Loopback Exercises](../../examples/dicom/README.md) |
| Guides | End-to-end tutorial, C++ / Rust mapping, quick reference, FAQ, glossary | [Tutorial](tutorial.md) · [C++ / Rust](from-cpp-rust.md) · [Cheatsheet](cheatsheet.md) · [FAQ](faq.md) · [Glossary](glossary.md) |

## What Works Today

The features below work in the prototype and have regression tests.

### Language

| Area | Implemented scope |
|---|---|
| Basics | Modules, functions, `let`/`var`, decimal/hex/binary integer literals, `i32`/`i64`/`u8`/`u16`/`u32`/`f32`/`f64`/`bool`/`str`/`String`, `if`/`return` expressions, `while`, `for` (arrays, integer ranges, shared-borrowed `Vec`), `loop` (valued `break`), `break`/`continue`, `i32` remainder `%`, explicit `f64` NaN/infinity and finiteness checks on unit quantities, unitless `f64` min/max, module `const` and `constexpr fn` |
| Data | Structs (fields, update literals, associated functions, sync/async `&self` and `self` methods, sync `&mut self`, destructors), single-type-argument generic structs (fields, literals, sync receiver methods), enums (all three variant forms), fixed-length arrays, tuples (positional access and destructuring), `Vec<T>` (construction, push, length, index read, shared iteration, remove, `retain`) |
| Patterns | Exhaustive `match` (whole-value binding, integer ranges, strings, enums, `\|`, guards), `if let`, `while let`, `let ... else`, dereferencing pattern-bound scalars from borrowed elements (`*measured`) |
| Functions | Named arguments, defaults, local functions, sync generic receiver methods (explicit type arguments and scoped `Fn` callbacks), non-capturing and sync `move` closures, pipe operator `\|>`, `pre`/`post`/`assert` contracts |
| Safety types | `f64`/`i32`/`i64` unit quantities (20 canonical units, integer exponents, `mcg` alias, explicit conversions), `Duration`, integer- and `f32`-based nominal range types, `f32` unit checking, code systems `Code<Loinc>` / `Code<Snomed>` / `Code<Kcd<8\|9>>` (syntax and check-digit validation), temperature point vs. difference distinction, coordinate frames `Lps` / `Ras`, protected values `Phi` |
| Ownership | Move checking, destruction order (normal exit and panic), shared borrows (`&Struct`, `&str`, `&PatientId`; shared parameters on async functions only when awaited at call site), local `String` lifetime checking and explicit cloning, exclusive receiver (`&mut self`) |
| Failures | `Result<T, E>`, contextual `Ok(...)`/`Err(...)` construction and patterns, unit success `Ok(())`/`Ok()`, `?` (default `Error` or user-defined error structs/enums), panics and unwinding |
| Optional values | `Option<T>` and `T?`, `Some(...)`/`None` construction and patterns, `??` fallback, `?.` chaining, equality for comparable payloads |
| Concurrency | `async`/`.await` (including directly awaited shared receivers and shared struct parameters), `for await` on nominal producers, `async move` owned futures, discarding borrow-free direct async calls with `let _ =`, `Arc<T>` shared-ownership handles, task scopes, `Channel<i32>`, CPU jobs and priorities, virtual clock and timeouts, `AtomicI32` |
| Modules | Local module imports (alias, selective, wildcard, re-export), module `const` typing and compile-time evaluation, visibility checking |

### Tools

| Tool | Status |
|---|---|
| Three engines | AST interpreter, MIR interpreter, LLVM native build; compare results on the same source via `test --engines=both` |
| Testing & traceability | `#[test]`, requirements traceability (`trace`), Git change impact analysis (`trace --impact`), project verification (`verify`) |
| Debugger | Breakpoints (conditional and hit-count), stepping, variables and call stack, break on panic, data breakpoints, multi-file, live body reload |
| Schedule exploration | Explores task interleavings to find and reproduce failing schedules |
| Execution recording | Encrypted recording and replay, debugger replay, self-recording in built executables |
| REPL, formatting | AST and native REPL, `fmt` |
| VS Code extension | Diagnostics, run, Test Explorer, debugging, go-to-definition, formatting, schedule exploration, recording replay; VSIX for macOS arm64 and Linux x86-64 |

### Verified Numbers

| Item | Result |
|---|---|
| Baseline verification (`tools/verify.py`) | 55/55 cases passing |
| Design-syntax parse check on design docs & examples | 107/107 passing (157/157 including the 50 examples in this guide) |
| Prototype typecheck on design docs & examples | Out of 107: 73 passing, 6 matching expected diagnostics, **20 blocked**, **1 diagnostic mismatch**, 7 deferred to long-term roadmap. "Matching expected diagnostic" means the marked diagnostic was emitted, not that the entire block was checked (the README imaging gateway stops at the line 65 diagnostic without checking the rest of the body). When checking a function body ends with a diagnostic, the prototype does not check subsequent statements in that function (except local function bodies, move checks on prior statements, and unused `Result` binding diagnostics). The 1 diagnostic mismatch is §2.10 line 288, where the doc expects `E_BORROW` but the prototype emits `E_TYPE` because value-returning `spawn` is not implemented. For the 50 examples in this guide, all 41 runnable examples produce identical output across all three engines and all 9 error examples emit the marked diagnostic on the indicated line |
| Unit-conversion oracle comparison | 398 cases (each on MIR and native) |
| Semantic-equivalence preregistered cases (G2 prep) | 16/16, observation-point lower bound 24/24 (Linux x86-64 QEMU, normal build) |
| P0 hazard controls | 13 verified by execution, 10 design-link verified only |
| Claims-register test suite (`tests/claims`) | Cases for all 11 "Tested" claims pass, and 17 mutation tests verifying that the suite catches wrong expectations and faulty toolchain behavior pass. The 8 claims and toolchain fixes promoted on 2026-11-26 underwent independent cross-review and narrow re-verification; the 3 promoted on 2026-11-30 (CL-11 coordinate frames, CL-35 contracts, CL-70 indexing/divide-by-zero panics) were promoted without narrow re-verification and re-verified by a separate session before commit the same day (all 22 mutations caught, no blocking findings) |

**What "20 blocked" and "1 diagnostic mismatch" mean.** Among the 107 examples in the README, design documents [01](../01-concept.md)–[07](../07-regulatory.md), and `examples/`, design illustrations show what the finished product aims to support. Twenty of them cannot yet reach their expected diagnostic or the end of the block in the prototype because they hit an earlier diagnostic. The 1 diagnostic mismatch (§2.10) is line 288, where the doc marks `E_BORROW` but the prototype emits `E_TYPE` (value-returning child tasks are not supported). "Matching expected diagnostic" means the marked diagnostic fired, not that the rest of the block was checked—for example, the README imaging gateway matches `E_BORROW` on the line 65 closure header, which is the only diagnostic emitted for that block, leaving the line 65 `.on_store` call and lines 66–75 (including undeclared `journal.receive`) unchecked; a copy with a type error injected into that body produced only the same single diagnostic. Ten of the blocked cases fail to parse unimplemented syntax, and the rest require standard/medical libraries such as `Scp` and `Client` or Borrow Checking Phase 2. Driving the blocked count toward 0 is one of P1a's exit criteria. Diagnostic mismatches represent divergences between docs and prototype, so markers are not edited just to lower the count; causes and match conditions are recorded instead. Do not copy examples from the design documents expecting them to run today—use [Language Tour](language.md) as the reference for runnable syntax.

Per-source checking status is tracked in [Next Work Order in Roadmap](../08-roadmap.md#sequence-of-next-tasks) and [Document Typecheck Record](../prereg/p1a-doc-typecheck.md).

The full repository regression command `python3 tools/verify.py --full` also verifies that every `test_*.py` under `tests/` and `review/` is either included in a step or listed with a justification in the exclusion list. Toolchain C++ line/branch coverage is measured with `python3 -B tools/coverage.py`. Run 1 (2026-11-27) measured 71.3% line / 57.7% branch across the 8 default suites taking an executable path, and 95.1% line / 85.3% branch including `tests/prototype/test_cli.py`; Run 2 (`8a85a6e`, after adding tests) measured 71.7% line / 58.0% branch, and 95.2% line / 85.3% branch with `cli`. Coverage only indicates that a line executed once, not that its behavior was asserted; thresholds are not yet set. Source mutation testing runs via `python3 -B tools/mutate.py`: in Run 1, 93 of 356 mutations in `ownership.cpp` (move/borrow checking) and 47 of 239 mutations in `units.cpp` (unit dimensions) survived all tests. After adding tests or recording equivalent mutants (2026-11-28), remaining survivors were 8 in `ownership.cpp` (caught by `cli` tests outside the selected judgment suite) and 5 in `units.cpp` (introducing undefined behavior absent from the original and thus not pinned by tests). Hazard-control acceptance scenarios (`python3 -B tools/acceptance.py`) split the 13 execution-linked controls (HZ-P0-01 through HZ-P0-13) into 35 clauses, executing 33 across all three engines (160 expanded scenarios passing) and recording 2 as "no evidence" with reasons. The 10 controls without scenarios (HZ-P0-14 through HZ-P0-23) are all `design_only` rows without linked runtime cases. `python3 -B tools/quality.py` aggregates these results with sources into a single table. Baseline Run 1 was measured at `8a85a6e` from unsandboxed full-regression output (`verify.py --full --json`); because this machine lacks a Rust toolchain, it is a partial baseline omitting the 7 Rust-dependent steps with justification, with all 46 executed steps passing (mutation values read from an earlier commit's output file and marked "stale"). Baseline Run 2 was measured on 2026-12-06 at `eb01755` under the same conditions—the same 7 steps omitted, all 47 executed steps passing—with Coverage Run 3 at the same commit measuring 73.1% line / 59.5% branch for the default suites and 95.2% line / 85.4% branch including `cli`; mutation testing was not rerun. [Testing the Toolchain Itself](../08-roadmap.md#testing-the-implementation-itself) · [Toolchain Quality Metrics](../prereg/toolchain-quality.md)

## What Is Still Missing

### In the Language

- Generic free functions and enums, multiple type parameters / associated functions / destructors on generic structs, generic async methods, `concept`, and compile-time array evaluation
- General struct `&mut` references, storing references, borrows passed to tasks, shared enum parameters (`a: &Alarm`), non-scalar dereferencing, and `*r = v`. Borrow Checking Phase 2 is planned for P3. [Roadmap 8.5 & 8.10](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker)
- Additional standard collections, index assignment on arrays and `Vec` (`v[i] = x`), remainder on floats, `i64`, and unit quantities
- `f64`-based range types, code systems outside LOINC / SNOMED CT / KCD and terminology-release lookup, clinical aliases beyond `mcg` and forbidden abbreviations beyond `cc`, and `Phi` `reveal` with audit integration
- Safety class profiles (`#![safety_class(B)]`), `unsafe`, and FFI

### In Libraries

The imaging gateway, HL7, FHIR, and DICOM examples in the README and design docs are **product design illustrations** and do not run today. `std.net`, `med.hl7`, `med.fhir`, `med.pacs`, and `med.workflow` are not yet implemented. Only the following experiments exist in the repository:

- A rehearsal accepting HL7 ADT A01 and producing ACK, FHIR Patient, and audit logs (compared against a Rust implementation): [M2 A01](../prereg/m2-a01-equivalence.md)
- DICOM loopback exercises: C-ECHO, uncompressed CT C-STORE, and Study Root query/retrieve (C-FIND, C-MOVE, C-GET), restricted to synthetic data and plaintext loopback, verified bidirectionally against both pynetdicom 3.0.4 and DCMTK 3.6.9. [`examples/dicom/`](../../examples/dicom/README.md)

### In Tools

- Production toolchain commands `new`, `lint`, `doc`, `sbom`, `audit`, `evidence`, and `build --release` (signing, hardening, stripping debug hooks) are design-only.
- The guarantee that release binaries strip debug and tracing hooks (CL-01) is a design goal. Current `salus build` outputs are for development use only.
- Linux x86-64 is the only planned officially supported target. macOS arm64 is a development environment, and Windows has not been tested.
- Hot-reloading function bodies in native execution is available only in the REPL.

## Roadmap

```text
[G0 통과] ─┬─ 트랙 L: P0(완료) → P1a(진행 중) → [G1] → P1b → P2 → [G2] → P3(MVP) → [G3] → P3b → [G3b] → P5 → [G4] → v1
           └─ 트랙 M: M1 → M2·M3 → M4 …   (어느 언어에서나 쓸 의료 시험 자산)
```

| Phase | Goal | Status |
|---|---|---|
| P0 Syntax experiment | Finalize syntax, parse doc examples, AST interpreter | Complete |
| **P1a Types and simple borrows** | Types, units, Phase 1 borrow checking, MIR interpreter | **In progress.** 20 blocked doc examples, 1 diagnostic mismatch, and Phase 2 hazard analysis remain |
| G1 Investment decision | Decide whether to continue based on remaining schedule estimate, alternative comparison, and product development process | In preparation. Participant comparison against Rust is no longer a condition as of 2026-12-06 (0 participant observations) |
| P1b Debugger | REPL, DAP, recording/replay, scheduler | Early prototype implementation exists; phase formally follows G1 |
| P2 Native | LLVM backend (Linux x86-64), hardening, differential testing | Early prototype implementation exists; phase formally follows G1 |
| P3 Medical phase 1 (MVP) | `std.net`, HL7 v2 + MLLP, FHIR R4 client, Borrow Checking Phase 2 | Not started |
| P3b PACS receive | DICOM core, C-ECHO/C-STORE SCP, imaging gateway | Not started (loopback experiment only) |
| P4 PACS query/retrieve (post-v1) | C-FIND/C-MOVE/C-GET, mini PACS, DICOMweb, de-identification | Not started (query/retrieve loopback experiment only) |
| P5 Regulatory tooling | Safety class profiles (A/B), traceability, SBOM, evidence package | Not started |
| **v1** | Toolchain capable of building Class A/B medical software (interface engine, PACS gateway) | Requires completing P0–P3b and P5 |
| Beyond | PACS query/retrieve (P4), 3D rendering, GUI, `import cpp`, Class C applicability | Long-term roadmap; unscheduled |

Two things to keep in mind:

1. **The project will not halt solely for lack of participant observations.** G1 decides whether to continue investing in Track L. A participant comparison experiment against Rust was originally preregistered to measure diagnostic value, but because this is a solo project and recruiting participants is difficult, that experiment was removed from G1's conditions on 2026-12-06. G1 is instead judged on remaining schedule estimate (12-month acceptance ceiling), alternative comparison, and development process. If the estimate exceeds the ceiling and the alternative comparison favors stopping—or if a participant experiment is run and fails to support the hypothesis—Track L may stop, in which case Track M's medical test assets will still be finished for use with other languages. The claim that diagnostics are easier to read remains unverified with human participants. [Decision Log](../08-roadmap.md#815-decision-log)
2. **There is no fixed calendar schedule.** Durations will be set after measuring actual velocity at G1.

## Known Anomalies

| ID | Description | Status |
|---|---|---|
| ANO-003 | On Linux x86-64 QEMU, the native handler once exceeded the 250 ms ACK limit | Open (cause unconfirmed) |
| ANO-004 | In the same environment, 16 sanitizer-instrumented native cases terminated due to out-of-memory | Environment limit; not counted as passing |
| ANO-007 | Dividing `f64` by 0 halts with `division by zero` on all three engines, whereas the design (03 §3.3) stated floating-point division followed IEEE 754. On 2026-11-29 the owner directed proceeding per control recommendations, and on 2026-11-30 the design doc was aligned with the prototype's halting behavior. Toolchain unchanged | Awaiting fix verification (separate session re-ran the repro table with matching results; no closure record yet) |
| ANO-008 | Bodies of never-called generic methods were not checked. Statements completely unrelated to `T` (undeclared names, type errors like `let x: i32 = true;`) are now rejected at definition site. Entanglement is approximated conservatively by token: any statement sharing a token (including type, variant, or method names) with a statement touching `T` is skipped, and at most one diagnostic per method is reported. Statements touching `T`, signatures, preconditions, effect checks, and bodies of uncalled `F: Fn` callback methods are still checked only at specialization (call) time | Awaiting fix verification (remaining scope exists) |
| ANO-010 | Reassigning a `var` holding an unread `Result` silently dropped the first failure (severity critical, provisional). Every path must now read the value before overwriting, and the last assigned value must be read before leaving the `var`'s declaring scope (including `return`/`break`/`continue`). Paths exiting via `?` propagation or panic, unread initial values on early exit, values inside tuples/fields, and uncalled `move` closures that captured a `Result` are still not checked | Awaiting fix verification (remaining scope exists) |
| ANO-011 | Calling a nonexistent method or reading a nonexistent field on a captured local inside an async closure emitted an owning-capture `E_TYPE` on the closure header instead of `E_NAME` (severity unclassified, pending `kcenon` triage). Undeclared methods/fields are now reported as `E_NAME` at the call/access site, while genuine shared-borrow captures in the same closure still report `E_BORROW` first | Awaiting fix verification |
| ANO-012 | Binding a `move` closure that mutates captured values (`FnMut`) with `let` is rejected at the binding site with `a FnMut closure must be bound with var` (`E_TYPE`) even if never called. 02 §2.9 says "bind with `var` to call it," making the prototype stricter than the prose. This guide's [closure table](language.md#capturing-closures-and-pipes) specifies `var`, matching the prototype (severity unclassified, pending `kcenon` triage) | Open (undecided whether to update doc or toolchain; toolchain unchanged) |

ANO-005 (rejecting lossless integer-to-`f32` conversion) and ANO-006 (accepting unused `Result` bound to a name; severity critical, confirmed on 2026-11-30 removing provisional status), both found while writing claim tests, have been fixed and sit in "awaiting fix verification" alongside ANO-001 and ANO-002 pending closure records. ANO-009 (an `E_SPACE` message for `flip_xy` with the wrong source frame suggesting a transform the toolchain itself rejects) had its guidance text fixed and is also "awaiting fix verification". The full list and severities are in the [Anomaly List](../anomalies.md).

## Recommendations When Trying Salus

- Use it for learning, evaluation, and language experimentation with synthetic data only.
- Verify important behavior across all three engines with `salus test --engines=both`.
- Syntax and behavior may change between versions; there are no compatibility guarantees yet.
- Sentences tagged with markers like `[CL-01]` in documentation represent "guarantees the product aims to satisfy." Check the status column in the [Claims Register](../../spec/claims.md) to see what holds today. Even "Tested" means sample cases pass, not a production-grade assurance.

## Further Reading

| What you want to know | Document |
|---|---|
| Next tasks and per-gate evidence | [Roadmap: Where the Next Session Resumes](../08-roadmap.md#where-to-resume-in-the-next-session) |
| Conditions, limits, and verification means for each guarantee | [Claims Register](../../spec/claims.md) |
| Critical review of the design and resulting decisions | [Conservative Review](../09-conservative-review.md) |
| Why a new language and what the alternatives are | [Roadmap 8.8](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language) |
| Short answers to common questions | [FAQ](faq.md) |
| Definitions of terms used in the docs | [Glossary](glossary.md) |
