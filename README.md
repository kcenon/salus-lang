<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/brand/salus-logo-dark.svg"><source media="(prefers-color-scheme: light)" srcset="docs/images/brand/salus-logo-light.svg"><img alt="Salus — Safety-First Systems Language" src="docs/images/brand/salus-logo-light.svg" width="380"></picture></p>

# Salus Language Design and Prototype
> **Language**: **English** | [한국어](README.ko.md)

> **Salus** (Latin): *health* and *safety*. Design motto: **Primum non nocere** (first, do no harm).

Salus is a **safety-first systems programming language** targeting medical systems (Network, PACS, 3D View Rendering, HL7) as its primary domain.

> **Status**: Design draft v0.1.6 and experimental prototype (Track L **P1a**, gate **G0** passed). Suitable for learning, evaluation, and prototyping with synthetic data only — **not for medical device software or real patient data**. [Current Status](#4-current-status) · [Roadmap](docs/08-roadmap.md)

[User Guide](docs/guide/README.md) · [Current Status](docs/guide/status.md) · [Quick Start](#running-the-language-experiment-prototype) · [Examples](examples/README.md) · [CLI Usage](docs/usage.md) · [VS Code Extension](editors/vscode/README.md) · [kcenon Runtime ABI](docs/runtime/kcenon-runtime-abi.md)

- **Execution model**: C++ value semantics and lifetime-based resource release (RAII), verified on both normal return and panic in the prototype. Zero-cost abstractions and concepts are core design goals.
- **Authoring syntax**: Concise `name: Type` notation familiar to C++ developers, with types at function boundaries, local type inference, `for` range/collection loops, explicit `.await`, and visible job priority classes. [Syntax Criteria](docs/02-syntax.md#is-the-syntax-familiar-to-c-developers)
- **AI-assisted authoring**: Starting each file with a `module name;` declaration provides clear module boundaries for AI-generated functions checked immediately by `salus check` and `salus test --engines=both`. [Prompting Guide](docs/usage.md#delegating-salus-function-authoring-to-ai)
- **Safety model**: Aims to eliminate UB in safe code through ownership, borrowing, `Result`, and isolated `unsafe`/FFI [CL-05] [CL-25]. The prototype validates move/drop of owned values, units, coordinate frames, range/code types, and protected PHI strings.
- **Development workflow**: Execute source with the AST or MIR interpreter and inspect breakpoints, variables, and task schedules in the MIR debugger or deterministic replay.
- **Deployment design**: Aims to eliminate language debug and trace hooks from native release binaries [CL-01]. Currently `salus build -o` lowers MIR through LLVM to host executables, supporting `--release` (PIE, stack-protector, symbol stripping, trace-hook blocking), `task::supervise`, `dev::` boundaries, and semantic units (`Gy`/`Sv`, `Bq`/`Hz`, `HU`).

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

// CT/MR 영상을 받아 두고, 오더와 대조해 보관한 뒤, 검사 단위로 모아 FHIR 서버에 ImagingStudy로 등록한다.
// 대조, 격리, 보관, 등록은 작업 저널이 단계마다 커밋하며 진행한다. 전체 예제는 examples/radiology_gateway.sal에 있다.
export async fn main() -> Result<void> {
    let quarantine = Quarantine::open(env::get("QUARANTINE_DIR")?)?;   // 본 보관소와 분리한 저장소. 보관할 때까지(격리되면 조정이 끝날 때까지) 원본을 둔다
    let journal    = WorkflowDb::open(env::get("WORKFLOW_DB")?)?;      // 작업 저널. 재시작하면 끝나지 않은 작업부터 이어 간다

    Scp::bind("0.0.0.0:11112", ae: "SALUS_GW", tls: Tls::from_env()?)?
        .accept([sop::CT_IMAGE_STORAGE, sop::MR_IMAGE_STORAGE])
        .on_store(async |req| {                          // 요청마다 태스크 하나. 지역 값을 대여하므로 서버와 같은 스레드에서 병행으로 돈다 [CL-15] // expect-error: E_BORROW
            let (inst, _issues) = req.dataset().parse_lenient()?;   // 파싱할 수 없는 데이터만 거부한다
            let stored = quarantine.put(&inst).await?;   // 원본부터 쓴다. fsync까지 하고, 같은 인스턴스를 다시 받아도 한 번만 남는다
            let keys = MatchKeys::of(&inst);             // 대조 키(검사 번호, 환자 식별자). 실패하지 않고, 형식이 틀린 값은 격리 사유가 된다
            // 작업과 수신 감사를 한 트랜잭션으로 커밋한다. 이 뒤에 멈춰도 재시작하면 이어진다 [CL-29]
            journal.receive(&stored, keys, audit: Event::InstanceReceived { instance: stored.key(), source: req.calling_ae() }).await?;
            Ok(())
            // Ok이면 Success(0000)로 응답한다. 대조와 등록은 별도 태스크가 작업 저널에서 이어 간다.
            // Err이면 오류 종류에 맞는 DIMSE 실패 상태로 그 요청에만 응답한다.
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

![Salus Language & Toolchain Architecture](docs/images/diagrams/salus-architecture.svg)

| Toolchain Layer | Primary Command / Component | Purpose |
|---|---|---|
| Static Verification | `salus check`, `salus fmt`, `salus lsp`, `salus trace` | Ownership, NLL borrows, UCUM units, `Point3<Lps/Ras>`, `Phi<T>`, `[CL-*]` & requirement links |
| Execution Triad | `salus run` (AST), `--engine mir` (MIR VM), `salus build` (LLVM) | Identical runtime contracts and overflow/bounds behavior across fast edit, debug/replay, and AOT |
| Runtime Boundary | `stdlib/salus/` (23 modules), `libsalus_rt.a` (`*_shim.c` / `kcenon`) | Zero-exception flat C ABI for TLS/HTTPS, SQLite WAL, DICOM Part 10, HL7 v2/MLLP, and audit logs |

## 3. Five Language-Level Medical Safety Guards

1. **Unit types**: `5.0[mg]`, `f64[mL/h]`. Adding, comparing, or assigning quantities of incompatible dimensions is a compile-time error (UCUM-based) [CL-03]. Unit metadata is erased after compilation for zero runtime cost [CL-17].
2. **PHI types**: Code that accidentally prints, logs, or transmits `Phi<T>` in plaintext does not compile [CL-04]. Calling `reveal` automatically records an audit log entry [CL-10]. This prevents accidental explicit data flows, though not malicious exfiltration.
3. **Coordinate system types**: Mixing `Point3<Lps>` and `Point3<Ras>` is a compile-time error [CL-11]. This prevents left-right flips caused by mixing coordinate systems, though it cannot prevent incorrect header values or display-stage flips.
4. **Range and code-system types**: Types encode valid value ranges such as `type HeartRate = u16 in 0..=350;`. Ranges are defined by device-producible bounds, not clinical normal ranges. `Code<Loinc>` and `Code<Snomed>` are distinct types [CL-12].
5. **Safety class profiles**: Declaring a module's class with `#![safety_class(B)]` causes code violating compiler-checked class coding rules to fail compilation [CL-13]. For example, the Class C profile forbids `unsafe` outside approved HALs, explicit panics (`unwrap`, etc.), and post-initialization dynamic allocation [CL-18]. These are Salus rules to assist IEC 62304 development; the standard itself does not mandate these specific coding rules. v1 covers Class A/B profiles, while Class C is on the long-term roadmap.

## 4. Current Status

Salus is under active development as a **design draft (v0.1.6)** and **working multi-engine prototype**. Detailed milestones, claim statuses, and anomaly tracking live in [Current Status](docs/guide/status.md), [Roadmap](docs/08-roadmap.md), and [Claims Register](spec/claims.md).

| Area | Current State |
|---|---|
| **Official Track & Gates** | Track L has completed **P0** and **P1a** (P1a exit approved by `kcenon` on 2026-12-15); **G0** is passed and **G1** gate judgment (`#17`, `#36`, `#101`) is next. Claims Register tracks 78 claims (**23 `Evidenced`** in prototype scope, 55 design-only). |
| **Compiler & 3 Engines** | Self-contained C++20 compiler (`compiler/prototype`) with **AST interpreter**, **MIR interpreter/debugger**, and **LLVM native AOT compiler** (`salus new`, `salus build`, `--release` hardening, `.salproj` projects, `salus pkg`, `salus fmt`, `salus lsp`, `salus trace`, `salus repl`, `salus replay`, `salus verify`, `salus sbom`). |
| **Language Features** | Modules, ownership/move/drop checks, NLL local `&T`/`&mut T` & disjoint field borrows, multi-param generics, `Result`/`Option`, exhaustive `match`, `concept`/`impl` with associated types, `#[derive(Clone)]`, `#![safety_class(A\|B\|C)]`, `Quantity` unit polymorphism, semantic units (`Gy`/`Sv`, `Bq`/`Hz`, `HU`), coordinate frames (`Lps`/`Ras`), `Phi<T>`, range types (`T::from_str`), LOINC/SNOMED/KCD codes, `pre`/`post` contracts, async tasks/channels/virtual clock, CPU job worker pools, `task::supervise`, and 23 `stdlib/salus/` modules. |
| **Standalone Runtime Shims** | Flat C ABI (`runtime/abi/salus_rt_*.h`) backed by zero-external-C++-dependency C99 shims (`stdlib/salus/*_shim.c`): OpenSSL 3 TLS/HTTPS, SQLite3 WAL + durable transactions, DICOM Part 10 codec & allow-list PS3.15 de-identification, HL7 v2/MLLP validation, framing, and separated audit/log observability — verified under ASan/UBSan. |
| **kcenon Ecosystem Adapters** | Optional static-link C++20 adapters (`runtime/adapters/kcenon_*.cpp`) bridging `thread_system`, `container_system`, `database_system`, `network_system`, `logger_system`, `monitoring_system`, `pacs_system`, and `pacs_bridge` behind the same C ABI (`tools/kcenon_deps.py`), verified by live-link CI on Linux x86-64 and macOS arm64. |
| **Editor & Verification** | VS Code extension (`editors/vscode/`, source 0.39.0 / audited VSIX 0.33.0) with diagnostics, DAP debugging, Test Explorer, schedule exploration, and recording replay. Automated CI checks multi-platform builds, doccheck syntax/claims, G2/G3/G3b parity, and kcenon live-link suites. |
| **Conservative Audit Score** | External read-only cross-audits (`fb9aa79` runtime/toolchain v14 sign-off; `claude-opus-5-5` Re-Audit #12 at `f9d14a0` + Track O16 fixes): Language Core **4.9/5.0**, Standard Library **4.9/5.0** (post-O16, 0 open findings), Standalone C99 + compiler **5.0/5.0**, `kcenon` C++20 live-link **5.0/5.0**, Prototype-scope overall **4.9/5.0**, Production medical device readiness **1.5/5.0** (**Critical 0 / High 0 / Medium 0 / Low 0**). [Full Score Breakdown](docs/guide/status.md#conservative-quality-assessment) |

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

For full CLI options, debugging, recording/replay, CPU worker pools, and VS Code integration, see [CLI Usage](docs/usage.md), [User Guide](docs/guide/README.md), and [VS Code Extension](editors/vscode/README.md). To browse runnable single-file exercises, 10 medical domain `.salproj` projects, 6 architecture archetypes, 3 Tier-0 TUI apps, and DICOM/FHIR acceptance examples, see [Examples Index](examples/README.md).

### Product Toolchain Design

```text
salus new | run | repl | debug | replay | test [--engines=both] | build [--release]
      pkg | fmt | lint | doc | trace | verify | sbom | audit | evidence
```

## 6. Documentation Map

| Category | Document | Contents |
|---|---|---|
| **Start Here** | [User Guide](docs/guide/README.md) | Task-oriented guide to working prototype features: [Getting Started](docs/guide/getting-started.md), [Language Tour](docs/guide/language.md), [Types for Safety](docs/guide/safety.md), [Concurrency](docs/guide/concurrency.md), [Tools](docs/guide/tools.md), [Debugging](docs/guide/debugging.md), [Tutorial](docs/guide/tutorial.md), [Cheatsheet](docs/guide/cheatsheet.md), [C++/Rust Guide](docs/guide/from-cpp-rust.md), [FAQ](docs/guide/faq.md), [Glossary](docs/guide/glossary.md), and [Status](docs/guide/status.md) |
| **Usage & Examples** | [CLI Usage](docs/usage.md) · [Examples](examples/README.md) · [VS Code](editors/vscode/README.md) | Full prototype CLI reference, categorized runnable examples, and VS Code extension guide |
| **Runtime & Ecosystem** | [kcenon Runtime ABI](docs/runtime/kcenon-runtime-abi.md) · [TUI Architecture](docs/tui-architecture.md) | Native C ABI boundary, standalone C99 shims vs. opt-in `kcenon` C++20 static-link adapters, and Tier-0 deterministic TUI design |
| **Language Design** | [01-concept](docs/01-concept.md) · [02-syntax](docs/02-syntax.md) · [03-safety](docs/03-safety.md) · [04-dual-execution](docs/04-dual-execution.md) | Design principles, syntax, ownership/safety types, MIR dual-execution model, and native hardening |
| **Medical & Regulatory** | [05-network-hl7](docs/05-network-hl7.md) · [06-pacs-3d](docs/06-pacs-3d.md) · [07-regulatory](docs/07-regulatory.md) | `std.net`, HL7 v2/FHIR, DICOM/PACS/3D rendering, IEC 62304 safety class profiles, traceability, and SBOM/evidence |
| **Plans & Reviews** | [08-roadmap](docs/08-roadmap.md) · [09-conservative-review](docs/09-conservative-review.md) · [Anomalies](docs/anomalies.md) | Two-track roadmap (Track L / Track M), gates G0–G4, conservative review decisions, and anomaly register |
| **Formal Specs & Checks** | [spec/grammar.ebnf](spec/grammar.ebnf) · [spec/claims.md](spec/claims.md) · [spec/diagnostics.md](spec/diagnostics.md) · [doccheck](tools/doccheck/README.md) | Core EBNF grammar, claims register, diagnostic ID catalog, gateway transition table, and doc/claim checker |
