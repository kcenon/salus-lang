# G4 Independent Security Penetration Test Scope & Medical Domain Review Matrix (Issue #73)

> **Language**: **English** | [한국어](g4-security-medical-review.ko.md)

## 1. Frozen Evaluation Baseline & Dependency on `#71`

- **Issue & Gate Scope**: Track L / Gate **G4 criteria 3 and 4** (`#73`, building upon **G4 criterion 1** `#71` and release evidence `#27`, closing upstream prerequisites `#32` v1 release tracking).
- **Pre-Submission Baseline**: `develop` following `#71` (`tools/qualification_kit.py` version-bound Class A/B qualification package, `docs/safety-manual.md` Section 6, `spec/soup-inventory.md`, and `main`-pinned `runtime/adapters/kcenon.lock.json`) and `M14` (`examples/hospital_gateway/`).
- **External Assessments**: **Pending** (`external_ra_review: pending`, `external_pentest: pending`, `medical_domain_review: pending`). Prototype verification drills pass, and under **Decision #23** ([08-roadmap.md](../08-roadmap.md#815-decision-log)) the solo-project LLM-proxy audit records (`review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json`, `independent_human_reviewers: 0`) establish `personal_milestone_ready: true` only; Salus must **not** be represented as clinically approved or pentest-cleared until independent human reviewers record their signed determinations below (`clinical_regulatory_ready: false`, `v1_release_ready: false`).
- **Cross-References**: [G4 Decision Package](g4-decision-package.md) · [Safety Manual](../safety-manual.md) · [SOUP Inventory](../../spec/soup-inventory.md) · [SECURITY.md](../../SECURITY.md)

---

## 2. Independent Penetration Test Scope & Attack Surface Specification (G4 criterion 3, `#73`)

The independent security assessment evaluates the compiled release toolchain, operator interfaces, clinical protocol boundaries, encrypted diagnostics, and supply-chain verification on `x86_64-unknown-linux-gnu`.

### 2.1 In-Scope Attack Surfaces

| ID | Attack Surface | Target Components & Entry Points | Security Properties Under Test | Reference Evidence |
|---|---|---|---|---|
| `PT-01` | Release Binaries & Provenance | `salus build --release` executables (`standalone` C99 & `--backend kcenon`), `salus verify-binary`, `salus provenance` | Non-release profile refusal (`E_EVIDENCE_PROFILE`), stack/hardening flags, stripped debug telemetry, byte-identical host rebuild verification, GitHub OIDC/Sigstore attestation & SHA-256 provenance binding | [qualification_kit.py](../../tools/qualification_kit.py) |
| `PT-02` | Operator Boundary & Quarantine Tools | `tools/quarantine_cli.py`, `salus audit`/`seal`, gateway quarantine/rollback rules, audit-outage hold (`CL-28`) (legacy Python `med.ops` model retired in `#516`/`#531`: [model-sim-retirement.md](../verification/model-sim-retirement.md)) | Forged role rejection (`E_OPS_FORGED`), expired/missing token denial (`E_OPS_EXPIRED`, `E_OPS_AUTH`), monotonic version rollback prevention (`E_MATCH_*`), hold-on-audit-outage fail-closed gate | [g3-security-dependency-review.md](g3-security-dependency-review.md) · [g3b-security-review.md](g3b-security-review.md) |
| `PT-03` | Clinical Network Receivers & Parsers | HL7 v2 / MLLP (`examples/mllp_bridge/`), FHIR R4 HTTPS/mTLS gateway (`examples/hospital_gateway/`, `stdlib/salus/tls_http_shim.c`), DICOM UL / DIMSE / Part 10 de-id / StgCmt (`examples/dicom/`, `examples/dicom_deid/`, `examples/dicom_stgcmt/`) | MLLP framing smuggling/oversize drain, untrusted mTLS CA rejection, TLS < 1.2 refusal, recursive `modifierExtension` rejection, PS3.15 allow-list de-id & burned-in PHI guard, path-traversal / UID collision rejection | [hospital_gateway](../../examples/hospital_gateway/README.md) · [g3b-security-review.md](g3b-security-review.md) |
| `PT-04` | Sealed Diagnostics & PHI Boundaries | `salus seal` / `salus unseal` (Monocypher XChaCha20-Poly1305 AEAD), consent gating (`--consent`), TTL (`1..=90d`), `[E_PHI]` log/ops isolation, hash-chained audit logs | Consent-free capture denial, `[E_PHI]` leak rejection on `ops`/`diag` channels, AEAD tamper/wrong-key rejection, TTL expiration cutoff, SHA-256 chain tamper quarantine | `tools/sealed_diag_drill.py` · `tests/prototype/test_cli_seal_diagnostics.py` |
| `PT-05` | Supply Chain & Package Integrity | `salus pkg` (`salus.lock` tree digest), loader symlink rejection, CycloneDX 1.5 SBOM (`salus sbom`), `runtime/adapters/kcenon.lock.json` | Tree-digest tamper rejection, symlink escape refusal in package/module loading, pinned SOUP hash & EOL metadata trace | [soup-inventory.md](../../spec/soup-inventory.md) · [kcenon.lock.json](../../runtime/adapters/kcenon.lock.json) |

### 2.2 Explicit Out-of-Scope Boundaries

Consistent with `#71` ([Safety Manual](../safety-manual.md) Section 1), the v1 G4 penetration test excludes: IEC 62304 Class C / allocation-free embedded firmware (`#84`, `#86`), `wasm32` web viewers (`#81`), 3D GPU/WebGPU rendering (`#80`), native GUI frameworks (`#79` not planned), and unverified third-party hospital middleware outside `spec/soup-inventory.md`.

### 2.3 Blocking Threshold & Remediation Re-Verification Protocol

- **Blocking Failure Criterion**: Any **unresolved Critical or High** finding (CVSS v3.1 base score `>= 7.0`, or any severity enabling silent PHI exfiltration, unauthorized operator action, safety-class profile bypass, or silent clinical data corruption) blocks G4 criterion 3 (`#73`).
- **Remediation & Re-Verification Workflow**: Every Critical/High finding requires (1) root-cause fix merged via reviewed PR on `develop`, (2) regression test + sanitizer/fuzz coverage in `tools/verify.py`, (3) refreshed `tools/g4_review_dossier.py` snapshot on the remediated revision, and (4) explicit external assessor re-verification recorded below.

### 2.4 Independent Penetration Test Findings & Re-Verification Ledger (`G4 criterion 3`)

- **Assessed Release Tag / Commit**: `Pending independent assessment`
- **External Assessor / Organization**: `Pending assignment`
- **Overall Penetration Test Determination**: `[ ] Pass (0 unresolved Critical/High) / [ ] Remediate`

| Finding ID | Surface (`PT-01..05`) | Severity (CVSS v3.1) | Affected Artifact / SHA-256 | Remediation PR & Regression Test | Assessor Re-Verification |
|---|---|---|---|---|---|
| `_None recorded yet_` | — | — | — | — | `[ ] Verified / [ ] Open` |

---

## 3. Per-Feature Medical Domain Review Responsibility Matrix (G4 criterion 4, G3 criterion 4, G3b criterion 1)

Every v1 clinical capability requires documented review by the designated clinical/domain specialist using synthetic test artifacts and formal residual-risk records before clinical sign-off.

| Feature ID | Clinical Capability & Claims | Designated Reviewer Role | Verification Evidence & Reproduction Scope | Residual Risk / Boundary Review Focus | Domain Determination |
|---|---|---|---|---|---|
| `MED-01` | UCUM Dose, Unit Arithmetic & Nominal Ranges (`CL-03`, `CL-12`, semantic `Gy`/`Sv`/`Bq`/`Hz`/`HU`) | Clinical Pharmacist / Patient Safety Officer | `398/398` unit oracle parity (`AST`/`MIR`/`Native`); `tests/prototype/test_semantic_units.py` | Explicit unit conversions, forbidden ambiguous aliases (`cc`), checked overflow & finiteness on quantities | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-02` | `Phi<T>` Taint Propagation & Channel Separation (`CL-04`, `CL-10`, `[E_PHI]`) | Healthcare Privacy & Information Security Officer | `tests/prototype/test_phi_generic.py`, `salus seal` `[E_PHI]` drill | Compile-time `Phi<T>` reveal auditing, separation of operational/metric telemetry from PHI audit logs | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-03` | HL7 v2 / MLLP A01 Admission, Original/Enhanced ACK & Latency (`#12`, `#21`, `#50`) | Health Informatics / HL7 Integration Specialist | `80/80` A01 trials & `360/360` ACKs `<= 250 ms`; `examples/mllp_bridge/` framing/smuggling E2E | Rejection of malformed/truncated frames (`MSA\|AE`), patient-matching rollback rules, idempotent journal commits | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-04` | FHIR R4 Client, `modifierExtension` Rejection & `hospital_gateway` (`#51`, `M14`) | Clinical Interoperability / FHIR Architect | `tests/prototype/test_stdlib_medical_modules.py`, `tests/m2/test_restart.py`, `examples/hospital_gateway/` mTLS/WAL E2E | Mandatory recursive refusal of unknown `modifierExtension`, lost-response GET recovery, mTLS CA validation | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-05` | DICOM C-ECHO/C-STORE SCP, Quarantine Reconciliation CLI & IEC 62366 Handoff (`#24`, `#26`, `#59`) | Clinical Engineering & IEC 62366 Usability Lead | `G3B-WALKTHROUGH-2026-001`, DCMTK `3.6.9` & `pynetdicom` interop, `docs/prereg/g3b-decision-package.md` | Residual use-error transfer (`formative_usability: "not measured"` in `usability/handoff.json`), `0o600` atomic store, audit-outage hold | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-06` | Classic CT HU Dual-Path Conversion & M5 Volume Corpus (`#25`, `#28`) | Board-Certified Radiologist / Medical Physicist | `42/42` Linux x86-64 dual-path HU oracle (`review/m1-hu/`), `tests/prototype/test_m5_and_evidence.py` | Rejection of invalid slope/intercept/pixel encodings without partial HU output; synthetic M5 geometric boundaries | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |
| `MED-07` | Class A/B Safety Profiles, Sealed Diagnostics & CVD/SOUP Lifecycle (`#65`, `#69`, `#72`) | Regulatory Affairs & Clinical Risk Manager | `tools/qualification_kit.py`, `tools/cvd_drill.py` (`CVD-DRILL-2026-001`), `tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`) | Manufacturer responsibility split (`docs/safety-manual.md`), consent/TTL `1..=90d` enforcement, 90d/72h SOUP cadence | `[ ] Approved / [ ] Approved with Conditions / [ ] Remediate` |

---

## 4. Automated Pre-Submission Dossier (`tools/g4_review_dossier.py`)

Run the unified pre-submission dossier generator against the compiled prototype toolchain to bind `#71` and `#73` prerequisites into one verifiable, fail-closed JSON record:

```sh
make -C compiler/prototype all
python3 -IB tools/g4_review_dossier.py
python3 -IB tests/prototype/test_g4_review_dossier.py -v
```

- When all local drills, lockfile provenance checks (`kcenon.lock.json` on `main`), and governance checksums pass, `technical_prerequisites_status` reports `"pass"`.
- Under **Decision #23**, validating the three LLM-proxy review records (`review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json`, `independent_human_reviewers: 0`) alongside passing prerequisites sets `personal_milestone_ready` to `true` only.
- `clinical_regulatory_ready` and `v1_release_ready` **fail-closed evaluate to `false`** until all three independent human external gates (`external_ra_review`, `external_pentest`, and `medical_domain_review` across all 7 clinical domains `MED-01..MED-07`) record explicit non-blocking external approvals.
