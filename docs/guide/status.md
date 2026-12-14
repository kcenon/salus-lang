# Current Status

> **Language**: **English** | [한국어](status.ko.md)

This page summarizes **what works today in the prototype and what remains planned for v1**. Formal gate criteria, detailed evidence, and decision logs live in the [Roadmap](../08-roadmap.md); if this summary disagrees with the roadmap, the roadmap is authoritative.

## One-Line Summary

Salus is at the **language design draft (v0.1.6) and working multi-engine prototype** stage. You can write, check, run, debug, test, and build native binaries with the prototype, but it is **not** a v1 product and **must not be used for medical device software or real patient data.**

- **Official phase**: Track L (language) **P1a (types and simple borrows)**. P0 (syntax experiment) is complete.
- **Gates passed**: **G0 (kickoff)** only. P1a exit evidence is assembled and pending owner approval; no gate from G1 onward has a recorded pass.
- **Claims Register**: 78 tracked claims (`spec/claims.md`) — **23 promoted to `Evidenced` within prototype scope** (unit dimensions, unused `Result`/futures, coordinate frames, exhaustive `match`, moves/borrows, numeric conversions, contracts, module boundaries, `Send`/`Sync`, range deserialization, release reproducibility, etc.), with 55 remaining design-only pending product/clinical phases. [Tested claims](../prereg/claims-p1a-tested.md)
- **Human/clinical review**: External participant studies and medical/regulatory expert reviews stand at 0. All current evidence is automated verification and technical rehearsals.

## Recent Changes

Key additions beyond the initial P1a prototype baseline:

| Area | Implemented in Prototype | Reference |
|---|---|---|
| **Language & Types** | Multi-parameter generics (`struct`/`enum`/`fn`, cross-module generic calls), generic destructors & `impl<T>`, `concept` with associated types (`type Item;`, `Self::Item`, `T::Item`) and definition-site bound checks, Phase 2 borrow checker (general `&mut T` params, local `&T`/`&mut T` bindings with NLL, disjoint field borrows, local `var` struct field assign & `&mut` Vec indexing, `&T` reference returns with dangling-ref rejection), `#![safety_class(A\|B\|C)]` static profile rules (`#[init]`, `#[bounded(N)]`, `#[req]`), pure `Phi::map`, `Option`/`Result`/`Vec` combinators (`map`, `filter`, `and_then`, `map_err`, `unwrap_or`, `is_some`/`is_ok`, `is_empty`, `pop`, `clear`, `fold`, `any`, `all`), `Quantity` unit polymorphism, semantic units (`Gy`/`Sv`, `Bq`/`Hz`, `HU`), `T::from_str`, `Send`/`Sync` checks | [Language Tour](language.md) · [Types for Safety](safety.md) |
| **Standard Library** | 23 modules under `stdlib/salus/`: pure-Salus 3-engine core (`collections`, `strings`, `math`, `datetime`, `codec`, `json`, `path`, `cli`), medical domain prototype (`hl7`, `fhir`, `workflow`, RAII `dicom`), and runtime-backed systems (`env`, `fs`, `net`, `crypto`, `tls`, `http`, `framing`, `db`, `pool`, `audit`, `log`) | [Standard Library](stdlib.md) |
| **Concurrency & Reliability** | `for await`, `async move`, `Arc<T>`, `task::supervise` restart budgets across all 3 engines, prioritized native CPU worker pools (`--job-worker-order`), deterministic schedule exploration | [Concurrency](concurrency.md) |
| **Toolchain & Packaging** | `salus build --release` (PIE, stack-protector, symbol stripping, trace-hook blocking, hardened C shims), `salus pkg` (`salus.lock`, vendoring), multi-file MIR debugger, live hot reload, encrypted execution record/replay | [Using the Tools](tools.md) · [CLI Usage](../usage.md) |
| **Standalone Runtime Shims** | Flat C ABI (`runtime/abi/salus_rt_*.h`) backed by C99 shims (`stdlib/salus/*_shim.c`): OpenSSL 3 TLS/HTTPS, SQLite3 WAL + durable transactions, DICOM Part 10 codec & allow-list PS3.15 de-identification, HL7 v2/MLLP validation, framing, separated audit/log observability — verified under ASan/UBSan | [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| **kcenon Ecosystem Adapters** | Optional static-link C++20 adapters (`runtime/adapters/kcenon_*.cpp`, `tools/kcenon_deps.py`) for `thread`, `container`, `database`, `network`, `logger`, `monitoring`, `pacs`, and `pacs_bridge`, verified by live-link CI on Linux x86-64 and macOS arm64 | [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| **Examples & TUI** | 10 multi-module medical `.salproj` projects, 6 architecture archetypes, 3 Tier-0 deterministic TUI apps (ADR-011), DICOM loopback Q/R, and 7 DICOM/FHIR/3D acceptance examples | [Examples Index](../../examples/README.md) · [TUI Architecture](../tui-architecture.md) |

## What Works Today

### Language

| Area | Implemented Scope |
|---|---|
| **Basics** | Modules, functions, `let`/`var`, `i32`/`i64`/`u8`/`u16`/`u32`/`f32`/`f64`/`bool`/`str`/`String`, `if`/`return` expressions, `while`/`for`/`loop`, `const` and `constexpr fn`, checked integer overflow and finiteness checks on unit quantities |
| **Data & Generics** | Structs (`&self`, `&mut self`, `self`, `~T()` destructors), multi-parameter generic structs/enums/functions, generic struct destructors, generic `impl<T>`, `concept` with associated types & definition-site checking, `#[derive(Clone)]`, arrays, tuples, `Vec<T>` (`map`/`filter`/`retain`), `Bytes` |
| **Patterns** | Exhaustive `match` (literals, ranges, strings, generic & non-generic enums, `\|`, guards, borrowed scalar deref), `if let`, `while let`, `let ... else` |
| **Safety Types** | UCUM unit quantities (20 canonical units, exponents, `mcg` alias, `cc` ban, `Quantity` polymorphism, semantic units `Gy`/`Sv`/`Bq`/`Hz`/`HU`), `Duration`, nominal range types + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>` (pure `Phi::map` + audited `reveal`), `#![safety_class(A\|B\|C)]` static profiles |
| **Ownership & Errors** | Move checking, deterministic drop order (normal return and panic), local `&T`/`&mut T` bindings with NLL, general `&mut T` params with call-site aliasing checks, disjoint field borrows, `&T` reference returns with dangling-ref rejection, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()`, `pre`/`post`/`assert` contracts |
| **Concurrency** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `AtomicI32`, task scopes, `Channel<i32>`, prioritized CPU jobs, virtual clock/timeouts, `task::supervise`, `Send`/`Sync` checks |

### Tools & Runtimes

| Component | Status |
|---|---|
| **Three Execution Engines** | AST interpreter, MIR interpreter, LLVM native AOT compiler (`salus build`, `--release`); differential parity via `salus test --engines=both` |
| **Testing & Traceability** | `#[test]`, requirements traceability (`salus trace`, `--impact`), project verification (`salus verify`), package lock/vendor (`salus pkg`) |
| **Debugging & Replay** | Multi-file MIR source debugger (breakpoints, conditions, watch, live reload), schedule exploration, encrypted execution record/replay |
| **Runtime Backends** | Standalone C99 shims (zero external C++ dependencies, ASan/UBSan verified) and opt-in `kcenon` C++20 static-link adapters behind `runtime/abi/salus_rt_*.h` |
| **VS Code Extension** | Diagnostics, run/build, Test Explorer, DAP debugging, go-to-definition, formatting, schedule exploration, recording replay (source 0.39.0 / audited VSIX 0.33.0) |

## What Is Still Missing

- **Language**: Storing references inside structs, async `&mut self` / storable borrowed futures, fixed-size array (`[T; N]`) indexed assignment (`Vec<T>` indexed assignment and local `var` struct field assignment are supported), and general compile-time macros.
- **Medical Product Libraries**: Production-certified `med.hl7`, `med.fhir`, `med.pacs`, and `med.workflow` APIs. Current standalone shims and `kcenon` adapters are prototype runtime layers for synthetic data and integration testing only.
- **Regulatory Tooling**: `salus new`, `lint`, `doc`, `sbom`, `audit`, `evidence`, cryptographic release signing, and external penetration/regulatory review.
- **Platforms**: Linux x86-64 is the planned official v1 target; macOS arm64 is a tested development environment; Windows is untested.

## Roadmap

```text
[G0 Passed] ─┬─ Track L: P0 (done) → P1a (in progress) → [G1] → P1b → P2 → [G2] → P3 (MVP) → [G3] → P3b → [G3b] → P5 → [G4] → v1
             └─ Track M: M1 → M2·M3 → M4 …   (language-agnostic medical verification assets)
```

| Phase | Goal | Status |
|---|---|---|
| **P0** Syntax experiment | Finalize syntax, parse doc examples, AST interpreter | Complete |
| **P1a** Types & simple borrows | Types, units, Phase 1 borrow checking, MIR interpreter | **In progress** (exit evidence compiled, pending owner approval) |
| **G1** Investment decision | Evaluate remaining schedule, alternatives, and development process | In preparation (participant study removed as gate condition on 2026-12-06) |
| **P1b / P2** Debugger & Native | REPL, DAP, record/replay, LLVM backend, hardening | Prototype implementations exist; formal phase gates follow G1 |
| **P3 / P3b** Medical MVP & Gateway | `std.net`, HL7 v2/MLLP, FHIR R4, DICOM SCP, imaging gateway, Borrowck Phase 2 | Prototype shims & kcenon adapters exist; formal product phase follows G2 |
| **P5** Regulatory tooling | Safety class profiles (A/B), traceability, SBOM, evidence package | Planned |
| **v1** | Toolchain for Class A/B medical software (interface engine, PACS gateway) | Requires P0–P3b and P5 |
| **Beyond v1** | PACS Q/R & DICOMweb (P4), 3D rendering, GUI foundations, `import cpp`, Class C | Long-term roadmap (unscheduled) |

## Known Anomalies & Quality Tracking

Detailed open/pending-verification anomalies are tracked in the [Anomaly List](../anomalies.md) (`ANO-001`–`ANO-012`), and toolchain coverage/mutation/acceptance metrics live in [Toolchain Quality Metrics](../prereg/toolchain-quality.md) and [P1a Exit Evidence](../prereg/p1a-exit-evidence.md).

## Conservative Quality Assessment

To avoid overstating prototype maturity, Salus is periodically evaluated with conservative, read-only external cross-audits (runtime/toolchain baseline `fb9aa79`, v14 unconditional sign-off; Language Core + Standard Library audit `65a8ce9`, unconditional 5.0/5.0 sign-off):

| Dimension | Score (out of 5.0) | Basis & Remaining Gaps |
|---|---|---|
| **Language Core maturity** | **5.0 / 5.0** | Independent read-only audit at `65a8ce9` (0 Critical / 0 High / 0 Medium / 0 Low): multi-parameter generics (`struct`/`enum`/`fn`, cross-module generic instantiation), generic destructors & `impl<T>`, `concept` associated types with cycle guard & definition-site bound checks, Phase 2 borrow checker with NLL, disjoint field borrows, general `&mut T` params, local `var` struct field assign & `&mut` Vec indexing, exclusive-borrow read guard & dangling-safe `&T` returns, IEC 62304 Class A/B/C static profiles, pure `Phi::map`, full `Option`/`Result`/`Vec` combinator suite, explicit strict nominal invariance policy, complete 3-engine syntax parity tests (`while let`/`if let`/tuples/`|>`/defaults/`loop break`), and 20-seed 3-engine differential fuzzing. |
| **Standard Library maturity** | **5.0 / 5.0** | Independent read-only audit at `65a8ce9` (0 Critical / 0 High / 0 Medium / 0 Low; all 20 prior findings resolved): 23 modules under `stdlib/salus/` covering pure-Salus 3-engine core (`collections` with NaN-safe total-order sort & `RingBuffer`/`StringMap`/`IntMap`/`StrSet`/`IntSet`, UTF-8-safe `strings`, overflow- & NaN-safe `math`, validated `datetime`, strict & lenient `codec`, `json`, `path`, `cli`), medical domain prototype (`hl7` with MSH-1/MSH-2 parsing & injection-safe ACK builder, `fhir` R4 builders/validators/bundle checks, collision-free `workflow` state machine, RAII `dicom`), and hardened runtime-backed systems (`tls`, `http`, `db`, `audit`, `log`, `crypto`, `pool`, `framing`, `net`, `fs`, `env`). |
| **Standalone C99 backend + compiler prototype** | **5.0 / 5.0** | 3-engine parity (AST/MIR/LLVM), CMake presets (`compiler/prototype/CMakePresets.json`), 12 libFuzzer harnesses + nightly fuzzing (`fuzz-nightly.yml`), TSan/MSan CI, 3 differential parity oracles, LLVM coverage + `tools/quality.py --gate`, and all 12 anomalies (`ANO-001`–`ANO-012`) formally closed (0 open findings). |
| **`kcenon` C++20 live-link backend** | **5.0 / 5.0** | Live-linked on Linux x86-64 and macOS arm64 CI (ASan/UBSan + TSan + Valgrind/ASan soak), all 6 adapters wired in `kcenon-fuzz-nightly.yml` (5 Linux libFuzzer + macOS `network` ASan/UBSan fuzz), `GenSlotTable` 1M concurrent ABA stress, C99 vs `kcenon` cross-backend parity CI, build stamp v2 (`salus.build_stamp.v2`) with unlink-on-failure, `inputs.ref` validation, and dual `commit_sha` + `tree_sha`/`tree_sha256` lockfile verification (0 open findings). |
| **Overall prototype-scope quality** | **5.0 / 5.0** | Byte-identical dual-build reproducibility CI (`reproducible-build.yml`), ECDSA P-256 release signing + CycloneDX 1.5 SBOM + provenance (`release-multiplatform.yml`), multi-compiler/Python CI matrix, 100% 40-hex SHA action pinning, lint/typecheck gate (`prototype-lint.yml`), 23 claims promoted to `Evidenced` within prototype scope, and zero defects (**Critical 0 / High 0 / Medium 0 / Low 0**). |
| **Production medical device readiness** | **1.5 / 5.0** | Explicitly separate clinical/regulatory axis: officially still in Track L **P1a** (`G0` passed only); missing certified `med.*` product libraries, full P5 regulatory lifecycle artifacts, compiler tool qualification, and external clinical/regulatory review. **Not for clinical or real-patient use.** |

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
