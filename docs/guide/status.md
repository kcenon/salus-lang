# Current Status

> **Language**: **English** | [한국어](status.ko.md)

This page summarizes **what works today in the prototype and what remains planned for v1**. Formal gate criteria, detailed evidence, and decision logs live in the [Roadmap](../08-roadmap.md); if this summary disagrees with the roadmap, the roadmap is authoritative.

## One-Line Summary

Salus is at the **language design draft (v0.1.6) and working multi-engine prototype** stage. You can write, check, run, debug, test, and build native binaries with the prototype, but it is **not** a v1 product and **must not be used for medical device software or real patient data.**

- **Official phase**: Track L (language) completed **P0**, **P1a**, **P1b**, and **P2** (`P1b`/`P2` exit & **G2 Pass** approved on 2026-12-17, Decision #22), formally entering **P3**.
- **Gates passed**: **G0 (kickoff)**, **G1 (investment, IEC 62304 process & Track M baseline)**, and **G2 (semantic equivalence)** passed. Next formal adjudication gate is **G3 (Medical Accuracy / MVP)**; no gate from G3 onward has a recorded formal pass.
- **Claims Register**: 78 tracked claims (`spec/claims.md`) — **23 promoted to `Evidenced` within prototype scope** (unit dimensions, unused `Result`/futures, coordinate frames, exhaustive `match`, moves/borrows, numeric conversions, contracts, module boundaries, `Send`/`Sync`, range deserialization, release reproducibility, etc.), with 55 remaining design-only pending product/clinical phases. [Tested claims](../prereg/claims-p1a-tested.md)
- **Human/clinical review**: External participant studies and medical/regulatory expert reviews stand at 0. All current evidence is automated verification and technical rehearsals.

## Recent Changes

Key architectural capabilities added beyond the initial P1a baseline:

| Subsystem | Architectural Capability Summary | Reference |
|---|---|---|
| **Compiler & 3-Engine Core** | Self-contained C++20 frontend driving AST, MIR VM, and LLVM Native AOT parity (`--engines=both`), zero external C++ dependencies, `#[safety_class(A\|B\|C)]` profile rules (`#[init]`, `#[bounded(N)]`, `#[req]`), and `Send`/`Sync` enforcement | [System Architecture](../architecture.md) · [Language Tour](language.md) |
| **Generics, Concepts & NLL Borrows** | Multi-parameter generics across modules, generic `~T()` destructors & `impl<T>`, `concept`/`Self::Item` associated types with definition-site witness checks, Phase 2 NLL borrows (`&T`/`&mut T`, disjoint fields, fixed array `[T; N]` / `&mut` Vec indexing, dangling-ref rejection) | [Language Tour](language.md) · [Types for Safety](safety.md) |
| **Medical & Combinator Types** | `Quantity` dimension polymorphism, semantic clinical units (`Gy`/`Sv`, `Bq`/`Hz`, `HU`), integer & `f32` `T::from_str` ranges, pure `Phi::map` + audited `reveal`, and `Option`/`Result`/`Vec` functional combinators | [Types for Safety](safety.md) |
| **Standard Library (23 Modules)** | Three-tier `stdlib/salus/`: pure 3-engine core (8 modules), synthetic clinical protocols (`hl7`, `fhir`, `workflow`, RAII `dicom`), and runtime-backed systems (`env`, `fs`, `net`, `crypto`, `tls`, `http`, `framing`, `db`, `pool`, `audit`, `log`) | [Standard Library](stdlib.md) |
| **Concurrency & Determinism** | `for await`, `async move`, `Arc<T>`, `task::supervise` restart budgets across all 3 engines, prioritized native CPU worker pools (`--job-worker-order`), virtual-clock timeouts, and schedule exploration | [Concurrency](concurrency.md) |
| **Toolchain, IDE & Packaging** | `salus build --release` hardening, `salus pkg` (`salus.lock`, vendoring), multi-file MIR debugger with live hot reload, XChaCha20 execution record/replay, LSP, and VS Code / Antigravity extension (`0.39.0`) | [Using the Tools](tools.md) · [CLI Usage](../usage.md) |
| **Dual Runtime Backends** | Zero-dependency standalone C99 shims (`libsalus_rt.a`) vs. zero-Python native C++20 linking for opt-in `kcenon` adapters across all 9 ecosystem repositories behind 6 `extern "C"` ABI headers | [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| **Clinical Projects & TUI** | 10 multi-module medical `.salproj` projects, 6 architecture archetypes, 3 Tier-0 deterministic TUI apps (`ADR-011`), DICOM loopback Q/R, and 7 DICOM/FHIR/3D acceptance examples | [Examples Index](../../examples/README.md) · [TUI Architecture](../tui-architecture.md) |

## What Works Today

### Language

| Area | Implemented Scope |
|---|---|
| **Basics** | Modules, functions, `let`/`var`, `i32`/`i64`/`u8`/`u16`/`u32`/`f32`/`f64`/`bool`/`str`/`String`, `if`/`return` expressions, `while`/`for`/`loop`, `const` and `constexpr fn`, checked integer overflow and finiteness checks on unit quantities |
| **Data & Generics** | Structs (`&self`, `&mut self`, `self`, `~T()` destructors), multi-parameter generic structs/enums/functions, generic struct destructors, generic `impl<T>`, `concept` with associated types & definition-site checking, `#[derive(Clone)]`, arrays (including `[T; N]` indexed assignment), tuples, `Vec<T>` (`map`/`filter`/`retain`), `Bytes` |
| **Patterns** | Exhaustive `match` (literals, ranges, strings, generic & non-generic enums, `\|`, guards, borrowed scalar deref), `if let`, `while let`, `let ... else` |
| **Safety Types** | UCUM unit quantities (20 canonical units, exponents, `mcg` alias, `cc` ban, `Quantity` polymorphism, semantic units `Gy`/`Sv`/`Bq`/`Hz`/`HU`), `Duration`, nominal range types (integer & `f32`) + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>` (pure `Phi::map` + audited `reveal`), `#![safety_class(A\|B\|C)]` static profiles |
| **Ownership & Errors** | Move checking, deterministic drop order (normal return and panic), local `&T`/`&mut T` bindings with NLL, general `&mut T` params with call-site aliasing checks, disjoint field borrows, `&T` reference returns with dangling-ref rejection, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()`, `pre`/`post`/`assert` contracts |
| **Concurrency** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `AtomicI32`, task scopes, `Channel<i32>`, prioritized CPU jobs, virtual clock/timeouts, `task::supervise`, `Send`/`Sync` checks |

### Tools & Runtimes

| Component | Status |
|---|---|
| **Three Execution Engines** | AST interpreter, MIR interpreter, LLVM native AOT compiler (`salus build`, `--release`); differential parity via `salus test --engines=both` |
| **Testing & Traceability** | `#[test]`, requirements traceability (`salus trace`, `--impact`), project verification (`salus verify`), package lock/vendor (`salus pkg`) |
| **Debugging & Replay** | Multi-file MIR source debugger (breakpoints, conditions, watch, live reload), schedule exploration, encrypted execution record/replay |
| **Runtime Backends** | Standalone C99 shims (zero external C++ dependencies, ASan/UBSan verified) and opt-in `kcenon` C++20 static-link adapters behind `runtime/abi/salus_rt_*.h` |
| **VS Code Extension** | Diagnostics, run/build, Test Explorer, DAP debugging, go-to-definition, formatting, schedule exploration, recording replay (0.39.0 — `darwin-arm64` & `linux-x64` VSIX verified) |

## What Is Still Missing

- **Language**: Storing references inside structs, async `&mut self` / storable borrowed futures, and general compile-time macros.
- **Medical Product Libraries**: Production-certified `med.hl7`, `med.fhir`, `med.pacs`, and `med.workflow` APIs. Current standalone shims and `kcenon` adapters are prototype runtime layers for synthetic data and integration testing only.
- **Regulatory Tooling**: Formal P5 regulatory validation of `audit`/`evidence` packages, compiler tool qualification, and external penetration/regulatory review (prototype `salus new`, `lsp`, `bindgen`, `lint`, `doc`, `sbom`, `provenance`, `verify-binary`, `seal`/`unseal`, `coverage-matrix`, `audit`/`evidence`, and ECDSA P-256 release signing already exist).
- **Platforms**: Linux x86-64 is the planned official v1 target; macOS arm64 is a tested development environment; Windows is untested.

## Roadmap

![Dual-Track Roadmap & Adjudication Gates](../images/diagrams/roadmap-tracks-gates.svg)

| Phase | Goal | Status |
|---|---|---|
| **P0** Syntax experiment | Finalize syntax, parse doc examples, AST interpreter | Complete |
| **P1a** Types & simple borrows | Types, units, Phase 1 borrow checking, MIR interpreter | **Complete** (P1a exit approved on 2026-12-15) |
| **G1** Investment decision | Evaluate remaining schedule, alternatives, and development process | **Passed — Continue (Enter P1b)** (approved 2026-12-17, Decision #21; `#17`·`#36`·`#101` closed; Hypothesis A "not measured" per 2026-12-06 decision) |
| **P1b / P2** Debugger & Native | REPL, DAP, record/replay, LLVM backend, hardening | **Complete — G2 Passed** (2026-12-17, Decision #22; `darwin-arm64` & `linux-x64` `0.39.0` `.vsix` verified, Linux x86-64 `16/16`·`24/24`·`398/398` & `ANO-004` closed) |
| **P3 / P3b** Medical MVP & Gateway | `std.net`, HL7 v2/MLLP, FHIR R4, DICOM SCP, imaging gateway, Borrowck Phase 2 | **Formal P3 entered** (prototype shims & `kcenon` adapters verified; G3 usability sign-off & formal adjudication next) |
| **P5** Regulatory tooling | Safety class profiles (A/B), traceability, SBOM, evidence package | Pre-qualification CLI & Qualification Kit exist; formal validation follows P3b |
| **v1** | Toolchain for Class A/B medical software (interface engine, PACS gateway) | Requires P0–P3b and P5 |
| **Beyond v1** | PACS Q/R & DICOMweb (P4), 3D rendering, GUI foundations, `import cpp`, Class C | Long-term roadmap (unscheduled) |

## Known Anomalies & Quality Tracking

Detailed anomaly records live in the [Anomaly List](../anomalies.md) (`ANO-001`–`ANO-012`, all formally closed), and toolchain coverage/mutation/acceptance metrics live in [Toolchain Quality Metrics](../prereg/toolchain-quality.md) and [P1a Exit Evidence](../prereg/p1a-exit-evidence.md).

## Conservative Quality Assessment

To avoid overstating prototype maturity, Salus separates **technical prototype engineering quality** from **clinical/regulatory medical device readiness** based on static cross-audits and continuous automated verification:

| Dimension | Score (out of 5.0) | Basis & Remaining Gaps |
|---|---|---|
| **Language Core maturity** | **4.9 / 5.0** | Two consecutive independent read-only cross-audits confirmed **0 Critical / 0 High / 0 Medium / 0 Low** findings across definition-site `concept` scoping, opaque witness probing, generic `impl<T>`, opaque `Quantity` dimensions, and FFI UTF-8 boundaries; 0.1 held back solely due to static-audit scope bounds. |
| **Standard Library maturity** | **4.9 / 5.0** | Cross-audited at **0 Critical / 0 High / 0 Medium / 0 Low** across all 23 modules (monotone TLS/HTTP timeouts, per-stream TLS serialization, `0600` PHI file permissions, UTF-8 streaming safety, SQLite WAL & integer storage-class parity, IPv6 Literal `Host`/SNI rules, and shared handle caps); 0.1 held back solely pending static-audit scope. |
| **Standalone C99 backend + compiler prototype** | **5.0 / 5.0** | 3-engine differential parity (AST/MIR/LLVM), CMake presets, 12 libFuzzer harnesses + nightly fuzzing, TSan/MSan/ASan/UBSan CI, 3 independent M1/M2/HU oracles, LLVM coverage + quality gate, and `ANO-001`–`ANO-012` closed (**0 open findings**). |
| **`kcenon` C++20 live-link backend** | **5.0 / 5.0** | Live-linked on Linux x86-64 and macOS arm64 CI (ASan/UBSan + TSan + soak tests), all 6 C ABI adapter suites under nightly fuzzing, 1M concurrent ABA stress on handle tables, cross-backend C99 parity, and SHA/tree lockfile provenance (**0 open findings**). |
| **Overall prototype-scope quality** | **4.9 / 5.0** | Infrastructure/runtime CI verified at 5.0/5.0 (byte-identical dual-build `--release` reproducibility, ECDSA P-256 signing, CycloneDX 1.5 SBOM, 40-hex action SHA pinning, zero-Python core boundary) combined with 4.9/5.0 core and stdlib (**0C/0H/0M/0L**). |
| **Production medical device readiness** | **1.5 / 5.0** | Deliberately separate clinical/regulatory axis: officially in Track L **P3** (`G0`–`G2` passed; `G3`–`G4` pending); missing certified clinical `med.*` product libraries, formal P5 tool qualification, and independent human external RA/security/clinical sign-off (**Decision #23** separates solo-project LLM-proxy milestone closure `personal_milestone_ready: true` from `clinical_regulatory_ready: false`). **Not for clinical or real-patient use.** |

## Recommendations When Trying Salus

- Use Salus for learning, evaluation, and prototyping with **synthetic data only**.
- Cross-check behavior across all three engines with `salus test --engines=both`.
- Treat `[CL-XX]` tags in docs as product target guarantees; check the [Claims Register](../../spec/claims.md) for current verification status.

## Further Reading

| What you want to know | Document |
|---|---|
| Detailed roadmap, gates, and session handoff | [08-roadmap.md](../08-roadmap.md) |
| Guarantee conditions, limits, and statuses | [spec/claims.md](../../spec/claims.md) |
| Conservative design review & decisions | [09-conservative-review.md](../09-conservative-review.md) |
| Standalone vs. kcenon runtime architecture | [kcenon-runtime-abi.md](../runtime/kcenon-runtime-abi.md) |
| Standard library catalog (`stdlib/salus/`) | [stdlib.md](stdlib.md) |
| Common questions & terminology | [FAQ](faq.md) · [Glossary](glossary.md) |
