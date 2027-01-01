# Salus System Architecture Guide

> **Language**: **English** | [한국어](architecture.ko.md)

This guide presents the unified system architecture of **Salus** — how its language front-end, three execution engines, compile-time medical safety guards, 24 standard library modules, dual native runtime backends, and continuous verification gates fit together as one cohesive system.

---

## 1. End-to-End System Stack

Salus is organized into **four horizontal architectural bands** coupled to a vertical **Continuous Verification Rail** spanning language semantics, multi-engine parity, regulatory traceability, and memory/concurrency sanitizers.

![Salus End-to-End System Stack](images/diagrams/system-overview-layers.svg)

When design goals conflict, Salus enforces a strict priority order defined in [01. Concept](01-concept.md):

```text
Safety (Patient Harm Prevention) > Semantic Equivalence > Explicitness > Performance > Conciseness
```

This hierarchy drives concrete architectural invariants across the stack: integer overflow checks stay enabled even in `--release` binaries, `dev::` debug APIs are rejected across all build modes rather than silently stripped, and implicit cross-scale unit coercion is forbidden at compile time.

---

## 2. Compiler Pipeline & Three-Engine Execution Triad

Rather than maintaining separate implementations for scripting, debugging, and deployment, Salus compiles every module once through a self-contained **C++20 static front-end** (`compiler/prototype/`) and executes the checked semantics across three engines:

![Salus Language & Toolchain Architecture](images/diagrams/salus-architecture.svg)

| Stage / Engine | Implementation | Primary Role | Key Properties |
|---|---|---|---|
| **Front-End & Static Checker** | `frontend/parse.cpp`, `frontend/units.cpp`, `typeck/ownership.cpp` | Lossless CST, NLL borrows, UCUM, `Lps`/`Ras`, `Phi<T>` | Zero external C++ dependencies; rejects invalid code before any engine runs (`CL-62`) |
| **AST Interpreter** | `typeck/engine.cpp`, `typeck/engine_interpreter.cpp` | Fast edit-run loop, `#[test]`, interactive REPL | Covers 100% of prototype syntax as reference baseline |
| **MIR VM** | `mir/mir_lower.cpp`, `mir/mir_vm.cpp` | DAP debugger, live hot reload, `--explore-schedules`, `.salrec` replay | Executes checked MIR with virtual clock determinism and XChaCha20 encrypted tapes |
| **LLVM Native AOT** | `codegen/mir_llvm.cpp`, `codegen/native_build.cpp` | Standalone ELF / Mach-O executables via `salus build` | Deterministic IEEE-754 (no FMA merging), `--release` hardening, prioritized worker pool |

![Dual-Execution Pipeline & Differential Equivalence](images/diagrams/dual-execution-pipeline.svg)

To prevent debug and release divergence (`CL-01` & `CL-02`), native `--release` binaries omit language debugging hooks at IR generation time while preserving identical arithmetic, bounds, contract, and panic semantics verifiable via `salus test --engines=both` and reversible native `--record` → MIR `salus replay --debug` workflows. See [04. Dual Execution](04-dual-execution.md) for the target release hardening design.

---

## 3. Defense-in-Depth Medical Safety Architecture

Salus embeds clinical domain invariants directly into the type system and pairs them with uniform runtime guards, supervisor fault isolation, and an explicit external hardware boundary:

![Five Defense Layers of the Salus Safety Model](images/diagrams/safety-defense-layers.svg)

1. **Dimensional & Clinical Types (Layer 1 — Zero Runtime Cost)**:
   - **UCUM Units** (`f64[mg]`, `f64[mL/h]`): Incompatible dimensions or implicit scale coercion (`mg` ↔ `g`) fail with `E_UNIT`; hazardous `cc` notation is rejected (`CL-03`, `CL-17`).
   - **Coordinate Frames** (`Point3<Lps>` vs. `Point3<Ras>`): Mixing DICOM LPS and NIfTI/3D RAS frames triggers `E_SPACE`; conversion requires explicit `Affine::<Ras, Lps>` transforms (`CL-11`).
   - **PHI Isolation (`Phi<T>`) & Pinned Secrets (`Secret<T>`)**: Plaintext logging or network sinks trigger `E_PHI`; pure transformations (`Phi::map`) preserve protection, while explicit `reveal(reason)` requires a non-empty reason and emits mandatory audit entries (`CL-04`, `CL-10`, see prototype ceiling in [safety-manual.md](safety-manual.md)). Heap-pinned move-only `Secret<T>` zero-on-drop and constant-time comparison are `Tested` (scope stated, `CL-43`).
   - **Nominal Ranges & Terminologies**: `HeartRate`, `loinc!`, `snomed!`, and `kcd!` enforce value domains and distinct code-system types at compile time (`CL-12`).
2. **Ownership, NLL Borrowing & Deterministic Unwind (Layers 1–4)**:
   - Single ownership with non-lexical lifetimes (`&T` / `&mut T`) and disjoint struct field borrows prevent aliasing bugs and data races (`CL-05`, `CL-07`).
   - On normal scope exit or catchable task panic, destructors (`~T()`) execute in reverse order after notifying supervisors first (`CL-34`, `CL-76`; `Secret<T>` `-O3` drop/unwind zeroization is `Tested` with scope limits in `CL-43`).

![PHI Information Flow & Ownership Destruction Lifecycle](images/diagrams/phi-ownership-flow.svg)

---

## 4. Standard Library & Flat C ABI Runtime Bridge

The 24 prototype modules in `stdlib/salus/` are organized into three cleanly separated tiers so **16 3-engine modules** (`9` pure-Salus computation/protocol modules + `7` built-in runtime / `LiveIo` modules: `cli`, `crypto`, `env`, `fs`, `json`, `net`, `tui`) run identically across AST, MIR, and LLVM AOT, while **8 native-FFI modules** (`audit`, `db`, `dicom`, `framing`, `http`, `log`, `pool`, `tls`) cross an exception-free `extern "C"` boundary (`runtime/abi/salus_rt_*.h`) and fail closed with `E_RUNTIME` when invoked in AST/MIR interpreters ([Stdlib Engine Matrix](guide/stdlib.md#execution-engine-compatibility-matrix-16-3-engine-vs-8-native-ffi-modules)):

![Standard Library Architecture (24 Modules Across 3 Tiers)](images/diagrams/stdlib-module-architecture.svg)

Below the nine C ABI headers, callers select between two ABI-compatible native link targets without altering `.sal` source code:

![Runtime Bridge Architecture: Standalone C99 vs kcenon C++20/C++23](images/diagrams/runtime-abi-layers.svg)

- **Default Standalone C99 Shims (`libsalus_rt.a` + `*_shim.c`)**: `libsalus_rt.a` (`23` C++20 runtime core `.cpp` files + `monocypher.c`) paired with self-contained C99 shims (`5` `stdlib/salus/*_shim.c` files) for OpenSSL `3.0+` TLS/HTTPS, SQLite3 WAL, DICOM Part 10 / PS3.15 de-identification, and separated audit/log channels — zero external C++ dependencies and offline CI reproducibility.
- **Opt-In `kcenon` C++20/C++23 Adapters (`--backend kcenon`)**: Optional static-link adapters (`runtime/adapters/kcenon_*.cpp`, global C++20 + C++23 for `pacs_bridge`; OpenSSL `>= 3.5` when `network` is enabled) spanning 9 `kcenon` repositories (`common_system`, `thread_system`, `container_system`, `database_system`, `network_system`, `logger_system`, `monitoring_system`, `pacs_system`, and `pacs_bridge`), resolved natively in C++20 without invoking Python (see [kcenon Runtime C ABI](runtime/kcenon-runtime-abi.md)).

---

## 5. Repository Structure & 4-Layer Language Boundary

The codebase maintains a strict **4-layer language isolation boundary** so the compiler, runtime, and standard library remain completely free of Python dependencies while QA harnesses and external reference oracles operate in isolation:

![Repository 4-Layer Language & Dependency Boundary](images/diagrams/repo-language-boundary.svg)

| Directory | Layer | Language / Stack | Responsibility |
|---|---|---|---|
| `compiler/prototype/` | Layer 1 (Core) | C++20 + C99 (Monocypher/PicoSHA2) | Self-contained parser, checker, AST/MIR engines, LLVM emitter, LSP, DAP |
| `runtime/` | Layer 1 (Core) | C ABI + optional C++20/C++23 | Nine `salus_rt_*.h` contracts + `kcenon` ecosystem adapters |
| `stdlib/salus/` | Layer 1 (Core) | Salus + C99 shims | 24 standard and prototype clinical domain modules + 5 standalone C shims |
| `tests/ui/declarative/`, `tests/run/declarative/` | Layer 2 (Tests) | `.sal` + native runner | Zero-Python declarative UI diagnostic and 3-engine execution fixtures (`salus test`) |
| `examples/` | Showcase & TUI | `.sal` / `.salproj` | Single-file exercises, 11 medical domain projects, 6 archetypes, 4 TUI & hybrid CLI/TUI apps |
| `editors/vscode/` | Layer 4 (IDE) | CommonJS JS (`.cjs`) / Node.js 22+ | VS Code & Antigravity extension (syntax, LSP, DAP, Test Explorer, icons) |
| `tools/`, `tests/`, `review/` | Layer 3/4 (QA & Oracles) | Python 3 (stdlib) + Rust | `doccheck`, `verify.py`, CI boundary guard (`check_boundary.py`), Rust M2 oracle, Track M corpora |
| `spec/`, `docs/` | Specs & Docs | Markdown + EBNF + SVG | Core grammar, `[CL-*]` ledger, diagnostic/hazard catalogs, guides, PREREG baselines |

CI workflows enforce `0` Python invocations across `compiler/`, `runtime/`, and `stdlib/` via `tools/check_boundary.py` and keep repository language statistics focused on the C++20/Salus core via `.gitattributes` (see [Python Usage Scope](python-dependencies.md)).

---

## 6. Developer Lifecycle, Concurrency & Regulatory Tooling

All engineering workflows — from first edit in VS Code through concurrency schedule verification and IEC 62304 pre-qualification packaging — operate over the same checked source representation:

![Salus Developer & Verification Workflow](images/diagrams/dev-workflow-lifecycle.svg)

- **Structured Concurrency & Deterministic Virtual Time**: `task::scope` guarantees child tasks never outlive their lexical parent; cooperative `s.spawn` tasks share the parent thread for safe local borrowing while `s.spawn_parallel` offloads owned pure CPU jobs to prioritized native worker pools ([Concurrency Guide](guide/concurrency.md)). Schedule nondeterminism is captured cleanly by `--explore-schedules` into replayable `schedulePath` fingerprints.
- **IEC 62304 Traceability & Evidence Byproducts**: Source-level `#[req(...)]`, `#[risk_control(...)]`, and `#[verifies(...)]` annotations flow through `salus trace`, `salus verify`, and `--release` CycloneDX SBOM / provenance bundles (`salus sbom`, `salus evidence`) checked by the executable [Qualification Kit](safety-manual.md).

![IEC 62304 Traceability & Release Evidence Pipeline](images/diagrams/regulatory-traceability.svg)

## Further Reading

- **Orientation & Index**: [Documentation Hub](README.md) · [User Guide](guide/README.md)
- **Runtime & TUI Deep Dives**: [kcenon Runtime ABI](runtime/kcenon-runtime-abi.md) · [TUI Architecture (`ADR-011`)](tui-architecture.md) · [Safety Manual](safety-manual.md)
- **Formal Governance**: [Current Status](guide/status.md) · [Roadmap (Tracks L & M)](08-roadmap.md) · [Architecture Decisions](adr/README.md)
