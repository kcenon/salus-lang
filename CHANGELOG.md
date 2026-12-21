# Changelog

All notable changes to Salus are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [docs/versioning-policy.md](docs/versioning-policy.md) (`MAJOR.MINOR.PATCH[-PRERELEASE]`).

> **Pre-Release Engineering Notice**: Tags `0.2.0-alpha.*` are non-clinical research prototypes (`clinical_regulatory_ready: false`, `v1_release_ready: false`, solo maintainer `bus factor = 1`). They must not be used for medical device software, production, or real patient data (`#32`).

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
