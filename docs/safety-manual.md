# Salus Safety Manual (Pre-Qualification Draft, Target: IEC 62304 Class A/B)

> **Language**: **English** | [한국어](safety-manual.ko.md)

> **Status**: Salus is currently a pre-qualification prototype toolchain. It has **not** completed formal IEC 62304 / ISO 13485 tool qualification, and no claim of regulatory compliance is made (see `docs/guide/faq.md`). This document defines the **intended** target scope, trusted computing base, known limitations, and product-manufacturer responsibilities for organizations evaluating or qualifying Salus.

## 1. Target Scope and Safety Classes

- **Target Scope (Pre-Qualification)**: Intended to support development of IEC 62304 Class A and Class B medical software on `x86_64-unknown-linux-gnu` once independently validated and qualified by the product manufacturer. Supported prototype/v1 POSIX toolchain targets are `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, and `aarch64-apple-darwin` ([ADR-013](adr/adr-013-posix-v1-platform-policy.md)).
- **Out of Scope**: Native Windows hosts and target triples (`*-windows-*`, MSVC, MinGW, Cygwin — explicitly rejected fail-closed per `ADR-013`, deferred to `#89`; use WSL2 or Linux Docker), IEC 62304 Class C / hard real-time / allocation-free embedded targets, wasm32 web viewers, 3D rendering, and GUI frameworks.

## 2. Trusted Computing Base (TCB) and Profile Enforcement

![Trusted Computing Base (TCB) & Shared Responsibility](images/diagrams/tcb-shared-responsibility.svg)

- **TCB boundary**: The Salus compiler front-end/type-checker/MIR-to-LLVM backend (`compiler/prototype/`), external `clang++`/`clang` (`LLVM 16+`) driver and linker, standard library modules (`stdlib/salus/*.sal`), auto-compiled standalone C99 runtime shims (`stdlib/salus/*_shim.c`), opt-in `runtime/adapters/` C++20/C++23 adapters, the native runtime archive (`libsalus_rt.a`), and declared SOUP components tracked in `sbom.cdx.json`.
- **Static profile rules (`#![safety_class(A|B)]`)**:
  - Higher-class modules (Class B) cannot import lower-class modules (Class A) (`[E_PROFILE]`, referencing `CL-13` — 23/24 `stdlib/salus/` modules carry `#![safety_class(B)]` with `salus.net` at Class A; `salus lint` emits `W_MED_MIXED_SAFETY_CLASS` (`[CL-13]`) when linking mixed safety classes, and `CL-13` is `Tested` with scope stated in `spec/claims.md` while procedural review and SMT static proofs remain out of scope).
  - **IEC 62304 §5.3.5 non-segregation warning**: Static module-import rules restrict compile-time symbol direction only and do **not** provide runtime memory, CPU, or fault segregation (`docs/07-regulatory.md`); co-located software items share the process failure domain unless isolated at the OS/process boundary.
  - Class B forbids `.unwrap()`, `.expect()`, and explicit `panic(...)` across functions, nested functions, and `~T()` destructors (`[E_PROFILE]`).
  - Prototype `#![safety_class(C)]` additionally enforces allocation bans outside `#[init]` in both `typeck` and LLVM codegen, requires `#[bounded(N)]` (runtime panic limit `E_RUNTIME`, not SMT termination proof) on `for`/`while`/`loop` unless iterating a fixed array or constant range, emits LLVM `"warn-stack-size"="8192"` on non-`#[init]` functions, and forbids `async` and bare floats at exported boundaries; FFI `extern "C"` calls preserve FP rounding/FTZ via `fegetenv`/`fesetenv` (`-ffp-contract=off`, `[W_FP_ENV]`).
  - Exported non-test Class B functions must carry `#[req("...")]` traceability (`[E_PROFILE]`).
  - Any `#[allow(plaintext, ...)]` annotation in Class B requires a non-empty `reason = "..."` (`[E_TYPE]`).
- **`unsafe` audit**: Every `unsafe { ... }` block (including inside `~T()` destructors) must carry a non-empty `#[safety("...")]` justification audited in `unsafe-audit.json` (`CL-42`).
- **Protected PHI disclosure (`Phi.reveal(reason)`)**: `Phi.reveal(reason)` rejects empty or whitespace-only reasons at compile time for string literals (`[E_PHI]`) and at runtime across AST, MIR VM, and LLVM native (`[E_RUNTIME]`, `[CL-10]`), and emits an `audit:` line. **Prototype ceiling (`CL-10`)**: in this prototype, the emitted audit line writes to the process audit stream (`stderr` / runtime audit sink) rather than enforcing a tamper-evident cryptographic external store at the type level.

## 3. Known Limitations and Residual Usability Risks

- **Formative usability evaluation**: Per the 2026-12-06 roadmap decision ([08-roadmap.md](08-roadmap.md) §8.15), representative-user formative evaluation of the quarantine reconciliation CLI is recorded as "not measured" (`0` clinical participants), and `G3B-WALKTHROUGH-2026-001` exercised the in-memory Python controller model (`tools/quarantine_cli.py`) rather than an interactive live CLI build. Product manufacturers deploying the reconciliation CLI MUST review and mitigate residual use-error risks documented in `usability/reconciliation-cli-handoff.json` (bundled as `usability/handoff.json` inside the evidence package) within their own IEC 62366 usability engineering file.
- **External SOUP**: TLS (`OpenSSL`), SQLite (`libsqlite3`), AEAD/digest (`Monocypher` / `PicoSHA2`), optional `kcenon` C++ runtime libraries, and host OS libraries are inventoried in [spec/soup-inventory.md](../spec/soup-inventory.md) and tracked in `sbom.cdx.json` against the Target v1.x GA 90-day review / 72-hour advisory triage policy (`SECURITY.md`; Pre-Alpha `develop` is best-effort only, bus factor = 1).

## 4. Tool Qualification Kit Execution

Run the kit against the exact compiler and its adjacent `libsalus_rt.a`. Choose a new output directory to retain the synthetic sample, binary, test results, MIR trace, package and report. Without `--output` the kit prints a report and removes temporary artifacts.

```sh
make -C compiler/prototype all
python3 -IB tools/qualification_kit.py --compiler compiler/prototype/build/salus --output sample-evidence
python3 -IB tests/prototype/test_qualification_kit.py -v
```

The kit checks Class B rejections (missing `#[req]`, Class B importing Class A, missing `allow(plaintext)` reason, unmarked `unsafe {}`, native `salus evidence` non-release and invalid-usability refusals, and tampered binary refusal), audits the sample (`--safety-class B --json`), runs its test on AST, MIR and native, and executes its release binary. The two traceability rows share one decision. The kit requires both MIR branch outcomes at that location and asserts `mir_digest` equality across `coverage-matrix`, `provenance`, and `salus evidence` (`CL-59`). Its SBOM covers the sample source plus vendored `Monocypher` and `PicoSHA2` SOUP. A passing report applies only to this fixture. The product team must separately assess the actual product, dependencies, target and tool qualification.

Native `salus evidence --usability-handoff <file>` writes `evidence/manifest.json` (schema `salus.evidence.v1`, recording pre-instrumentation `mir_digest` and binding `usability_handoff_sha256` into `bundle_digest`), copies the validated handoff payload atomically to `evidence/usability/handoff.json`, and accepts a binary only when its bytes match a fresh default standalone host `--release` build. The command never runs the supplied binary. `tools/qualification_kit.py` writes `provenance.json`, `sbom.cdx.json`, `traceability.json`, and `unsafe-audit.json` from the sibling native `salus` commands alongside `evidence/manifest.json` (see [Evidence Parity Matrix](verification/evidence-parity-530.md)). `salus provenance` reports the comparison in `host_release_comparison`. Only `match` sets `reproducible` to true and `profile` to `release`. A different toolchain, custom link options, signing or a different backend may prevent a match. Rebuild older macOS releases to exclude temporary debug-map data. Matching bytes establish local reproducibility. Source history and signer identity require separate verification.

## 5. Product-Manufacturer Responsibilities

| Artifact / Activity | Toolchain Provider (Salus) | Product Manufacturer |
|---|---|---|
| Compiler & Runtime Provenance | Publishes source, qualification kit (`tools/qualification_kit.py`), and anomaly log | Pins `salus` + `libsalus_rt.a` SHA-256 hashes in `provenance.json` |
| Target Build Verification | Cross-checks AST/MIR/Native parity & `--release` byte-reproducibility | Runs kit on deployment target host and archives `evidence/manifest.json` |
| SOUP & Security Advisories | Tracks `OpenSSL`, `libsqlite3`, `monocypher`, and adapters in `sbom.cdx.json` | Evaluates clinical SOUP impact, applies advisories (`SECURITY.md`), and validates updates |
| Usability & Clinical Approval | Ships reconciliation CLI use-risk handoff (`usability/handoff.json`) | Owns full IEC 62366 usability file, external RA review, pen-test, and clinical sign-off |

Checklist for adopting organizations:

1. Pin the Salus compiler binary SHA-256 and target runtime in `provenance.json`.
2. Execute the qualification kit on the target build environment and retain the output with the product's release evidence package (`evidence/manifest.json`).
3. Verify patched releases and security advisories per [SECURITY.md](../SECURITY.md).
4. Complete external Regulatory Affairs (RA) review, penetration testing, and clinical domain approval prior to clinical deployment (`docs/prereg/g4-decision-package.md`).

## 6. External RA Review Submission & Blocking-Finding Resolution Protocol (`#71`, `#27`)

- **Gate Status**: **Pending External RA Review** (`Issue #71`, linked release evidence package `Issue #27`). Prototype automated checks pass, but formal external regulatory sign-off has not been performed.
- **Decision #23 Two-Tier LLM-Proxy Milestone Record**: For solo-project milestone tracking ([08-roadmap.md](08-roadmap.md) Decision `#23`), an adversarial LLM-proxy RA audit (`review/g4-llm-proxy/ra-review-71.json`, `independent_human_reviewers: 0`) satisfies `personal_milestone_ready: true` only; `clinical_regulatory_ready` and `v1_release_ready` remain `false` until independent human external RA review signs off below.
- **Version-Bound Artifacts**: Executing `python3 -IB tools/qualification_kit.py --output <dir>` binds `tool_version` (from `VERSION`), `host_platform`, `kit_repository_head`, `compiler_sha256`, `runtime_sha256`, `binary_sha256`, `safety_manual_sha256` (`docs/safety-manual.md`), `soup_inventory_sha256` ([spec/soup-inventory.md](../spec/soup-inventory.md)), and `kcenon_lock_sha256` (`runtime/adapters/kcenon.lock.json`) into both `report.json` and `evidence/provenance.json`, alongside `evidence/manifest.json` (`salus.evidence.v1`) and `evidence/usability/handoff.json`.
- **Sample Product & Reference Linkage (`#27`, `M14`)**: The kit validates Class B profile enforcement, MIR branch traceability, CycloneDX 1.5 SBOM generation, and non-release/usability-handoff refusal natively via `salus evidence --usability-handoff`; runtime integration patterns are illustrated by the `M14` reference example ([examples/hospital_gateway/README.md](../examples/hospital_gateway/README.md)).

### External RA Review Checklist & Finding Ledger

| RA Verification Item | Bound Evidence Artifact | Pass Criterion | Status |
|---|---|---|---|
| Class A/B scope, TCB boundary, and manufacturer duties | `docs/safety-manual.md` (`safety_manual_sha256`) | Boundary clarity and 0 unresolved Class A/B applicability gaps | [ ] Pass / [ ] Remediate |
| SOUP inventory, `kcenon` lockfile, and CycloneDX SBOM | `spec/soup-inventory.md`, `kcenon.lock.json`, `sbom.cdx.json` | All runtime/vendored SOUP accounted for with Target v1.x GA 90d/72h lifecycle (`SECURITY.md`; Pre-Alpha best-effort) | [ ] Pass / [ ] Remediate |
| Version-bound qualification kit & non-release profile refusal | `report.json`, `evidence/provenance.json`, `evidence/traceability.json` | Exact SHA-256 bindings and `non_release_refused: true` confirmed on target host | [ ] Pass / [ ] Remediate |
| Reconciliation CLI residual use-risk handoff (`G3b-9`) | `evidence/usability/handoff.json`, `usability/` | Manufacturer IEC 62366 mitigation duty documented (`formative_usability: "not measured"`) | [ ] Pass / [ ] Remediate |

Blocking Finding Log: _None recorded yet — external RA review (#71) not started. Any blocking finding must record ID, severity, affected artifact SHA-256, remediation commit, and external reviewer re-verification before G4 criterion 1 can pass._
