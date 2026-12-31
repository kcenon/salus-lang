<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/brand/salus-logo-dark.svg"><source media="(prefers-color-scheme: light)" srcset="docs/images/brand/salus-logo-light.svg"><img alt="Salus — Safety-First Systems Language" src="docs/images/brand/salus-logo-light.svg" width="380"></picture></p>

# Salus Language Design and Prototype
> **Language**: **English** | [한국어](README.ko.md)

> **Salus** (Latin): *health* and *safety*. Design motto: **Primum non nocere** (first, do no harm).

Salus is a **safety-first systems programming language** targeting medical systems (Network, PACS, 3D View Rendering, HL7) as its primary domain.

> **Status**: Pre-Alpha Research Prototype (`v0.3.0-alpha.1`; Track L **P3**, **G0–G2** self-verified by solo maintainer — 0 independent human reviewers, **G3–G4** pending; conservative audit `#479`, `#32` open). For learning, evaluation, and prototyping with synthetic data only — **not for medical device software, production, or real patient data**. [Current Status](#4-current-status) · [Roadmap](docs/08-roadmap.md) · [Versioning Policy](docs/versioning-policy.md) · [Changelog](CHANGELOG.md) · [POSIX Platform Policy (ADR-013)](docs/adr/adr-013-posix-v1-platform-policy.md)

[System Architecture](docs/architecture.md) · [Docs Hub](docs/README.md) · [User Guide](docs/guide/README.md) · [Current Status](docs/guide/status.md) · [Quick Start](#running-the-language-experiment-prototype) · [Examples](examples/README.md) · [CLI Usage](docs/usage.md) · [VS Code](editors/vscode/README.md)

- **Execution model**: C++ value semantics and deterministic RAII lifetimes (`~T()`), verified on both normal exit and panic across AST, MIR, and LLVM native engines. Zero-cost abstractions and concepts are core goals.
- **Authoring syntax**: Concise `name: Type` declarations familiar to C++ developers, explicit function-boundary types, local inference, range `for`, explicit `.await`, and visible job priorities. [Syntax Criteria](docs/02-syntax.md#is-the-syntax-familiar-to-c-developers)
- **AI-assisted authoring**: Explicit `module name;` file headers isolate scope for AI-generated functions validated immediately via `salus check` and `salus test --engines=both`. [Prompting Guide](docs/usage.md#delegating-salus-function-authoring-to-ai)
- **Safety model**: Eliminates UB in safe code via single ownership, NLL borrows, `Result`, and audited `unsafe`/FFI boundaries [CL-05] [CL-25] — enforced statically across units, `Lps`/`Ras` frames, ranges/codes, and `Phi<T>`.
- **Development workflow**: Execute source on the AST or MIR VM with DAP breakpoints, deterministic task schedule exploration, and encrypted `.salrec` replay.
- **Release design**: Eliminates language debug and trace hooks from native release binaries at IR generation time [CL-01], backed by `--release` hardening, `task::supervise`, `dev::` boundaries, and semantic clinical units.

Salus's development process draws from Yukihiro Matsumoto's *How Programming Languages Work* (Nikkei BP, 2016), progressing through four stages:

1. Define the concept and safety goals.
2. Design the syntax and type system.
3. Implement the processor (AST, MIR interpreter/debugger, LLVM native backend).
4. Expand with standard, medical, and ecosystem runtime libraries.

## 1. Requirements and Design Mapping
The table below describes the product target goals. Currently executable commands and verification levels are summarized in [Current Status](#4-current-status), [Toolchain](#5-toolchain), and the [Claims Register](spec/claims.md).

| Requirement | Salus's Answer | Document |
|---|---|---|
| Interpreter execution, real-time debugging & tracing | Directly executes **MIR (Mid-level Intermediate Representation)** that passed static checks. Provides breakpoint/step debugging, ownership/PHI flow tracing, HL7/DICOM protocol decoding trace, and DAP integration. Time-travel debugging and dynamic PHI tracing are precision-mode features on the long-term roadmap | [04](docs/04-dual-execution.md) |
| Final compiled execution, debugging & tracing disabled | Lowers the same MIR to machine code via LLVM. Debug info and trace hooks are **not merely disabled—they are never generated** (language-guaranteed) [CL-01]. Symbol stripping and hardening are security defaults. Debugger-attach blocking and self-verification are optional features enabled after risk analysis. The inherent limitation remains that machine code can still be observed with administrator privileges and analysis tools | [04](docs/04-dual-execution.md) |
| Modern C++ foundation | `module`/`import`/`export`, methods inside structs, `~T()` destructors (RAII), `concept`, `constexpr`, C++26-style `pre`/`post` contracts, monomorphized generics, and C ABI interop (C++ header interop is on the long-term roadmap). Declaration syntax uses `name: Type` like Carbon and Cpp2 | [02](docs/02-syntax.md) |
| Rust-style security & safety hardening | Ownership/borrowing (`&`/`&mut`), no null (`T?`), no exceptions (`Result` + `?`), exhaustive `match` [CL-19], isolated `unsafe`, no data races [CL-07]. Overflow checks **stay enabled in release builds** [CL-06] | [03](docs/03-safety.md) |
| Medical: Network | TLS 1.3 preferred (1.2 allowed, using verified TLS implementations), mandatory timeouts on connect/write/read (idle connections follow separate rules) [CL-09], mTLS node authentication, built-in MLLP/DICOM UL/HTTP framing | [05](docs/05-network-hl7.md) |
| Medical: HL7 | v2.x parser (strict validation of identification/order fields [CL-21]), versioned typed segments, MLLP, ACK (distinguishing AE vs AR), FHIR R4/R5 typed resources (`modifierExtension` checking [CL-22]), REST, SMART on FHIR. v1 covers HL7 v2 (ADT/ORM) and FHIR R4 client; FHIR R5 and CDA are outside v1 | [05](docs/05-network-hl7.md) |
| Medical: PACS | Compile-time DICOM dictionary (most tags determine return types; multi-VR and private tags handled separately), DIMSE SCU/SCP, DICOMweb, PS3.15 de-identification (distinguishing pseudonymization vs anonymization), Korean character sets (`ISO 2022 IR 149`, `ISO_IR 192`). v1 covers imaging gateway reception (C-ECHO/C-STORE SCP); query/send (SCU), mini-PACS (indexing and C-FIND SCP), DICOMweb, and de-identification are in the post-v1 phase (P4) | [06](docs/06-pacs-3d.md) |
| Medical: 3D View Rendering | **Long-term roadmap** ([08](docs/08-roadmap.md) 8.13). Design: coordinate system types (Voxel/LPS/RAS), volume construction validation, MPR/MIP/volume raycasting, unified WebGPU API (verified WebGPU implementation on desktop, wasm on web). Coordinate system types enter v1 alongside DICOM core | [06](docs/06-pacs-3d.md) |
| (Out of scope) GUI | v1 product screens are built outside Salus (web UI or existing toolkits). Salus owns the boundary touching the screen: operator APIs (PHI display policy, auth/session, auto-lock), unit display/input policy, and technical alarms. GUI foundations (windows, input, accessibility) are on the long-term roadmap | [08](docs/08-roadmap.md) 8.14 |

## 2. Quick Taste
The imaging gateway and `--trace`/`build --release` commands below are design examples for the production processor. Examples and outputs runnable with the current prototype are in [Section 5](#running-the-language-experiment-prototype).

```salus
// doc: requires borrowck-2
module radiology.gateway;

import std.env;
import std.net.Tls;
import med.pacs.{Scp, sop};
import med.pacs.store.Quarantine;
import med.audit.Event;
import med.workflow.{WorkflowDb, MatchKeys};

// Accepts CT/MR images, reconciles orders before archiving, and bundles each study as ImagingStudy on a FHIR server.
// Matching, quarantine, archival, and registration commit step by step in the workflow journal. See examples/radiology_gateway.sal.
export async fn main() -> Result<void> {
    let quarantine = Quarantine::open(env::get("QUARANTINE_DIR")?)?;   // Separate from main archive; holds originals until archival (or end of reconciliation if quarantined)
    let journal    = WorkflowDb::open(env::get("WORKFLOW_DB")?)?;      // Workflow journal; resumes incomplete jobs after restart

    Scp::bind("0.0.0.0:11112", ae: "SALUS_GW", tls: Tls::from_env()?)?
        .accept([sop::CT_IMAGE_STORAGE, sop::MR_IMAGE_STORAGE])
        .on_store(async |req| {                          // One task per request; borrows locals so runs concurrently on the server thread [CL-15] // expect-error: E_BORROW
            let (inst, _issues) = req.dataset().parse_lenient()?;   // Rejects only unparseable datasets
            let stored = quarantine.put(&inst).await?;   // Persists original first with fsync; re-receiving the same instance stays idempotent
            let keys = MatchKeys::of(&inst);             // Match keys (accession number, patient ID); never fails, malformed values trigger quarantine
            // Commits job and receive audit in one transaction; halting right after resumes on restart [CL-29]
            journal.receive(&stored, keys, audit: Event::InstanceReceived { instance: stored.key(), source: req.calling_ae() }).await?;
            Ok(())
            // Returns Success(0000) on Ok; matching and registration continue in a separate task from the journal.
            // Returns a DIMSE failure status matching the error kind for that request only on Err.
        })
        .serve()
        .await
}
```

```text
$ salus run   gateway.sal --trace=net,phi      # Interpreter: live tracing & breakpoints
$ salus test  --engines=both                   # Differential parity: AST vs MIR vs Native
$ salus build --release
```

In the release design, native binaries are signed and language debugging/tracing facilities are removed. Sealed diagnostics and input capture enabled by products are governed by the exception conditions in the register [CL-01].

![Salus Language & Medical System Stack](docs/images/diagrams/system-overview-layers.svg)

> Deep dive: [Salus System Architecture Guide](docs/architecture.md) · [Documentation Hub](docs/README.md)

| Toolchain Layer | Primary Command / Component | Architecture Role |
|---|---|---|
| **Static Verification** | `salus check`, `salus fmt`, `salus lsp`, `salus trace` | Ownership, NLL borrows, UCUM units, `Point3<Lps/Ras>`, `Phi<T>`, `[CL-*]` & requirement links |
| **Execution Triad** | `salus run` (MIR VM), `--engine ast` (AST), `salus build` (LLVM) | Shared static semantics across rapid edit, DAP debug/replay, and hardened native AOT |
| **Runtime Boundary** | `stdlib/salus/` (24 modules), `libsalus_rt.a` (`*_shim.c` / `kcenon`) | Zero-exception flat C ABI (`9` headers) for TLS/HTTPS, SQLite WAL, DICOM Part 10, HL7 v2/MLLP, audit logs, and crypto |

## 3. Five Language-Level Medical Safety Guards

| Safety Guard | Compile-Time Rule & Diagnostic | Prototype & v1 Scope |
|---|---|---|
| **1. UCUM Unit Types** | `5.0[mg]`, `f64[mL/h]`; incompatible dimension mixing fails compilation [CL-03] with zero runtime unit overhead [CL-17] | 31 curated UCUM atoms, closed aliases (`mcg`/`mmHg`/`[hnsf'U]`), ISMP guards (`cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu`), semantic `Gy`/`Sv`/`Bq`/`Hz`/`HU` |
| **2. PHI Isolation** | Printing, logging, or plaintext-sending `Phi<T>` fails compilation [CL-04]; explicit `reveal` writes an audit log [CL-10] | Blocks accidental explicit flows; pure `Phi::map` preserves taint wrapper |
| **3. Coordinate Frames** | Mixing `Point3<Lps>` and `Point3<Ras>` is a compile error [CL-11], preventing left-right anatomical flips | Enforces explicit `Affine::<Ras, Lps>` bridges at frame boundaries |
| **4. Ranges & Clinical Codes** | Device-bound ranges (`type HeartRate = u16 in 0..=350;`) and distinct `Code<Loinc>` vs. `Code<Snomed>` types [CL-12] | Integer/`f32` range deserialization & `loinc!` / `snomed!` / `kcd!` literals |
| **5. Safety Class Profiles** | `#![safety_class(B)]` rejects disallowed constructs and downward imports (`E_PROFILE`) [CL-13]; Class C adds HAL/panic/alloc limits [CL-18] | Supports IEC 62304 A/B in v1; strict Class C allocation-free profile post-v1 |

## 4. Current Status

Salus is developed as an active **language design draft** and **working three-engine C++20/LLVM prototype (`v0.3.0-alpha.1`)**. Gate details, claim statuses, versioning policy, and platform boundaries live in [Current Status](docs/guide/status.md), [Roadmap](docs/08-roadmap.md), [Versioning Policy](docs/versioning-policy.md), [Changelog](CHANGELOG.md), [ADR-013](docs/adr/adr-013-posix-v1-platform-policy.md), and [Claims Register](spec/claims.md).

| Architecture Layer | Current State |
|---|---|
| **Official Track & Gates** | Track L completed **P0**, **P1a**, **P1b**, and **P2** (`G0`, `G1`, and `G2` self-verified; Decision #22), entering **P3**; formal **G3–G4** and independent review remain open (`#32`). Claims Register tracks 78 claims: **19 `Evidenced`** (prototype scope), **26 `Tested`** (scope stated), and **33 `Design only`** (`3/8` PHI/Secret claims — `CL-04`, `CL-43`, `CL-72` — promoted to `Tested` with explicit scope in `#592`, while remaining clinical `med.phi` audit/export/dynamic-tracking items remain `Design only`; `#480`/`#489`/`#592`; solo-maintainer self-verified, 0 independent human reviewers). |
| **Compiler & 3-Engine Triad** | Zero-dependency C++20 front-end (`compiler/prototype`) driving **AST interpreter**, **MIR VM/debugger**, and **LLVM native AOT** (`new`, `check`, `run`, `build --release`, `pkg`, `fmt`, `lsp`, `trace`, `repl`, `replay`, `verify`, `sbom`); POSIX-only v0.x/v1 targets (`ADR-013`: `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`) with unboxed LLVM aggregates, stackless MIR coroutines, and `-O3` release hardening (`#483`–`#490`). |
| **Language & Safety Core** | Modules, ownership/move/drop, NLL borrows & disjoint field splits, multi-param generics, `concept`/associated types, general `type` aliases, `#[test_only]`, `#[repr(C)]`, `Result`/`Option`, exhaustive `match`, `#![safety_class(A\|B\|C)]`, UCUM units, `Lps`/`Ras`, `Phi<T>`, `pre`/`post`, structured async tasks, `Mutex<T>`/`RwLock<T>`, priority CPU pools, and `task::supervise`. |
| **Stdlib & Runtime Backends** | 24 `stdlib/salus/` modules (`23/24` Class B annotated, `salus.net` Class A; **16 3-engine modules** + **8 native-FFI modules** failing closed cleanly in AST/MIR) over 9 flat `extern "C"` headers backed by `libsalus_rt.a` (23 C++20 runtime core `.cpp` files + `monocypher.c` + 5 auto-linked `*_shim.c` C99 shims) and opt-in `kcenon` C++20/C++23 adapters (**9 repos** + pinned `simdutf` `5.2.5` in `kcenon.lock.json`). |
| **IDE & Verification** | VS Code / Antigravity extension (`editors/vscode/`, `0.3.0` pre-release aligned with `VERSION` `0.3.0-alpha.1`) with LSP/DAP/Test Explorer/icons; Linux x86-64 full PR CI regression + isolated local macOS arm64 regression, live-link and packaging checks on in-repository PRs, standalone C99 shim ASan/UBSan (and local `tools/coverage.py --with-shims` coverage mode), doccheck parity, and zero-Python core boundary checks (`#485`–`#526`). |
| **Readiness & Audit Posture** | Conservative remediation roadmap `#479` (`#480`–`#490`), `#516` Phases A–C (`#517`–`#526`), and `#585` Phases 1–4 (`#586`–`#593`, `#598`, `#606`–`#611`): **`v0.3.0-alpha.1` pre-release research prototype (`TRL 3–4`)**; **not approved for clinical or production use** — 0 independent external human reviewers, preview-PDF G0 standards basis only (`#32` remains open). [Quality Breakdown](docs/guide/status.md#conservative-quality-assessment) |

## 5. Toolchain

### Running the Language Experiment Prototype

Build the prototype from the repository root with a C++20 compiler (`clang++` or `g++`) and GNU Make:

```sh
make -C compiler/prototype -j
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
compiler/prototype/build/salus test --engines=both examples/logic.sal
```

Common workflows:

```sh
# Multi-file project check, traceability, and 3-engine tests
compiler/prototype/build/salus verify examples/traceability.salproj

# Hardened native executable (requires clang++)
compiler/prototype/build/salus build --release -o /tmp/prototype examples/prototype.sal

# Repository verification & documentation syntax/claim checks
python3 -IB tools/verify.py
python3 -B tools/doccheck/check.py --syntax
```

For full CLI options, debugging, recording/replay, CPU worker pools, and VS Code integration, see [CLI Usage](docs/usage.md), [User Guide](docs/guide/README.md), and [VS Code Extension](editors/vscode/README.md). To browse runnable single-file exercises, 11 medical domain `.salproj` projects, 6 architecture archetypes, 4 TUI & hybrid CLI/TUI apps, and DICOM/FHIR acceptance examples, see [Examples Index](examples/README.md).

### Product Toolchain Design

```text
salus new | run | repl | debug | replay | test [--engines=both] | build [--release]
      pkg | fmt | lint | doc | trace | verify | sbom | audit | evidence
```

## 6. Documentation Map

| Tier | Document | Scope |
|---|---|---|
| **Architecture & Hub** | [Docs Hub](docs/README.md) · [System Architecture](docs/architecture.md) | Repository navigation map, 4-layer stack, 3-engine execution model, stdlib tiers, and dependency isolation |
| **Start Here (Prototype)** | [User Guide](docs/guide/README.md) · [Getting Started](docs/guide/getting-started.md) · [Status](docs/guide/status.md) | Verified guide to live features: [Language Tour](docs/guide/language.md), [Safety](docs/guide/safety.md), [Concurrency](docs/guide/concurrency.md), [Tools](docs/guide/tools.md), [Debugging](docs/guide/debugging.md), [Tutorial](docs/guide/tutorial.md), [Cheatsheet](docs/guide/cheatsheet.md), [C++/Rust Guide](docs/guide/from-cpp-rust.md), [FAQ](docs/guide/faq.md), [Glossary](docs/guide/glossary.md) |
| **CLI, Examples & IDE** | [CLI Usage](docs/usage.md) · [Examples](examples/README.md) · [VS Code](editors/vscode/README.md) | Complete CLI reference, 11 medical domain projects, 4 TUI & hybrid CLI/TUI apps, DICOM/FHIR suites, and IDE VSIX guide |
| **Runtime & Pre-Qual** | [kcenon Runtime ABI](docs/runtime/kcenon-runtime-abi.md) · [TUI Architecture](docs/tui-architecture.md) · [Safety Manual](docs/safety-manual.md) | Flat C ABI boundary (`9` headers; standalone C99 shims vs. `kcenon` C++20/C++23), deterministic TUI, TCB, and qualification kit |
| **Language Design (v1)** | [01-concept](docs/01-concept.md) · [02-syntax](docs/02-syntax.md) · [03-safety](docs/03-safety.md) · [04-dual-execution](docs/04-dual-execution.md) | Target design principles, grammar, ownership/safety types, MIR dual execution, and release hardening |
| **Medical & Regulatory** | [05-network-hl7](docs/05-network-hl7.md) · [06-pacs-3d](docs/06-pacs-3d.md) · [07-regulatory](docs/07-regulatory.md) | `std.net`, HL7 v2/FHIR, DICOM/PACS/3D rendering, IEC 62304 profiles, traceability, and SBOM/evidence |
| **Governance & Specs** | [08-roadmap](docs/08-roadmap.md) · [09-conservative-review](docs/09-conservative-review.md) · [spec/claims.md](spec/claims.md) · [spec/grammar.ebnf](spec/grammar.ebnf) | Tracks L & M, gates G0–G4, ADRs, anomalies, EBNF grammar, diagnostic/hazard catalogs, and [doccheck](tools/doccheck/README.md) |

## 7. License

Salus (`salus-lang`, including the compiler, standard library, `libsalus_rt.a`, and `kcenon` runtime adapters) is licensed under **Apache-2.0 WITH LLVM-exception**.

- Full license terms: [LICENSE](LICENSE)
- Attribution & embedded SOUP notices: [NOTICE](NOTICE)
- Full SOUP inventory: [spec/soup-inventory.md](spec/soup-inventory.md)
- Trademarks & qualification claims: [TRADEMARKS.md](TRADEMARKS.md)
- Contributing & DCO: [CONTRIBUTING.md](CONTRIBUTING.md)
