# Salus Safety Manual (Pre-Qualification Draft, Target: IEC 62304 Class A/B)

> **Language**: **English** | [한국어](safety-manual.ko.md)

> **Status**: Salus is currently a pre-qualification prototype toolchain. It has **not** completed formal IEC 62304 / ISO 13485 tool qualification, and no claim of regulatory compliance is made (see `docs/guide/faq.md`). This document defines the **intended** target scope, trusted computing base, known limitations, and product-manufacturer responsibilities for organizations evaluating or qualifying Salus.

## 1. Target Scope and Safety Classes

- **Target Scope (Pre-Qualification)**: Intended to support development of IEC 62304 Class A and Class B medical software on `x86_64-unknown-linux-gnu` once independently validated and qualified by the product manufacturer.
- **Out of Scope**: IEC 62304 Class C / hard real-time / allocation-free embedded targets, wasm32 web viewers, 3D rendering, and GUI frameworks.

## 2. Trusted Computing Base (TCB) and Profile Enforcement

![Trusted Computing Base (TCB) & Shared Responsibility](images/diagrams/tcb-shared-responsibility.svg)

- **TCB boundary**: The Salus compiler front-end/type-checker/MIR-to-LLVM backend (`compiler/prototype/`), the native runtime library (`libsalus_rt.a`), and declared SOUP components tracked in `sbom.cdx.json`.
- **Static profile rules (`#![safety_class(A|B)]`)**:
  - Higher-class modules (Class B) cannot import lower-class modules (Class A) (`E_PROFILE`, `CL-13`).
  - Class B forbids `.unwrap()`, `.expect()`, and explicit `panic(...)`.
- **`unsafe` audit**: Every `unsafe { ... }` block must carry a non-empty `#[safety("...")]` justification audited in `unsafe-audit.json` (`CL-42`).

## 3. Known Limitations and Residual Usability Risks

- **Formative usability evaluation**: Per the 2026-12-06 roadmap decision ([08-roadmap.md](08-roadmap.md) §8.15), representative-user formative evaluation of the quarantine reconciliation CLI is recorded as "not measured". Product manufacturers deploying the reconciliation CLI MUST review and mitigate residual use-error risks documented in `usability/handoff.json` within their own IEC 62366 usability engineering file.
- **External SOUP**: TLS (`OpenSSL`), SQLite (`libsqlite3`), AEAD/digest (`Monocypher` / `PicoSHA2`), optional `kcenon` C++ runtime libraries, and host OS libraries are inventoried in [spec/soup-inventory.md](../spec/soup-inventory.md) and tracked in `sbom.cdx.json` with a 90-day review cadence and 72-hour advisory SLA (`SECURITY.md`).

## 4. Tool Qualification Kit Execution

Run the kit against the exact compiler and its adjacent `libsalus_rt.a`. Choose a new output directory to retain the synthetic sample, binary, test results, MIR trace, package and report. Without `--output` the kit prints a report and removes temporary artifacts.

```sh
make -C compiler/prototype all
python3 -IB tools/qualification_kit.py --compiler compiler/prototype/build/salus --output sample-evidence
python3 -IB tests/prototype/test_qualification_kit.py -v
```

The kit checks a Class B rejection, audits the sample, runs its test on AST, MIR and native, and executes its release binary. The two traceability rows share one decision. The kit requires both MIR branch outcomes at that location. Its SBOM covers the sample source. A passing report applies only to this fixture. The product team must separately assess the actual product, dependencies, target and tool qualification.

`salus evidence` accepts a binary only when its bytes match a fresh default standalone host `--release` build. The command never runs the supplied binary. `salus provenance` reports the comparison in `host_release_comparison`. Only `match` sets `reproducible` to true and `profile` to `release`. A different toolchain, custom link options, signing or a different backend may prevent a match. Rebuild older macOS releases to exclude temporary debug-map data. Matching bytes establish local reproducibility. Source history and signer identity require separate verification.

## 5. Product-Manufacturer Responsibilities

| Artifact / Activity | Toolchain Provider (Salus) | Product Manufacturer |
|---|---|---|
| Compiler & Runtime Provenance | Publishes source, qualification kit (`tools/qualification_kit.py`), and anomaly log | Pins `salus` + `libsalus_rt.a` SHA-256 hashes in `provenance.json` |
| Target Build Verification | Cross-checks AST/MIR/Native parity & `--release` byte-reproducibility | Runs kit on deployment target host and archives `evidence-manifest.json` |
| SOUP & Security Advisories | Tracks `OpenSSL`, `libsqlite3`, `monocypher`, and adapters in `sbom.cdx.json` | Evaluates clinical SOUP impact, applies advisories (`SECURITY.md`), and validates updates |
| Usability & Clinical Approval | Ships reconciliation CLI use-risk handoff (`usability/handoff.json`) | Owns full IEC 62366 usability file, external RA review, pen-test, and clinical sign-off |

Checklist for adopting organizations:

1. Pin the Salus compiler binary SHA-256 and target runtime in `provenance.json`.
2. Execute the qualification kit on the target build environment and retain the output with the product's release evidence package (`evidence-manifest.json`).
3. Verify patched releases and security advisories per [SECURITY.md](../SECURITY.md).
4. Complete external Regulatory Affairs (RA) review, penetration testing, and clinical domain approval prior to clinical deployment (`docs/prereg/g4-decision-package.md`).

## 6. External RA Review Submission & Blocking-Finding Resolution Protocol (`#71`, `#27`)

- **Gate Status**: **Pending External RA Review** (`Issue #71`, linked release evidence package `Issue #27`). Prototype automated checks pass, but formal external regulatory sign-off has not been performed.
- **Version-Bound Artifacts**: Executing `python3 -IB tools/qualification_kit.py --output <dir>` binds `tool_version` (`0.1.6`), `host_platform`, `kit_repository_head`, `compiler_sha256`, `runtime_sha256`, `binary_sha256`, `safety_manual_sha256` (`docs/safety-manual.md`), `soup_inventory_sha256` ([spec/soup-inventory.md](../spec/soup-inventory.md)), and `kcenon_lock_sha256` (`runtime/adapters/kcenon.lock.json`) into both `report.json` and `evidence/provenance.json`, alongside `evidence/evidence-manifest.json` (`salus-evidence-package-v1`) and `evidence/usability/handoff.json`.
- **Sample Product & Reference Linkage (`#27`, `M14`)**: The kit validates Class B profile enforcement, MIR branch traceability, CycloneDX 1.5 SBOM generation, and non-release rejection via [tools/salus_evidence.py](../tools/salus_evidence.py); runtime integration patterns are illustrated by the `M14` reference example ([examples/hospital_gateway/README.md](../examples/hospital_gateway/README.md)).

### External RA Review Checklist & Finding Ledger

| RA Verification Item | Bound Evidence Artifact | Pass Criterion | Status |
|---|---|---|---|
| Class A/B scope, TCB boundary, and manufacturer duties | `docs/safety-manual.md` (`safety_manual_sha256`) | Boundary clarity and 0 unresolved Class A/B applicability gaps | [ ] Pass / [ ] Remediate |
| SOUP inventory, `kcenon` lockfile, and CycloneDX SBOM | `spec/soup-inventory.md`, `kcenon.lock.json`, `sbom.cdx.json` | All runtime/vendored SOUP accounted for with 90d/72h lifecycle (`SECURITY.md`) | [ ] Pass / [ ] Remediate |
| Version-bound qualification kit & non-release profile refusal | `report.json`, `evidence/provenance.json`, `evidence/traceability.json` | Exact SHA-256 bindings and `non_release_refused: true` confirmed on target host | [ ] Pass / [ ] Remediate |
| Reconciliation CLI residual use-risk handoff (`G3b-9`) | `evidence/usability/handoff.json`, `usability/` | Manufacturer IEC 62366 mitigation duty documented (`formative_usability: "not measured"`) | [ ] Pass / [ ] Remediate |

Blocking Finding Log: _None recorded yet — external RA review (#71) not started. Any blocking finding must record ID, severity, affected artifact SHA-256, remediation commit, and external reviewer re-verification before G4 criterion 1 can pass._
