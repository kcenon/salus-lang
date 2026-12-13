# Salus Safety Manual (Pre-Qualification Draft, Target: IEC 62304 Class A/B)

> **Language**: **English** | [한국어](safety-manual.ko.md)

> **Status**: Salus is currently a pre-qualification prototype toolchain. It has **not** completed formal IEC 62304 / ISO 13485 tool qualification, and no claim of regulatory compliance is made (see `docs/guide/faq.md`). This document defines the **intended** target scope, trusted computing base, known limitations, and product-manufacturer responsibilities for organizations evaluating or qualifying Salus.

## 1. Target Scope and Safety Classes

- **Target Scope (Pre-Qualification)**: Intended to support development of IEC 62304 Class A and Class B medical software on `x86_64-unknown-linux-gnu` once independently validated and qualified by the product manufacturer.
- **Out of Scope**: IEC 62304 Class C / hard real-time / allocation-free embedded targets (`#84`, `#86`), wasm32 web viewers (`#81`), 3D rendering (`#80`), and GUI frameworks (`#79`).

## 2. Trusted Computing Base (TCB) and Profile Enforcement

- **TCB boundary**: The Salus compiler front-end/type-checker/MIR-to-LLVM backend (`compiler/prototype/`), the native runtime library (`libsalus_rt.a`), and declared SOUP components tracked in `sbom.cdx.json`.
- **Static profile rules (`#![safety_class(A|B)]`, `#65`)**:
  - Higher-class modules (Class B) cannot import lower-class modules (Class A) (`E_PROFILE`, `CL-13`).
  - Class B forbids `.unwrap()`, `.expect()`, and explicit `panic(...)`.
- **`unsafe` audit (`#106`)**: Every `unsafe { ... }` block must carry a non-empty `#[safety("...")]` justification audited in `unsafe-audit.json` (`CL-42`).

## 3. Known Limitations and Residual Usability Risks

- **Formative usability evaluation**: Per the 2026-12-06 roadmap decision (`docs/08-roadmap.md` 8.15 #19), representative-user formative evaluation of the quarantine reconciliation CLI is recorded as "not measured". Product manufacturers deploying the reconciliation CLI MUST review and mitigate residual use-error risks documented in `usability/handoff.json` within their own IEC 62366 usability engineering file.
- **External SOUP**: TLS (`OpenSSL`), SQLite (`libsqlite3`), AEAD/hashing (`monocypher`), optional `kcenon` C++ runtime libraries, and host OS libraries are tracked as SOUP in `sbom.cdx.json` with 90-day review cadence and 72-hour advisory SLA (`SECURITY.md`).

## 4. Tool Qualification Kit Execution (`#71`, `#27`)

Product teams qualifying a specific Salus compiler release MUST execute the Tool Qualification Kit against their exact compiler binary and archive the resulting report and release evidence package:

```sh
python3 -IB tools/qualification_kit.py
python3 -IB tests/prototype/test_qualification_kit.py -v
```

The kit verifies Class B profile enforcement, `unsafe` inventory auditing, requirement-to-MIR coverage traceability, CycloneDX SBOM generation, reproducible build provenance, and release-only evidence packaging (`salus_evidence.py`, refusing non-release profiles).

## 5. Product-Manufacturer Responsibilities

1. Pin the Salus compiler binary SHA-256 and target runtime in `provenance.json`.
2. Execute the qualification kit on the target build environment and retain the output with the product's release evidence package (`evidence-manifest.json`).
3. Verify patched releases and security advisories per [SECURITY.md](../SECURITY.md).
4. Complete external Regulatory Affairs (RA) review, penetration testing, and clinical domain approval prior to clinical deployment (`docs/prereg/g4-decision-package.md`).
