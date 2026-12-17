# Pre-P3 Entry Freeze Record: M3 MVP Hazard Controls and Hypothesis B Measurement Criteria (Issue #105)

> **Language**: **English** | [한국어](p3-entry-freeze.ko.md)

As of 2026-12-07 at commit `75098fd`, this document freezes the two items that must be locked prior to starting P3 implementation: (1) formal traceability criteria for the 6 M3 MVP hazard controls (`docs/prereg/m3-mvp-hazards.md`), and (2) the common baseline, allowed reuse scope, and accounting rules for Hypothesis B (Salus MVP vs. Rust M2 authoring-cost comparison, `docs/prereg/mvp-authoring-cost.md`). Actual P3 entry and initial measurement start sign-off will be recorded by `kcenon`.

## 1. Frozen List of 6 M3 MVP Hazard Controls (`HZ-M3-A01-01` ~ `06`)

| Hazard ID | Control ID | Frozen Product Acceptance Condition (Mandatory for P3 Impl & Tests) | `#[req]` / `#[verifies]` Link Target |
|---|---|---|---|
| `HZ-M3-A01-01` | `RC-M3-A01-01` | Reject cross-patient merge outside allowed assigning authority / identity boundary (AR, 0 remote PUTs); prohibit overwriting an existing competing Patient | `med.hl7` classifier + `med.fhir` conditional write + patient-matching config (`#53`) |
| `HZ-M3-A01-02` | `RC-M3-A01-02` | Idempotent receipt reuse for `(sending app, facility, control ID)`; reject conflicting payload for the same key; single Patient + separate audits on readmission of the same patient | `med.hl7` + persistent journal + `med.fhir` re-query (`#51`) |
| `HZ-M3-A01-03` | `RC-M3-A01-03` | Fix MSH-18 explicit charsets (`UNICODE UTF-8`, `KS X 1001`, `ASCII`) and interface default policy; block storage of corrupted or truncated bytes | `med.hl7` strict decoder (`#50`) |
| `HZ-M3-A01-04` | `RC-M3-A01-04` | Send correlated AA only after remote FHIR persistence confirmation and local receipt commit; reuse the identical frame on retransmission after ACK loss | `med.hl7` MLLP + `med.fhir` response-loss recovery (`#50`, `#51`) |
| `HZ-M3-A01-05` | `RC-M3-A01-05` | On audit write failure: withhold ACK, roll back transaction, preserve incomplete intent, and finalize once upon restart recovery | `med.audit` isolated channel & buffer (`#48`) + persistent journal |
| `HZ-M3-A01-06` | `RC-M3-A01-06` | Demo builds restricted to `MSH-11` T/D only, print startup banner, and remain unsigned (reject signing outside `release` profile `#42`) | `med.hl7` processing-ID check + `tools/release_sign.py` (`#42`) |

## 2. Frozen Common Baseline and Allowed Reuse Scope for Hypothesis B (Authoring-Cost Comparison)

| Frozen Item | Fixed Value (as of `75098fd`) |
|---|---|
| Common starting commit | `develop` `75098fd76e71bf8c1f93db835786c461fadc1ffa` (common baseline for Salus P3 and Rust M2) |
| Common loopback ACK ceiling | ≤ 250 ms per request (adopted 2026-11-24, measured on Linux x86-64 official target, `#12` / `ANO-003`) |
| Adoption criterion | Authoring effort `5 × Salus ≤ 6 × M2` (≤ 120%) **AND** review defects `Salus ≤ M2` (≤ 100%; if M2 has 0, Salus must have 0) |
| Allowed shared reusable assets | M1 conformance corpus & seeds (`review/m1-seeds.tsv`, SHA-256 `cb134d21...`), M1 independent oracles (`review/m1-units/`, `review/m1-hu/`), shared mock FHIR server for testing (`review/m2-equivalence/fhir_http.py`), common acceptance expected values (`review/m2-equivalence/examples/reference.json`) |
| Cost-included scope (symmetric on both sides) | Active working seconds on P3 product business code (`med.hl7`, `med.fhir`, `med.audit`, A01 service entry point) plus side-specific integration and review-defect fixes (including AI prompting & review; excluding unattended tool wait) |
| Cost-excluded (recorded separately) | Historical time/defects from diagnostic pilot and A01 technical rehearsals, A08/A40 (P3b scope), Salus-specific dual-execution/debugger/IDE work |

## 3. `kcenon` Freeze Approval Checklist (Before P3 Entry)

- [x] Verify common starting commit (`75098fd`) and Rust/Salus toolchain & lockfile versions
- [x] Approve product acceptance scope for the 6 M3 MVP hazard controls (`HZ-M3-A01-01`–`06` implemented and verified via P3/G3 CI, `review/m2-equivalence/evidence/4b3ec05-linux-x86-64/`)
- [ ] Approve opening the Hypothesis B raw log sheet (work intervals, code size, review findings, test iterations) — *(Not measured — retrospective boundary recorded on 2026-12-17; see §4 below)*

## 4. Retrospective Measurement Boundary Record (2026-12-17, Issue #105)

- **Boundary determination**: 31 of the 32 December 7 P1b–P3 issues closed before contemporaneous active-seconds work-interval logging for Hypothesis B (`docs/prereg/mvp-authoring-cost.md`) was opened. Because `mvp-authoring-cost.md` prohibits retroactive zero-filling or backdated reconstruction after implementation totals are known, the Hypothesis B authoring-cost comparison against `75098fd` is formally recorded as **Not Measured (Inconclusive — Retrospective Boundary)**.
- **Preserved technical evidence**: All 6 frozen M3 MVP hazard controls (`HZ-M3-A01-01` through `06`) and P3/G3 Linux x86-64 equivalence evidence (`PR #165`–`#173`, `review/m2-equivalence/evidence/4b3ec05-linux-x86-64/`) remain intact and verified.
- **Follow-up & closure**: Any future Hypothesis B authoring-cost evaluation requires opening a fresh preregistered comparison baseline under `docs/prereg/mvp-authoring-cost.md`. Issue `#105` is closed on 2026-12-17 with this retrospective boundary record.
