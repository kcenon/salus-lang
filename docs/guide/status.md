# Current Status

> **Language**: **English** | [한국어](status.ko.md)

This page summarizes **what works today in the prototype and what remains planned for v1**. Formal gate criteria, detailed evidence, and decision logs live in the [Roadmap](../08-roadmap.md); if this summary disagrees with the roadmap, the roadmap is authoritative.

## One-Line Summary

Salus is at the **language design draft and working multi-engine prototype (`v0.3.0-alpha.1`, [`VERSION`](../../VERSION))** stage. You can write, check, run, debug, test, and build native binaries on POSIX targets (`ADR-013`), but it is **not** a v1 product and **must not be used for medical device software or real patient data.** [Versioning Policy](../versioning-policy.md) · [Changelog](../../CHANGELOG.md) · [POSIX Platform Policy (ADR-013)](../adr/adr-013-posix-v1-platform-policy.md)

- **Official phase**: Track L (language) completed **P0**, **P1a**, **P1b**, and **P2** (`P1b`/`P2` exit & **G2 Pass** approved on 2026-12-17, Decision #22), formally entering **P3**.
- **Gates passed**: **G0 (kickoff)**, **G1 (investment, IEC 62304 process & Track M baseline)**, and **G2 (semantic equivalence)** passed. Next formal adjudication gate is **G3 (Medical Accuracy / MVP)**; no gate from G3 onward has a recorded formal pass.
- **Claims Register**: 78 tracked claims (`spec/claims.md`) — **19 `Evidenced` within prototype scope**, **59 `Tested`** (scope stated: `CL-02`, `CL-05`, `CL-07` sampling ceiling per `spec/claims.md:14`; `CL-50`, `CL-52`, `CL-54` prototype-tested in `#489`; `CL-04`, `CL-43`, `CL-72` prototype-tested in `#592`; Waves 1–3 clinical/compiler claims and MIR `--precise` precision mode `CL-16`/`CL-25`), and **0 `Design only`** (`8/8` PHI/Secret claims and `CL-29`/`CL-56` are `Tested` with explicit scope). [Tested claims](../prereg/claims-p1a-tested.md)
- **Human/clinical review & standards basis**: External participant studies and medical/regulatory/security expert reviews stand at **0** (solo maintainer `kcenon`, bus factor = 1). Furthermore, G0 design verification for IEC 62304, ISO 14971, and IEC 62366-1 relied on **12–39 page public preview PDFs** because full standard texts were unobtainable ([G0 Design Basis](../prereg/g0-standards.md)). All current evidence is automated verification and technical rehearsals.

## Recent Changes

Key architectural capabilities added beyond the initial P1a baseline:

| Subsystem | Architectural Capability Summary | Reference |
|---|---|---|
| **Compiler & 3-Engine Core** | Self-contained C++20 frontend driving AST, MIR VM, and LLVM Native AOT parity (`--engines=both`), zero external C++ dependencies, `#![safety_class(A\|B\|C)]` profile rules (`#[init]`, static Class C `no_alloc` checks for boxed arrays/objects & heap clones, `#[bounded(N)]`, `#[req]`), and `Send`/`Sync` enforcement | [System Architecture](../architecture.md) · [Language Tour](language.md) |
| **Generics, Concepts & NLL Borrows** | Nested multi-parameter generics across modules, generic `~T()` destructors, concrete & generic `impl<T>` (including cross-module `impl Concept for mod::Target`), `concept` with typed `Self::Assoc`/`T::Assoc` resolution & cycle detection, `#[derive(Clone)]` (`Vec`/`Arc`/`Option`/nested/generic), CFG NLL borrows (`&T`/`&mut T`, forwarded `&mut`, disjoint fields, `[T; N]` / `&mut` Vec indexing, dangling-ref rejection) | [Language Tour](language.md) · [Types for Safety](safety.md) |
| **Medical & Combinator Types** | `Quantity` dimension polymorphism, semantic clinical units (`Gy`/`Sv`, `Bq`/`Hz`, `HU`), UCUM aliases (`mcg`, `mmHg`, `[hnsf'U]`) and ISMP forbidden-abbreviation blocking (`cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu`), integer & `f32` `T::from_str` ranges, pure `Phi::map` + audited `reveal`, and `Option`/`Result`/`Vec` functional combinators | [Types for Safety](safety.md) |
| **Standard Library (24 Modules)** | Three-tier `stdlib/salus/`: **16 3-engine modules** (**9 pure Salus** — `codec`, `collections`, `datetime`, `fhir`, `hl7`, `math`, `path`, `strings`, `workflow` `Done` absorbing discard state — and **7 built-in runtime / `LiveIo`** — `cli`, `crypto` with wiped exception-free AEAD, `env`, `fs`, `json`, `net`, `tui`) and **8 native-FFI (`extern "C"`) modules** (`audit` with `DecisionRef` & `PendingAudit` emergency-only gating, `db`, `dicom` with non-overwriting C-STORE SCP conflict rejection, `framing`, `http` with RAII `HttpResponse`, `log`, `pool`, `tls`; AST/MIR fail closed with `E_RUNTIME`) | [Standard Library](stdlib.md) |
| **Concurrency & Determinism** | `for await`, `async move`, `Arc<T>`, `Mutex<T>`/`RwLock<T>`, stackless MIR coroutine executor, non-`Arc` `Send` enforcement on `s.spawn`/`task::supervise`, `task::supervise` restart budgets across all 3 engines, prioritized native CPU worker pools (`--job-worker-order`), cached per-thread `kqueue`/`epoll` wait handles, virtual-clock timeouts, and schedule exploration | [Concurrency](concurrency.md) |
| **Toolchain, IDE & Packaging** | `salus build --release` (`-O3`) process hardening (`RLIMIT_CORE=0`, fail-closed `Phi::reveal` audit, plus opt-in `--anti-attach` non-dumpable / anti-attach hardening per ADR-001 / B10), `salus pkg` (`salus.lock`, vendoring), multi-file MIR debugger with live hot reload, XChaCha20 execution record/replay, `salus lsp [--stdio]`, and VS Code / Antigravity extension (`0.3.0` pre-release aligned with `VERSION` `0.3.0-alpha.1`) | [Using the Tools](tools.md) · [CLI Usage](../usage.md) |
| **Dual Runtime Backends** | `libsalus_rt.a` (`23` C++20 runtime core `.cpp` files + `monocypher.c` + 5 standalone `*_shim.c` C99 shims) vs. zero-Python native C++20 linking for opt-in `kcenon` C++20/C++23 adapters (with deterministic ADR-015 exit teardown and bounded pool future reaping) across all **9 ecosystem repositories** behind 9 `extern "C"` ABI headers | [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| **Clinical Projects & TUI** | 11 multi-module medical `.salproj` projects, 6 architecture archetypes, 4 TUI & hybrid CLI/TUI apps (`ADR-011` / `salus.tui`), 85 runnable examples (`58` `run` + `27` `network`), DICOM loopback Q/R, and 7 DICOM/FHIR/3D acceptance examples | [Examples Index](../../examples/README.md) · [TUI Architecture](../tui-architecture.md) |

## What Works Today

### Language

| Area | Implemented Scope |
|---|---|
| **Basics** | Modules, functions, `let`/`var`, `i8`/`i16`/`i32`/`i64`/`u8`/`u16`/`u32`/`u64`/`usize`/`f32`/`f64`/`bool`/`char`/`str`/`String`, signed & unsigned integer bitwise & shift ops, general `type` aliases (`type Alias = TargetType;` in module & local scope), `if`/`return` expressions, `while`/`for`/`loop`, `const` and `constexpr fn`, checked integer overflow and finiteness checks on unit quantities |
| **Data & Generics** | Structs (`&self`, `&mut self`, `self`, `~T()` destructors), nested multi-parameter generic structs/enums/functions, generic destructors, concrete/generic/cross-file `impl`, `concept` with typed associated types & cycle guard, `#[derive(Clone)]` (primitives, `String`, `Vec`, `Arc`, `Option`, nested & generic structs) + `Vec::clone()`/`Option::clone()`, arrays (`[T; N]` indexed assignment), tuples, `Vec<T>` (`map`/`filter`/`retain`/`clone`), `Bytes` |
| **Patterns** | Exhaustive `match` (literals, ranges, strings, generic & non-generic enums, `\|`, guards, borrowed scalar deref), `if let`, `while let`, `let ... else` |
| **Safety Types** | UCUM unit quantities (33 curated atoms, exponents, `mcg`/`mmHg`/`[hnsf'U]` aliases, ISMP bans on `cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu`, `Quantity` polymorphism, semantic units `Gy`/`Sv`/`Bq`/`Hz`/`HU`/`SUV`/`Z_EFF`), `Duration`, nominal range types (integer & `f32`) + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>` (non-`Copy` ownership, pure `.clone()`, pure `Phi::map`, and audited `reveal`), `#![safety_class(A\|B\|C)]` static profiles |
| **Ownership & Errors** | Move checking, deterministic drop order (normal return and panic), CFG NLL local `&T`/`&mut T` bindings, general & forwarded `&mut T` params with call-site aliasing checks, disjoint field borrows, distinct typed FFI raw pointers (`*const T`/`*mut U`), `&T` reference returns with dangling-ref rejection, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()` + `.clone()`, `pre`/`post`/`assert` contracts |
| **Concurrency** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `Mutex<T>`/`RwLock<T>`, `AtomicI32`, task scopes, `Channel<T>`, prioritized CPU jobs, virtual clock/timeouts, `task::supervise`, `Send`/`Sync` checks |

### Tools & Runtimes

| Component | Status |
|---|---|
| **Three Execution Engines** | AST interpreter, MIR interpreter, LLVM native AOT compiler (`salus build`, `--release` with `RLIMIT_CORE=0` & fail-closed `Phi::reveal` audit by default, and opt-in `--anti-attach` dump/attach hardening); differential parity via `salus test --engines=both` |
| **Testing & Traceability** | `#[test]`, `#[test_only]` (`fn`/`struct`/`enum`/`type`/`const`/methods; stripped under `--release`), requirements traceability (`salus trace`, `--impact`), project verification (`salus verify`), package lock/vendor (`salus pkg`) |
| **Debugging & Replay** | Multi-file MIR source debugger (breakpoints, conditions, watch, live reload), schedule exploration, encrypted execution record/replay |
| **Runtime Backends** | `libsalus_rt.a` (23 C++20 runtime core `.cpp` files + `monocypher.c` + 5 standalone `*_shim.c` C99 shims) and opt-in `kcenon` C++20/C++23 static-link adapters (**9 repos**) behind 9 headers in `runtime/abi/salus_rt_*.h` |
| **VS Code Extension** | Diagnostics, run/build, Test Explorer, DAP debugging, go-to-definition, formatting, schedule exploration, recording replay (`0.3.0` pre-release aligned with `VERSION` `0.3.0-alpha.1`; `darwin-arm64` & `linux-x64` VSIX verified) |

## What Is Still Missing

- **Language**:
  - **Completed before v1**: **P0**/**P1** type and ownership alignment (explicit FFI-width `usize`, narrow primitives `i8`/`i16`/`char`, zero-copy `&[T]` / `&mut [T]` slices, and non-`Copy` `Phi<T>` / `PatientId` ownership with pure `.clone()` implemented).
  - **Post-v1 / deferred**: `i128`, `u128`, `isize`, storing references inside structs, async `&mut self` / storable borrowed futures, and general compile-time macros.
- **Medical Product Libraries**: Production-certified `med.hl7`, `med.fhir`, `med.pacs`, and `med.workflow` APIs. Current standalone shims and `kcenon` adapters are prototype runtime layers for synthetic data and integration testing only.
- **Regulatory Tooling**: Formal P5 regulatory validation of `audit`/`evidence` packages, compiler tool qualification, and external penetration/regulatory review (prototype `salus new`, `lsp`, `bindgen`, `lint`, `doc`, `sbom`, `provenance`, `verify-binary`, `seal`/`unseal`, `coverage-matrix`, `audit`/`evidence`, and GitHub OIDC/Sigstore release attestation already exist).
- **Platforms**: Supported POSIX v0.x/v1 targets are `x86_64-unknown-linux-gnu` (primary CI & qualification target), `aarch64-unknown-linux-gnu` (Docker/release CI), and `aarch64-apple-darwin` (local macOS regression on in-repository PRs and hosted release builds on tags). Native Windows hosts/triples (`*-windows-*`, MSVC, MinGW) are explicitly unsupported and fail closed under [ADR-013](../adr/adr-013-posix-v1-platform-policy.md) (deferred to `#89`).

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

A conservative engineering re-evaluation (`#479` / `#480` against `develop` @ `fa01656a`, `main` @ `11cb1e0b`) supersedes the prior overstated `4.9 / 5.0` self-grade (`5.0 / 5.0` runtime, `0 open defects`, `1.5 / 5.0` readiness) recorded in earlier snapshots. Salus is assessed today as a **Pre-Alpha Research Prototype (`2.5 / 5.0`, TRL 3–4)** and **unusable (`0.8 / 5.0`) for production or clinical use**:

| Dimension | Score (out of 5.0) | Observed Evidence & Primary Remediation Drivers |
|---|---:|---|
| **Language, Types & Safety Core** | **2.8 / 5.0** | Strong prototype safety design (`UCUM` 33 curated atoms, `Lps`/`Ras`, `Phi<T>`, exhaustive `match`), with `#481`–`#521` landing `#![safety_class(B)]` on `23/24` `stdlib/salus/` modules (`salus.net` at Class A), `CL-13` mixed-class lint, LSP/REPL safety-class parity, `Phi.reveal` non-empty reason checks (`CL-10` ceiling documented), balanced nested generic parsing (`Phi<Vec<i32>>`), distinct `*const T`/`*mut U` raw pointers, full `#[derive(Clone)]`, concrete/cross-file `impl` + typed associated type resolution, CFG NLL borrows & forwarded `&mut`, general `type` aliases, `#[test_only]`, `i8`/`i16`/`u8`/`u16`/`u32`/`u64`/`usize` bitwise ops, UTF-8 scalar `char`, zero-copy `&[T]`/`&mut [T]` slices, and non-`Copy` `Phi<T>`/`PatientId` ownership with pure `.clone()`. |
| **Native Compiler & Runtime Architecture** | **2.0 / 5.0** | `libsalus_rt.a` compiles **23 C++20 `.cpp` runtime core files** + `monocypher.c` paired with 5 auto-linked `stdlib/salus/*_shim.c` C99 shims (not pure C99); later remediation waves introduced unboxed LLVM structs/enums/arrays, stackless MIR coroutines, and `-O3` release hardening. Fresh clean-tree full-TCB snapshot ([quality-760534c.md](../../review/quality/quality-760534c.md)) measures **`83.30%` lines (`85735/102929`) / `66.97%` branches (`54970/82084`)** across all `130` TCB files (`119` C++20 compiler/runtime TUs including all `23` `RT_SOURCES` via `libsalus_rt_cov.a` at `83.23% / 64.39%` + all `11` executable `stdlib/salus/*.c` C99 shim TUs at `77.92% / 61.06%`; `0` omitted `.cpp`/`.c` sources) on the 36-suite + shims gate clearing all 19 per-file coverage floors (prior snapshots: [quality-8390517.md](../../review/quality/quality-8390517.md) **`75.38% / 59.81%`** across `126` files, [quality-d7163dc.md](../../review/quality/quality-d7163dc.md) **`75.34% / 59.77%`** across `126` files, compiler-only [quality-bd0cb19.md](../../review/quality/quality-bd0cb19.md) **`73.02% / 59.68%`** across `79` files, [quality-9310a8e.md](../../review/quality/quality-9310a8e.md) **`72.01% / 59.27%`** across `78` files, [quality-c2097b6.md](../../review/quality/quality-c2097b6.md) **`70.88% / 58.88%`** across `79` files, and [quality-d41e7d1.md](../../review/quality/quality-d41e7d1.md) **`62.88% / 51.87%`** default and **`77.03% / 68.80%`** with CLI across `75` files). |
| **Stdlib & Medical Domain Depth** | **2.2 / 5.0** | `stdlib/salus/` spans **24 modules** (`16` 3-engine + `8` native-FFI) behind **9 C ABI headers** (`runtime/abi/salus_rt_*.h`); Stage A–C & `#489` added `hospital_gateway` (TLS 1.3 mTLS, SQLite WAL, SHA-256 audit), real Part 10 DICOM de-identification, streaming MLLP, `Phi<str>` HL7/DICOM accessors, R4 round-trip & `salus.tui` (`85` runnable examples = `58` `run` + `27` `network`); formal FHIR R5/official IG validation, full generated PS3.6 dictionary, and certified `med.workflow` orchestration remain open. |
| **Test, CI & Fuzzing Integrity** | **2.9 / 5.0** | After Wave 5B (`#485`/`#486`), `#529`–`#531`, Phase 4 (`#593`), and `#631`–`#636`, legacy Python model-sim suites were retired with product-boundary enforcement (`tools/check_boundary.py`), CI spans `24` workflows with live `tools/verify.py`, full-TCB + 19 per-file coverage gates (`>= 78%` line / `>= 62%` branch), `63/78` declarative mutation-tested claim suites (`267` `.sal` cases), and real libFuzzer targets; [quality-760534c.md](../../review/quality/quality-760534c.md) records `276` total doc examples (`239` accepted, `17` expected-errors, `13` blocked, `0` diagnostic mismatch, `7` deferred; `52/52` guide examples passing) and `240/240` acceptance scenarios passing (`62/64` clauses, `0` controls without scenarios across `23/23` P0 hazards). |
| **Developer Tooling & Cross-Platform** | **2.0 / 5.0** -> **Remediated (`#484`, `#490`, `#522`)** | `#484` fixed `format.cpp` shift/bitwise corruption, upgraded native LSP (`.` completion, signature help, hover/refs), and set VS Code modern defaults; `#490` codified POSIX-only v1 policy (`ADR-013` with fail-closed Windows guards), enabled macOS arm64 regression & C99 sanitizer CI, and unified root `VERSION` (`0.3.0-alpha.1`); `#522` aligned `.vscode/launch.json`, DAP structured locals, LSP `.salproj` dedup, and EN/KO i18n bundles. |
| **Clinical & Regulatory Readiness** | **0.8 / 5.0** | `0/78` claims remain **`Design only`** (`8/8` PHI/Secret claims `Tested` in Claims Register; `19` `Evidenced`, `59` `Tested` scope-stated); G0 IEC/ISO basis used **12–39 page preview PDFs** ([g0-standards.md](../prereg/g0-standards.md)); `#482` retired legacy Python XOR (`PT-F15`), upgraded `salus seal` to OWASP Argon2id (`PT-F16`), unified `salus sbom` (`CycloneDX`/`SPDX`), and added `LiveIo` capability inventory in `salus audit`; **0 external human reviewers**, `v0.3.0-alpha.1` alpha tag only (non-clinical), bus factor = 1 (`#32`). |
| **Overall Assessment** | **PoC 2.5 / Prod 0.8 (Pre-Alpha -> Alpha Remediation `#480`–`#593` landed)** | **`v0.3.0-alpha.1` Pre-Release Research Prototype (TRL 3–4)** with Waves `0`–`5B`, Phases A–C (`#517`–`#526`), and Phases 1–4 (`#586`–`#593`, `#598`, `#606`–`#611`) completed under [Roadmap #479](https://github.com/kcenon/salus-lang/issues/479), [Roadmap #516](https://github.com/kcenon/salus-lang/issues/516), and [Roadmap #585](https://github.com/kcenon/salus-lang/issues/585). **Not for clinical or real-patient use** until external reviews (`#32`) close. |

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
