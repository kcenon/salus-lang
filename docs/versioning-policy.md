# Salus Versioning, Compatibility, and Deprecation Policy

> **Language**: **English** | [한국어](versioning-policy.ko.md)

- **Authoritative Version File**: [`VERSION`](../VERSION) (`0.2.0-alpha.3`)
- **Status**: Pre-Alpha Engineering Policy (`clinical_regulatory_ready: false`, `v1_release_ready: false`, solo maintainer `bus factor = 1`)
- **Tracking**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#490](https://github.com/kcenon/salus-lang/issues/490) · [Security Policy](../SECURITY.md)

---

## 1. Release Train and SemVer 2.0 Scheme

Salus follows **Semantic Versioning 2.0 (`MAJOR.MINOR.PATCH[-PRERELEASE]`)** rooted in a single repository-level source of truth:

| Phase | Tag / `VERSION` Pattern | GitHub Release Flag | Intended Scope & Audience |
|---|---|---|---|
| **Pre-Alpha -> Alpha** | `0.2.0-alpha.N`, `0.3.0-alpha.N` | Pre-release (`--prerelease`) | Conservative remediation milestones, POSIX toolchain hardening (`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`), synthetic-data evaluation only |
| **Beta** | `0.Y.0-beta.N` | Pre-release (`--prerelease`) | Frozen `Class A/B` syntax/stdlib surfaces and multi-platform qualification dry runs |
| **Release Candidate** | `1.0.0-rc.N` | Pre-release (`--prerelease`) | Pre-GA freeze contingent on external human RA/security review readiness (`#32`, `#71`, `#73`) |
| **General Availability** | `1.0.0` (`v1.x`) | Production release | Supported Class A/B medical systems toolchain (conditional on `#32` sign-off and staffing beyond `bus factor = 1`) |

> [!IMPORTANT]
> An `alpha` or `beta` Git tag (`v0.2.0-alpha.3`) establishes software configuration management, SBOM/provenance traceability, and reproducible build verification only. It does **not** certify clinical compliance, IEC 62304 tool qualification, or production medical readiness (`clinical_regulatory_ready: false`).

---

## 2. Single Authoritative Version Mapping

All deliverables derive their version string from root [`VERSION`](../VERSION) (`0.2.0-alpha.3`) without drifting independent constants:

| Surface | Binding Mechanism | Pre-Alpha Alignment Check |
|---|---|---|
| **Compiler CLI & `version.hpp`** | `salus::kSalusVersion` in `compiler/prototype/version.hpp` (`salus --version`) | Checked by `tests/prototype/test_cli_lint_and_safety_class.py` and `release-multiplatform.yml` |
| **LSP Server (`salus lsp`)** | `initialize` `result.serverInfo.version` uses `salus::kSalusVersion` | Replaces legacy stale `0.4.0` string |
| **CycloneDX / SPDX SBOM** | `salus sbom` emits `salus::kSalusVersion` for `salus`, `libsalus_rt`, and C99 shims | Replaces legacy `0.1.6` literals in `compiler/prototype/cli/cli_sbom.cpp` |
| **Qualification Kit** | `tools/qualification_kit.py` reads `ROOT / "VERSION"` as `TOOL_VERSION` | Asserts `salus --version == f"salus {TOOL_VERSION}"` |
| **OCI Containers (`Dockerfile`)** | `ARG SALUS_VERSION` defaults to `0.2.0-alpha.3` and `.github/workflows/docker-multiarch.yml` injects `VERSION` | Populates `org.opencontainers.image.version` |
| **VS Code Extension (`.vsix`)** | `editors/vscode/package.json` stores numeric `X.Y.Z` (`0.2.0`) matching `VERSION`'s core; `package.cjs` rejects core mismatch and passes `--pre-release` when `VERSION` carries `-alpha`/`-beta`/`-rc` | Required because VS Code Marketplace / `@vscode/vsce` rejects hyphenated SemVer suffixes in `"version"` |
| **Git Tags & Releases** | Tag `v<VERSION>` (e.g., `v0.2.0-alpha.3`); `release-multiplatform.yml` aborts if `${GITHUB_REF_NAME#v} != VERSION` | Uploads `.tar.gz`, `.vsix`, `SHA256SUMS`, `.cyclonedx.sbom.json`, `.provenance.json`, and GitHub OIDC/Sigstore artifact attestations |

---

## 3. Compatibility Guarantees (`v0.x` vs. `v1.0+`)

| Interface | `v0.x` (Pre-Alpha / Alpha / Beta) | `v1.0+` (Target GA) |
|---|---|---|
| **Core Language & 3-Engine Semantics** | Additive stabilization expected; breaking cleanups allowed across minor `0.Y.0` bumps with release notes and claim-ledger updates | Backwards-compatible within major version `1.x` |
| **Standard Library (`stdlib/salus/*.sal`)** | Prototype APIs (`#![safety_class(B)]` across 23/24 modules; `salus.net` at Class A) may tighten validation and error variants across minor releases | Public module signatures follow SemVer; deprecated symbols preserved across deprecation window |
| **Flat C ABI (`runtime/abi/salus_rt_*.h`)** | Struct layouts and ABI error codes are versioned explicitly; breaking C ABI changes bump minor version in `0.x` | Binary-compatible additive extensions only within major version |
| **CLI Machine Schemas & `.salrec`** | `salus.provenance.v1`, `salus.evidence.v1`, `salus-g4-review-dossier-v1`, CycloneDX 1.5, SPDX 2.3, and `.salrec` `SALREC01`/`SALREC02` evolve only via new schema IDs or additive fields | Old schema readers retained across full `1.x` major line |
| **LSP / DAP / VS Code Settings** | JSON-RPC & DAP extensions negotiate capability flags cleanly (`sources 1`, `revisions 1`) | Backwards-compatible capability negotiation |

---

## 4. Deprecation Windows & Security Exceptions

1. **`v0.x` (Pre-Alpha / Alpha / Beta)**:
   - Planned breaking changes or removals emit at least **1 minor release** of deprecation notice in release notes and affected docs/CLI warnings, except security/safety fixes.
   - Pre-`v0.2.0-alpha.1` unaligned legacy version strings (`0.1.6`, LSP `0.4.0`, VS Code `0.39.0` -> `0.2.0` pre-release) are retired immediately with the `v0.2.0-alpha.1` baseline.
2. **`v1.0+` (Target GA)**:
   - Deprecated APIs, CLI flags, or schema fields remain functional (with compile/lint/CLI deprecation warnings) for at least **2 minor releases or 12 months** (whichever is longer), and are removed only in the next major release (`v2.0.0`).
3. **Security / Patient-Safety Exceptions**:
   - Cryptographic downgrades, memory-safety holes, fail-open validators, or SOUP vulnerabilities (CVE) may introduce immediate breaking rejections in any patch release, accompanied by a [Security Policy](../SECURITY.md) advisory and `CL-*` / SBOM update.
4. **Supported Targets Policy**:
   - `v0.x` and `v1.0` support only POSIX hosts (`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`) per [ADR-013](adr/adr-013-posix-v1-platform-policy.md). Native Windows targets (`*-windows-*`, MSVC, MinGW) fail closed until a future qualified milestone under [#89](https://github.com/kcenon/salus-lang/issues/89).
