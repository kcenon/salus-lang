# Changelog

All notable changes to Salus are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [docs/versioning-policy.md](docs/versioning-policy.md) (`MAJOR.MINOR.PATCH[-PRERELEASE]`).

> **Pre-Release Engineering Notice**: Tags `0.2.0-alpha.*` are non-clinical research prototypes (`clinical_regulatory_ready: false`, `v1_release_ready: false`, solo maintainer `bus factor = 1`). They must not be used for medical device software, production, or real patient data (`#32`).

## [Unreleased]

### Language Primitives, Slices & PHI Ownership
- **Scalar Primitives (`i8`, `i16`, `usize`, `char`) (`#575`)**: Implemented `i8`, `i16`, `usize`, and UTF-8 Unicode scalar `char` literals, checked arithmetic/shifts, lossless vs. lossy casts, surrogate-gap-aware pattern exhaustiveness, C ABI sign/zero-extension attributes, bindgen/LSP support, and paired EN/KO docs across AST, MIR VM, and LLVM native engines.
- **Zero-Copy Slices (`&[T]`, `&mut [T]`) (`#576`)**: Implemented borrowed array/`Vec`/sub-slice views (`&a[lo..hi]`, `..=`, open bounds, array/`Vec` coercion), in-place non-`Copy` slice reads/writes, return-borrow parameter origin tracking and mutable-slice aliasing checks (`E_BORROW`), 3-engine runtime parity, and paired EN/KO docs.
- **Non-`Copy` `Phi<T>` & `PatientId` Ownership with Pure `.clone()` (`#577`)**: Enforced move-only ownership for all `Phi<T>` instantiations and `PatientId` (`E_MOVE`), added pure `.clone()` enforcement (`E_PHI` `[CL-72]`), aligned `#[derive(Clone)]`, Class C static checks, REPL, compiler-delegated semantic LSP (`editor_clone_methods`) plus hardened single-file syntax fallback, and synchronized paired EN/KO guides (`safety`, `status`, `cheatsheet`, `usage`, `README`).

### Safety, Runtime Parity & Tooling Alignment
- **AST/MIR/LLVM Safety-Class & Primitive Parity**: Enforced pre-typecheck safety profile bans uniformly across AST, MIR, LLVM, and REPL paths alongside Class C static boxed-array/object and heap-clone checks; widened unary `!` / `-` overload resolution to local bindings and structs/enums; aligned unsigned `u8`/`u16`/`u32`/`u64` integer behavior, nested variant pattern binding, and `#[test_only]` / general `type` alias validation across all three engines.
- **Native Runtime & Adapter Hardening**: Enforced deterministic `atexit` teardown and handle-table cleanup across all six `kcenon` adapter registries, single-process exclusive WAL locking (`SALUS_DB_ERR_LOCKED = -9`) in `salus.db`, and atomic non-overwriting C-STORE SCP conflict rejection (`0xC001`) in `salus.dicom`.
- **CLI, LSP & Stdlib Additions**: Enabled `salus emit-llvm --release` with `CL-01` recording/tracing mutual exclusions, added `--kcenon-adapters` filtering to `salus sbom` and `cli_report`, tightened native LSP `unit` semantic token modifiers to unit-typed numeric annotations (`f64[...]`/`f32[...]`/`i32[...]`/`i64[...]`), added `fhir::{parse_patient_unverified, unverified_patient_display, FhirPatientDisplay, classify_http_write_attempt, classify_conditional_create}` plus `DbHandle::{count, begin, commit, rollback}` helpers, and aligned `Dockerfile` header docs (`dev (default)` target; `cli` stage notes `libsqlite3-dev`/`libssl-dev`).
- **Documentation & Parity Reconciliation**: Aligned paired EN/KO specifications, guides, Claims Register notes (`19 Evidenced / 6 Tested / 53 Design only`), SOUP/third-party notices, container documentation, and VS Code extension documentation with verified prototype behavior.

## [0.2.0-alpha.4] - 2026-12-24

### Traceability, Verification Reports & Release Safety
- **CL-01 Release Guards & Test Traceability (`#560`, `#562`, `#563`, `#564`)**: Enforced `CL-01` release trace/record guards and reconciled runtime/spec contracts (`#560`), added native `#[test("ID")]`, `--evidence`, and traceable test-group reporting (`#562`), emitted automatic `.salproj` build/verification reports (`#563`), and added offline script-free HTML reports with portable repository-relative paths (`#564`).

### IDE, Native LSP & Developer Workflows
- **VS Code P0–P3 Extension & Native LSP (`#566`, `#567`, `#568`, `#570`)**: Added `.salproj` TextMate grammar, completions, links, offline HTML report viewer, `#[test("ID")]` discovery, and clinical safety snippets (`#566`); clinical safety linter (`salus lint --json` + QuickFix), Traceability Matrix & Static Safety Audit views, safety-boundary gutter decorations, CodeLens, and supply-chain/seal commands (`#567`); native `salus lsp` inlay hints, semantic tokens (`phi`/`unit`/`unsafe`), trace-ID completion, and DX commands (`new`/`pkg`/`doc`/`units`) (`#568`); and `salus.build.*` build profiles plus declarative `tasks.json` `"type": "salus"` TaskProvider (`#570`).

### Tooling, Documentation Parity & CI
- **Docs, CI Gating, Lint & Verification Parity (`#561`, `#565`, `#569`, `#571`, `#572`)**: Synchronized user guides, CLI references, claim summaries, runtime docs, 14 SVG diagrams, and doccheck parity/anchor checks (`#561`, `#569`); gated unchanged-path and redundant macOS checks on `develop` PRs (`#565`); aligned `tools/verify.py` `STAGE_INPUTS` and `StageInputsCoverReads` exceptions (`#571`); filtered imported `salus.*` stdlib noise by default in `salus lint` with `--include-stdlib` opt-in; and modernized `tools/vscode-templates/tasks.json` (`#572`).
- **Pre-Release Bump & Qualification Evidence (`#573`, `bd0cb19`)**: Bumped authoritative `VERSION` to `0.2.0-alpha.4`, published 14-suite quality/coverage snapshot `review/quality/quality-bd0cb19.md` (`73.02%` line / `59.68%` branch coverage across `79` files), and refreshed single-ancestor Darwin-arm64 and Linux-aarch64 4-suite target-approval evidence.

## [0.2.0-alpha.3] - 2026-12-22

### Compiler, Concurrency & Runtime Hardening
- **FFI Exception Safety, SBOM CLI, LSP & Workflow Fixes (`#516`, `#548`)**: Guarded `extern "C"` FFI pool/network boundaries against C++ unwind and job-cancellation leaks, checked `pthread_key_create` / `pthread_setspecific` status across C99 shims, emitted deterministic CycloneDX 1.5 `serialNumber` (`urn:uuid:`) and `license.name` in `salus sbom`, enabled cross-file `prepareRename` in `salus lsp`, fixed macOS non-deterministic `tar` provenance metadata and `.vsix` SBOM attestations, and documented non-destructive superseding notes on retired G4 dossier paths.
- **Layered Compiler & Runtime Teardown Architecture (`#525`, `#549`)**: Documented the C99-vs-`kcenon` consolidation decision (`ADR-015`), modularized `compiler/prototype/` into `frontend/`, `typeck/`, `mir/`, `codegen/`, `runtime/`, and `cli/` directories, and hardened runtime destructor/teardown ordering.
- **Safety Class C, Async Locks/DNS & Coroutine Executor (`#524`, `#550`)**: Closed Safety Class C allocation/panic holes across lowering and codegen, eliminated lock-across-`.await` and blocking-DNS hazards with `ADR-016`, retired dead `salus_rt_exec` scaffolding (`native_rt_exec.cpp` / `runtime/abi/salus_rt_exec.h`), and strengthened async runtime ownership checks.
- **Generic Signature ICE Fixes & Lock Guard Mutation Coverage (`#516`, `#553`)**: Rejected generic `main`, `constexpr fn`, `#[test] fn`, and `task::supervise` `on_fail` handlers with `E_TYPE` before `signatures.at()` lookups, added the `fuzz-nightly` `generic_main_crash.sal` regression seed, and closed the `assert({ g.set(9); true })` lock-guard mutation gap.
- **Release Recording Strip (`CL-01`) & Quality Tool Alignment (`#516`, `#554`)**: Decoupled runtime panic/task entrypoints from `RecordSession` / `SALNAT01` in `--release` binaries while preserving the single `libsalus_rt.a` (23 `RT_SOURCES`), enabled section GC for Linux release links, aligned `prototype-quality.yml` to 14 suites with `fetch-depth: 0`, and expanded `tools/doccheck/parity.py` checks across `CLAUDE.md`, `RT_SOURCES`, ABI headers, and stdlib modules.

### Clinical Stdlib Boundaries & Qualification
- **Clinical Stdlib Hardening & C99 Shim Coverage (`#526`, `#551`)**: Added configurable non-loopback `*_bind` DICOM SCP helpers, bounded concurrent SCP associations (`16`), `wake_fd` clean shutdown, and OpenSSL 4 compatibility; isolated `salus.db` per-thread TLS state with `Option<str>` fidelity; added binary `write_bytes`/`read_bytes`, checked UTF-8 reads, and HTTP keep-alive/TLS profile bounds in `salus.tls`/`salus.http`; enforced closed R4 resource typing, `FhirPatientPhi`, HL7 `MSH-18` / `OBR->OBX` order groups, and TUI Jamo/control-char handling; and added `--with-shims`/`--shims-only` coverage plus `spec/clinical-stdlib-boundaries.{md,ko.md}`.
- **Documentation & Spec Reconciliation (`#516`, `#555`)**: Reclassified `salus.crypto` as a 3-engine module (`16` 3-engine + `8` native-FFI) across active EN/KO docs and anchors, fixed the `CL-04` -> `CL-06` typo in `docs/prereg/toolchain-quality.{md,ko.md}`, clarified solo-maintainer self-verification (`0` independent human reviewers; `#32` open) in `README.{md,ko.md}`, and documented `256` nested-call / CPU-job limits and supported vs. unsupported borrow forms.
- **Unified Snapshot & Target-Approval Refresh (`#516`, `#552`)**: Bumped authoritative `VERSION` to `0.2.0-alpha.3`, published 14-suite quality/coverage snapshot `review/quality/quality-9310a8e.md` (`72.01%` line / `59.27%` branch coverage across `78` files), and refreshed single-ancestor Darwin-arm64 and Linux-aarch64 4-suite target-approval evidence.

## [0.2.0-alpha.2] - 2026-12-21

### Security & Soundness
- **Memory & Concurrency Soundness (`#517`, `#527`)**: Sealed safe use-after-free in `Mutex::into_inner()` / `RwLock::into_inner()`, fixed LLVM FFI `free_cstrs` use-after-free, closed `Phi::map` / supervised-task audit exfiltration paths, and hardened CPU thread-pool task lifetime bounds.
- **Clinical Gateway & FHIR Safety (`#518`, `#528`)**: Stopped fabricating zero values for missing FHIR `Observation` readings and hardened `hospital_gateway` authentication, mTLS validation, and SQLite outbox atomicity.
- **Supply Chain, Licensing & IDE Templates (`#519`, `#532`)**: Bundled `LICENSE`, `NOTICE`, `TRADEMARKS.md`, and `THIRD-PARTY-NOTICES.txt` in release archives, enabled GitHub OIDC/Sigstore artifact attestations, generated CycloneDX 1.5 SBOMs from assembled release archives, and cleaned repository-specific paths from VS Code templates (`tools/vscode-templates/`).

### Toolchain, Runtime & Verification
- **Strict Verification & Editor CI (`#520`, `#540`)**: Enforced fail-closed `tools/verify.py` `ci-profile` gates and wired VS Code extension host suites into CI.
- **Test & Fuzzer Consolidation (`#529`, `#531`, `#534`–`#539`)**: Extended declarative `.sal` / `.case` runner directives, ported Wave 1–3 `test_cli.py` cases, retired legacy Python model-simulation suites with product-boundary enforcement (`tools/check_boundary.py`), and re-sourced G3/G3b fuzzers.
- **Native CLI Release Tooling (`#530`, `#533`)**: Retired Python release/evidence wrappers in favor of native C++20 CLI subcommands (`salus sbom`, `salus provenance`, `salus evidence`, `salus verify-binary`).
- **Packaging, Stdlib Discovery & Target Approval (`#509`, `#511`, `#512`)**: Added `tools/install-release.sh` with relocatable stdlib/runtime discovery, bundled multi-platform `.vsix` extensions in release archives, added `macos-arm64` target-approval CI, and refreshed Darwin-arm64 / Linux-aarch64 4-suite qualification bundles at `0.2.0-alpha.2`.

### Medical Domain & TUI
- **Pure-Salus TUI & Hardening (`#515`, `#521`, `#541`)**: Introduced `stdlib/salus/tui.sal`, fixed box-drawing off-by-one bounds, closed `term::read_event` UTF-8/CSI input leaks, corrected display-width calculation, and expanded TUI capability negotiation.
- **DICOM & FHIR Protocol Depth (`#97`, `#102`, `#510`, `#513`, `#514`)**: Added DICOM MWL C-FIND SCU/SCP and Storage Commitment N-ACTION/N-EVENT-REPORT SCU/SCP wire interop suites with `fsync` durability, plus FHIR `StructureDefinition` IG validator and pinned KR/US Core bundles.

### IDE & Debugging
- **VS Code Launch, DAP & LSP (`#522`, `#542`)**: Repaired `.vscode/launch.json` Run/Debug configs, fixed DAP structured locals inspection, deduplicated `.salproj` LSP diagnostics, and aligned EN/KO localization bundles.

### Documentation & Parity
- **Claims Reconciliation, EN/KO Parity & Snapshot Refresh (`#523`, `#543`)**: Reconciled `spec/claims.{md,ko.md}` (`19` Evidenced, `6` Tested, `53` Design only), aligned active EN/KO counts (`24` stdlib modules, `9` C ABI headers, `31` curated UCUM atoms, `85` runnable examples), translated untranslated Hangul in English docs, added `tools/doccheck/parity.py`, created `CHANGELOG.md`, and published clean baseline quality snapshot `review/quality/quality-c2097b6.md` (`70.88%` line / `58.88%` branch coverage across `79` measured files).

## [0.2.0-alpha.1] - 2026-12-20

- **Initial Engineering Pre-Release (`#479`–`#490`, `#506`, `#508`)**: Established single authoritative `VERSION`, POSIX-only v1 policy (`ADR-013`), `stdlib/salus/` Class B annotations (`#480`–`#482`), unboxed LLVM lowering and stackless MIR coroutines (`#487`–`#488`), clinical stdlib daemons (`#489`), bilingual versioning policy (`docs/versioning-policy.md`), and multi-platform release/container pipelines (`Milestone M16`).
