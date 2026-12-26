# G4 Gate v1 Release Regulatory Readiness Package and End-to-End Completion Traceability Table (Issues #27, #28, #71~#73, #32)

> **Language**: **English** | [한국어](g4-decision-package.ko.md)

As of 2026-12-18 (post-`M14` baseline, updating the 2026-12-07 `75098fd` package), this document compiles all evidence and external review forms required for the P5 regulatory tooling, M5 corpus, v1 release evidence package, and G4 gate passage judgment. Final v1 release approval will be signed by `kcenon` upon completion of external RA review (`#71`), penetration testing, and domain review (`#73`).

## 1. Safety Manual & Tool Qualification Kit (`#71`) and CVD, Patching & Support Procedures (`#72`)

- **Safety Manual and Tool Qualification Kit (`#71`)**:
  - Safety Manual: [docs/safety-manual.md](../safety-manual.md) (Class A/B applicability scope, TCB boundary, known limitations, residual use-risk handoff, product manufacturer responsibilities, and Section 6 external RA protocol)
  - Executable Tool Qualification Kit: `python3 -IB tools/qualification_kit.py` (`tests/prototype/test_qualification_kit.py`, batch verification of `#65`·`#106`·`#68`·`#66`·`#67`·`#27` against a sample Class B product, SHA-256 bindings to `docs/safety-manual.md` / `spec/soup-inventory.md` / `runtime/adapters/kcenon.lock.json`, and confirmation of non-release profile rejection)
  - Reconciliation CLI use specification, task inspection results, and residual use-risk handoff (`usability/reconciliation-cli-handoff.json`, bundled as `usability/handoff.json`) noting that representative-user formative evaluation has not been performed ("not measured")
- **CVD, Patching, Defect Notification & Support Period (`#72`, FD&C Act §524B alignment)**:
  - Public policy and intake channel: [SECURITY.md](../../SECURITY.md) (Target v1.x GA commitments once v1.0 GA staffing is active: 48-hour initial acknowledgment, emergency patches for critical/high issues, regular quarterly patches, minimum 3-year security support; current Pre-Alpha `develop` is best-effort only with bus factor = 1 and no binding SLA)
  - SOUP inventory and SBOM traceability (`#36`, `#67`): [spec/soup-inventory.md](../../spec/soup-inventory.md) records vendored, C99 system, and pinned `kcenon.lock.json` SOUP dependencies; SBOM (`sbom.cdx.json`) includes `support_status` and `eol_date` for every SOUP component (native `salus sbom --format cyclonedx`, `#67`)
  - Mock defect intake, affected-version identification, notification, and patched-release verification drill completed: `python3 -IB tools/cvd_drill.py` (`CVD-DRILL-2026-001`, contract test `tests/prototype/test_cvd_drill.py`)
- **Sealed Diagnostics Field Failure Drill (`#69`, G4 ⑤)**:
  - Simulated field-failure drill completed against the native `salus` CLI (`salus seal` / `salus unseal`) and retention TTL policy: `python3 -IB tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`, contract test `tests/prototype/test_cli_seal_diagnostics.py`), verifying consent gating, `ops`/`diag` channel `[E_PHI]` rejection, Monocypher AEAD sealing, tamper/wrong-key rejection, TTL expiration (`1..=90` days), and SHA-256 hash-chained audit logging

## 2. External Review Package and Sign-Off Form (`#73`, G4 ①·③·④)

- **Detailed Scope, Attack Surfaces & Responsibility Matrix**: [g4-security-medical-review.md](g4-security-medical-review.md) (`PT-01..PT-05` independent penetration test scope, `MED-01..MED-07` clinical domain responsibility matrix, and fail-closed readiness dossier via `python3 -IB tools/g4_review_dossier.py`)
- **Decision #23 Two-Tier LLM-Proxy Gate (Personal Project Milestone vs. Clinical Clearance)**: Adversarial LLM-proxy audits and remediations recorded in `review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json` (`independent_human_reviewers: 0`) satisfy `personal_milestone_ready: true` for personal-project tracking (`#71`, `#73`); all external human sign-off checkboxes below remain UNCHECKED (`clinical_regulatory_ready: false`, `v1_release_ready: false`, `#32` open).

| External Review Item | Submitted Artifacts (`evidence/`) | Pass Criterion (G4) | Verdict |
|---|---|---|---|
| External Regulatory Affairs (RA) review (G4 ①) | Safety Manual, Qualification Kit (`tools/qualification_kit.py`), `manifest.json`, `sbom.cdx.json` | 0 blocking findings on Class A/B SOUP or tool evidence | [ ] Pass / [ ] Remediate |
| External penetration test (G4 ③) | [g4-security-medical-review.md](g4-security-medical-review.md) §2 (`PT-01..PT-05`), `salus build --release` binaries, `tools/quarantine_cli.py`, `salus audit`/`seal` boundaries, HL7/FHIR/DICOM receivers (legacy Python `med.ops` model retired in `#516`/`#531`) | 0 unresolved critical/high vulnerabilities | [ ] Pass / [ ] Remediate |
| Domain reviewer approval (G4 ④) | [g4-security-medical-review.md](g4-security-medical-review.md) §3 (`MED-01..MED-07`), A01 interface engine & imaging gateway acceptance evidence, M5 volume corpus (`#28`) | Full approval of v1 clinical functionality | [ ] Pass / [ ] Remediate |

## 3. P1a ~ v1 End-to-End Completion Evidence Traceability Table (`#32`)

| Phase / Gate | Key Issues | Completion Evidence Docs / Implementation Locations | Status (as of 2026-12-17 `develop`) |
|---|---|---|---|
| P1a | `#16` (closed), `#100` (closed) | `docs/anomalies.md`, `docs/prereg/p1a-exit-evidence.md`, `linux-x86-64-g2.yml` (including `ANO-001` Linux Clang) | **Complete — P1a exit approved by `kcenon` (`2026-12-15`, `develop` @ `fbf59ad`)** |
| G1 | `#17` (closed), `#36` (closed), `#101` (closed) | `docs/prereg/g1-decision-package.md`, `spec/soup-inventory.md`, `tests/m1/test_track_m_reproducibility.py` | **Complete — G1 Continue approved by `kcenon` (`2026-12-17`, `develop` @ `ed3b86b`, Decision #21)** |
| P1b | `#18` (closed), `#37` (closed), `#38` (closed), `#39` (closed), `#103` (closed) | 3-engine supervisor, `dev::` boundary, P1b acceptance bundle, `Gy`/`Sv`/`HU` kind tags, `0.39.0` VSIX (`PR #450`, `darwin-arm64` & `linux-x64`) | **Complete — P1b exit approved by `kcenon` (`2026-12-17`, `develop` @ `8cb8c74`, Decision #22)** |
| P2·G2 | `#13` (closed), `#19` (closed), `#40`~`#43` | `review/g2-coverage/evidence/e6a359b-linux-x86-64/`, `tests/g2/test_g2_evidence_contract.py`, `g2-native-freeze.md` | **Complete — P2 exit & G2 Pass approved by `kcenon` (`2026-12-17`, `develop` @ `8cb8c74`, Decision #22; Linux x86-64 `16/16` · `24/24` · `398/398` · `ANO-004` closed)** |
| P3·G3 | `#12` (closed), `#21` (closed), `#57` (closed), `#105` (closed), `#20`, `#23`, `#30`, `#44`~`#56`, `#104` | `review/m2-equivalence/evidence/4b3ec05-linux-x86-64/`, `measure_ack.py`, `test_g3_product_fuzz.py`, `g3-security-dependency-review.md`, `p3-entry-freeze.md` | **Linux x86-64 CI 80/80 · 360/360 ACK · defensive fuzzing complete** (`#12`, `#21`, `#57` closed; fuzz re-sourced onto product libFuzzer targets in `#531`) · Hypothesis B recorded as not measured (retrospective boundary, `#105` closed) · awaiting usability approval |
| P3b·G3b | `#24` (closed), `#25` (closed), `#60` (closed), `#64` (closed), `#22`, `#26`, `#58`~`#63` | `review/m1-hu/evidence/5fd1439-linux-x86-64/`, `review/m4-gateway/`, `tools/g3b_reconcile_walkthrough.py`, `test_g3b_product_fuzz.py`, `g3b-security-review.md` | **Linux x86-64 HU 42/42 dual-path · M4 differential 8/8 · DICOM defensive fuzzing · G3b ⑨ task walkthrough complete (`G3B-WALKTHROUGH-2026-001`; formative evaluation not measured; fuzz re-sourced in `#531`)** (`#24`, `#25`, `#60`, `#64` closed) · awaiting external domain & usability approval |
| P5·G4 | `#72` (closed), `#71` (`review:llm-proxy-verified`), `#73` (`review:llm-proxy-verified`), `#27`, `#28`, `#32`, `#65`~`#70`, `#106` | `SECURITY.md`, `tools/cvd_drill.py`, `docs/safety-manual.md`, `tools/qualification_kit.py`, native `salus evidence`, `review/g4-llm-proxy/`, this document | **CVD drill (`#72` closed), Safety Manual, Qualification Kit & Decision #23 LLM-proxy audits (`#71`/`#73` personal milestones) complete** · external human clinical/regulatory sign-off (`#32`, `clinical_regulatory_ready: false`) remains pending |

## 4. `kcenon` G4 Final Checklist

- [ ] G4 ① Confirm 0 blocking items in external RA review (`docs/safety-manual.md`, `tools/qualification_kit.py`)
- [x] G4 ② Finalize CVD, patching, and defect-notification procedures and complete mock defect drill (`SECURITY.md`, `tools/cvd_drill.py`, `#72`)
- [ ] G4 ③ Confirm 0 critical/high findings in external penetration test (`#73`)
- [ ] G4 ④ Obtain full v1 approval from domain reviewer (`#73`)
- [x] G4 ⑤ Pass field failure drill for sealed diagnostics (`#69`, `tools/sealed_diag_drill.py`, `G4-SEALED-DRILL-2026-001`)
- [x] G4 ⑥ Confirm native `salus evidence` rejects non-release profiles (`tools/qualification_kit.py`)
- [ ] G4 ⑦ Complete long-term roadmap re-evaluation (Stage 9) and sign off on v1 release
