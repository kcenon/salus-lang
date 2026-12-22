# Changelog

All notable changes to Salus are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [docs/versioning-policy.md](docs/versioning-policy.md) (`MAJOR.MINOR.PATCH[-PRERELEASE]`).

> **Pre-Release Engineering Notice**: Tags `0.2.0-alpha.*` are non-clinical research prototypes (`clinical_regulatory_ready: false`, `v1_release_ready: false`, solo maintainer `bus factor = 1`). They must not be used for medical device software, production, or real patient data (`#32`).

## [0.2.0-alpha.3] - 2026-12-22

### Compiler, Concurrency & Runtime Hardening
- **FFI Exception Safety, SBOM CLI, LSP & Workflow Fixes (`#516`, `#548`)**: Guarded `extern "C"` FFI pool/network boundaries against C++ unwind and job-cancellation leaks, checked `pthread_key_create` / `pthread_setspecific` status across C99 shims, emitted deterministic CycloneDX 1.5 `serialNumber` (`urn:uuid:`) and `license.name` in `salus sbom`, enabled cross-file `prepareRename` in `salus lsp`, fixed macOS non-deterministic `tar` provenance metadata and `.vsix` SBOM attestations, and documented non-destructive superseding notes on retired G4 dossier paths.
- **Layered Compiler & Runtime Teardown Architecture (`#525`, `#549`)**: Documented the C99-vs-`kcenon` consolidation decision (`ADR-015`), modularized `compiler/prototype/` into `frontend/`, `typeck/`, `mir/`, `codegen/`, `runtime/`, and `cli/` directories, and hardened runtime destructor/teardown ordering.
- **Safety Class C, Async Locks/DNS & Coroutine Executor (`#524`, `#550`)**: Closed Safety Class C allocation/panic holes across lowering and codegen, eliminated lock-across-`.await` and blocking-DNS hazards with `ADR-016`, retired dead `salus_rt_exec` scaffolding (`native_rt_exec.cpp` / `runtime/abi/salus_rt_exec.h`), and strengthened async runtime ownership checks.

### Clinical Stdlib Boundaries & Qualification
- **Clinical Stdlib Hardening & C99 Shim Coverage (`#526`, `#551`)**: Added configurable non-loopback `*_bind` DICOM SCP helpers, bounded concurrent SCP associations (`16`), `wake_fd` clean shutdown, and OpenSSL 4 compatibility; isolated `salus.db` per-thread TLS state with `Option<str>` fidelity; added binary `write_bytes`/`read_bytes`, checked UTF-8 reads, and HTTP keep-alive/TLS profile bounds in `salus.tls`/`salus.http`; enforced closed R4 resource typing, `FhirPatientPhi`, HL7 `MSH-18` / `OBR->OBX` order groups, and TUI Jamo/control-char handling; and added `--with-shims`/`--shims-only` coverage plus `spec/clinical-stdlib-boundaries.{md,ko.md}`.
- **Unified Snapshot & Target-Approval Refresh (`#516`)**: Bumped authoritative `VERSION` to `0.2.0-alpha.3` and scheduled unified quality/coverage snapshot and single-ancestor Darwin-arm64 / Linux-aarch64 4-suite target-approval evidence refresh on `develop`.

## [0.2.0-alpha.2] - 2026-12-21

### Security & Soundness
- **Memory & Concurrency Soundness (`#517`, `#527`)**: Sealed safe use-after-free in `Mutex::into_inner()` / `RwLock::into_inner()`, fixed LLVM FFI `free_cstrs` use-after-free, closed `Phi::map` / supervised-task audit exfiltration paths, and hardened CPU thread-pool task lifetime bounds.
- **Clinical Gateway & FHIR Safety (`#518`, `#528`)**: Stopped fabricating zero values for missing FHIR `Observation` readings and hardened `hospital_gateway` authentication, mTLS validation, and SQLite outbox atomicity.
- **Supply Chain, Licensing & IDE Templates (`#519`, `#532`)**: Bundled `LICENSE`, `NOTICE`, `TRADEMARKS.md`, and `THIRD-PARTY-NOTICES.txt` in release archives, enabled GitHub OIDC/Sigstore artifact attestations, generated CycloneDX 1.5 SBOMs from assembled release archives, and cleaned repository-specific paths from VS Code templates (`tools/vscode-templates/`).

### Toolchain, Runtime & Verification
- **Strict Verification & Editor CI (`#520`, `#540`)**: Enforced fail-closed `tools/verify.py` `ci-profile` gates and wired VS Code extension host suites into CI.
- **Test & Fuzzer Consolidation (`#529`, `#531`, `#534`–`#539`)**: Extended declarative `.sal` / `.case` runner directives, ported Wave 1–3 `test_cli.py` cases, retired legacy Python model-simulation suites with product-boundary enforcement (`tools/check_boundary.py`), and re-sourced G3/G3b fuzzers.
- **Native CLI Release Tooling (`#530`, `#533`)**: Retired Python release/evidence wrappers in favor of native C++20 CLI subcommands (`salus sbom`, `salus provenance`, `salus evidence`, `salus provenance --verify` / `verify-binary`).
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
