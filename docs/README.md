# Salus Documentation Hub

> **Language**: **English** | [한국어](README.ko.md)

> [!NOTE]
> **Separate Reality from Target Design**: Salus documentation is organized so readers always know **what runs in the prototype today** versus **what is specified for v1 and post-v1 product releases**. Salus is a design draft and experimental C++20/LLVM prototype (`v0.2.0-alpha.4`) suitable for evaluation and synthetic-data testing only — **not for clinical software or real patient data**.

![Salus Documentation Architecture & Reading Paths](images/diagrams/docs-navigation-map.svg)

## Choose Your Reading Path

| If you are… | Recommended Path | Goal |
|---|---|---|
| **Trying Salus for the first time** | [Getting Started](guide/getting-started.md) → [Infusion Rate Tutorial](guide/tutorial.md) → [Examples Index](../examples/README.md) | Build `salus`, run `check` / `run` / `test`, and explore 11 medical domain projects |
| **Coming from C++ or Rust** | [Guide for C++ & Rust Developers](guide/from-cpp-rust.md) → [Types for Safety](guide/safety.md) → [Language Tour](guide/language.md) | Map ownership, NLL borrows, RAII `~T()`, `Result`, units, `Phi<T>`, and `Lps`/`Ras` |
| **Evaluating system architecture** | [System Architecture Guide](architecture.md) → [kcenon Runtime ABI](runtime/kcenon-runtime-abi.md) → [Dual-Execution Model](04-dual-execution.md) | Understand the 4-layer stack, 3-engine triad, zero-Python core boundary, and C ABI |
| **Reviewing safety, QA & governance** | [Current Status](guide/status.md) → [Safety Manual](safety-manual.md) → [Claims Register](../spec/claims.md) → [Roadmap](08-roadmap.md) | Inspect gate status (`G0`–`G2` passed, entered `P3`; `G3`–`G4` pending), TCB boundaries, qualification kit, and audits |

---

## Documentation Directory

### 1. System Architecture & Ecosystem (`Works Today`)

| Document | Scope |
|---|---|
| [System Architecture Guide](architecture.md) | End-to-end 4-layer architecture, C++20 compiler pipeline, 3-engine execution triad, stdlib tiers, and verification rail |
| [kcenon Runtime C ABI](runtime/kcenon-runtime-abi.md) | Nine exception-free `extern "C"` ABI headers comparing standalone C99 shims against opt-in `kcenon` C++20/C++23 static adapters |
| [TUI Architecture (`ADR-011`)](tui-architecture.md) | Deterministic Tier-0 ANSI framebuffer separated from the crash-safe Tier-1 `term::*` linear RAII terminal driver |
| [Repository Language Boundary](python-dependencies.md) | Strict 4-layer separation isolating the 0%-Python compiler/runtime core from Python QA tooling and independent oracles |
| [C & C++ Toolchain Dependencies](cpp-dependencies.md) | Self-contained C++20 compiler build prerequisites, Clang native linking paths, vendored crypto, and container workflows |
| [Devcontainer & Docker](container.md) | Reproducible multi-architecture container and devcontainer setup for CI and cross-target testing |

### 2. Working Prototype Guides (`docs/guide/` & Usage)

Everything in the [User Guide](guide/README.md) is verified automatically against the live prototype compiler across AST, MIR, and LLVM native engines:

- **Core Learning Track**: [Getting Started](guide/getting-started.md) · [Language Tour](guide/language.md) · [Types for Safety](guide/safety.md) · [Standard Library (`stdlib/salus`)](guide/stdlib.md) · [Concurrency & Virtual Time](guide/concurrency.md) · [Using the Tools](guide/tools.md) · [Debugging & Replay](guide/debugging.md) · [Tutorial](guide/tutorial.md)
- **Quick References**: [Cheatsheet](guide/cheatsheet.md) · [Guide for C++ & Rust Developers](guide/from-cpp-rust.md) · [Resolving Diagnostics](guide/diagnostics.md) · [FAQ](guide/faq.md) · [Glossary](guide/glossary.md) · [Current Status](guide/status.md)
- **Full CLI, IDE & Examples**: [Complete CLI Reference](usage.md) · [Examples Catalog](../examples/README.md) · [VS Code Extension Guide](../editors/vscode/README.md)

### 3. Target Language & Clinical Product Design (`01`–`07`)

Design specifications defining the target v1 (`Class A/B`) and long-term (`Class C`, 3D, GUI) semantics:

| Spec | Title | Focus |
|---|---|---|
| [01-concept](01-concept.md) | Concept: Why We Build Salus | Medical software failure modes, 7 design principles, conflict priority order, and non-goals |
| [02-syntax](02-syntax.md) | Syntax & Modules | C++-familiar `name: Type` grammar, `concept`, pipelines (`\|>`), contracts, and structured tasks |
| [03-safety](03-safety.md) | Safety Model | Ownership/borrowing, no null/exceptions, UCUM units, coordinate frames, `Phi<T>`, and supervisor recovery |
| [04-dual-execution](04-dual-execution.md) | Dual Execution & Hardening | Checked MIR sharing, release trace-hook elimination, sealed diagnostics, and differential equivalence |
| [05-network-hl7](05-network-hl7.md) | Network, HL7 & FHIR | Mandatory timeouts, TLS 1.3/1.2, MLLP/HL7 v2 strict validation, FHIR R4, and imaging gateway journal |
| [06-pacs-3d](06-pacs-3d.md) | PACS & 3D Rendering | Compile-time DICOM dictionary, PS3.15 de-identification, `Point3<Lps/Ras>`, and WebGPU roadmap |
| [07-regulatory](07-regulatory.md) | Regulatory & Traceability | IEC 62304 safety classes (`A`/`B`/`C`), source-level `#[req]`/`#[risk_control]`, SBOM, and evidence bundles |

### 4. Governance, Verification, Specs & Evidence

| Area | Primary Documents |
|---|---|
| **Pre-Qualification & Security** | [Safety Manual (IEC 62304 Class A/B)](safety-manual.md) · [Security Policy & CVD](../SECURITY.md) |
| **Roadmap & Decisions** | [Implementation Roadmap](08-roadmap.md) · [Conservative Review](09-conservative-review.md) · [Repository Analysis (`b87359f`)](analysis-b87359f.md) · [Architecture Decisions (`adr/`)](adr/README.md) · [Versioning & Compatibility Policy](versioning-policy.md) · [Anomaly List](anomalies.md) |
| **Formal Specifications** | [EBNF Grammar](../spec/grammar.ebnf) · [Grammar Conformance](../spec/grammar-conformance.md) · [Claims Register](../spec/claims.md) · [Clinical Stdlib Boundaries](../spec/clinical-stdlib-boundaries.md) · [Diagnostic Catalog](../spec/diagnostics.md) · [Gateway Transitions](../spec/gateway-transitions.md) · [P0 Hazard Analysis](../spec/p0-hazards.md) · [SOUP Inventory](../spec/soup-inventory.md) |
| **Preregistration & Verification Tools** | [Preregistrations & Benchmarks (`prereg/`)](prereg/g1-comparison.md) · [Evidence Parity (`#530`)](verification/evidence-parity-530.md) · [Model Simulation Retirement](verification/model-sim-retirement.md) · [Doccheck Guide](../tools/doccheck/README.md) · [Korean Terminology Guide](korean-terminology.md) · [Declarative Tests](../tests/ui/declarative/README.md) |
