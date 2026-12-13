# Architecture Decision Records

> **Language**: **English** | [한국어](README.ko.md)

On 2026-11-24, when P0 recording began, previously made decisions and their basis revisions were migrated here. The date in each entry reflects the original time of the decision. The rationale at the time of selection is in 09, while the current scope of application is in 08 and the revisions linked from this table. When a decision changes, the new applicable revision and reason are linked under the same ID while preserving the rationale of the prior decision. [Development Log](../08-roadmap.md#개발-기록p0부터) · [Decision Records](../prereg/g0-review.md) · [Grammar Clauses and Tests](../../spec/grammar-conformance.md) · [Anomaly List](../anomalies.md)

## Ten Decisions from the Initial Design Review

Based on the 2026-11-17 review and the initial preserved Git revision `0a49604`. Where current content has changed, the applicable basis is linked alongside. [Original Findings and Alternatives](../09-conservative-review.md#90-결론)

| ID | Decision and Rationale | Current Application |
| --- | --- | --- |
| ADR-001 | Scoped release observation restrictions to the removal of toolchain-provided facilities. Blocking external observation cannot be guaranteed; anti-attach and self-verification are selected per product based on risk. | [Release Boundary](../04-dual-execution.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위) |
| ADR-002 | Split operational records into audit, security events, and diagnostic/operational logs, with offset-based crash signatures and optional sealed diagnostics. Chosen to address both per-channel purpose and field reproduction. | [Field Response](../04-dual-execution.md#453-그래도-현장-문제는-풀어야-한다) |
| ADR-003 | Poll borrowed child tasks on the same thread as the parent, and restrict cross-thread transfers to owned values. Avoids moving borrowed frames or using borrows after cancellation. | [Tasks and Cancellation](../02-syntax.md#210-비동기와-구조적-동시성) |
| ADR-004 | Separated optional operations from error propagation and made discarded `Result` values a static error. Defined initial unit conversion as `x × c` and restricted integer `as` casts to the multiplicative direction. Separate rounding for multiplication and addition in affine conversions with differing origins is a follow-up decision. | [Numeric Rules](../02-syntax.md#23-바인딩과-기본-타입) · [Errors and Optionals](../02-syntax.md#28-오류와-옵셔널) |
| ADR-005 | Applied range checks and abnormal-value tests to NaN and similar values. Clamping to a maximum can cause invalid input to be mistaken for a safe value. Traceability tools verify test links, while review verifies the adequacy of assertions. | [Range Types](../03-safety.md#36-범위-타입과-코드-체계-타입) · [Traceability](../07-regulatory.md#73-추적성) |
| ADR-006 | Permitted an approved HAL and trusted-base boundary in the long-term Class C design. Import-direction restrictions and runtime isolation are verified separately. | [Profiles and Long-Term Scope](../07-regulatory.md#72-안전-등급-프로파일) |
| ADR-007 | Quarantined order-mismatched images and compared patient identifier assigning authorities. The persistent order ledger handles ORC-1, and FHIR writes are placed in an outbox. Validation of patient/order revisions is a follow-up design to reduce source loss and erroneous patient registration. | [Gateway Work Transitions](../../spec/gateway-transitions.md) |
| ADR-008 | Interpreted DICOM stored values/units/rows-columns, FHIR modifierExtension, character sets, and de-identification context individually. Medical meaning cannot be assumed from a single default or type name. | [FHIR](../05-network-hl7.md#53-fhir) · [DICOM](../06-pacs-3d.md#61-dicom-데이터-모델) |
| ADR-009 | Separated standard editions and legal applicability, Salus coding rules, and product-organization submission judgments. | [Standards and Responsibilities](../07-regulatory.md#71-관련-규격과-salus의-접점) · [G0 Public Basis](../prereg/g0-standards.md) |
| ADR-010 | Accumulated language-independent assets early and established a single A01 MVP with stop rules. Deferred 3D, precision mode, Class C, and C++ header interoperability. | [Phases and Gates](../08-roadmap.md#83-두-트랙-단계-관문) · [Investment Decision](../prereg/g1-investment.md) |
| ADR-011 | Introduced a deterministic UI model (Display List) and Zero-SOUP linear-resource (`term::*`) TUI architecture ahead of long-term GUI infrastructure. The model layer is verified across three engines (`salus verify`), and terminal control is isolated in `live_io`. | [TUI Architecture and API Specification](../tui-architecture.md) · [GUI Boundary](../08-roadmap.md#814-gui-지원-계획) |

## Index of Project Decisions

Preserves the exact numbering listed in [08 §8.15 Decision Log](../08-roadmap.md#815-결정-기록). This table does not redefine applicability conditions or actual verification timing.

| Original Number | Decision | Basis Revision or Applicable Document |
| --- | --- | --- |
| 1 | Tracks L & M and gates G0–G4/G3b | 2026-11-17 plan · [Phases and Gates](../08-roadmap.md#83-두-트랙-단계-관문) |
| 2 | Rust reference M2/M4 and G1 comparison setup | 2026-11-24 G0 confirmation `c5a1185` · [M2 Equivalence](../prereg/m2-a01-equivalence.md) |
| 3 | Deferred 3D rendering to long-term scope | 2026-11-17 decision · [Long-Term Scope](../08-roadmap.md#813-장기-로드맵) |
| 4 | v1 targets Linux x86-64 only | G0 `c5a1185` · [v1 Scope](../08-roadmap.md#812-v1의-범위) |
| 5 | Uncapped P0/P1a/Track M; separate budget from P1b onward | `3af9f8e` · [Investment and Deferral](../prereg/g1-investment.md) |
| 6 | G1 Hypothesis A control, analysis, and sample registration method | `024c0de`, G0 `c5a1185` · [Preregistration](../prereg/g1-hypothesis-a.md) · Participant experiments made optional on 2026-12-06 by #19 |
| 7 | Solo development, verification, and judgment with separate Sol review | `f1b086e`, one-time G0 delegation `c5a1185` · [Roles](../08-roadmap.md#811-역할-개발-기록-원문-확인) |
| 8 | Observation-blocking layers 4 and 5 are per-product choices | [Release Boundary](../04-dual-execution.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위) |
| 9 | Local Git, apply after identifying reviewed revision, commit signing optional | Initial commit `0a49604`, G0 `c5a1185` · [Version Control](../08-roadmap.md#개발-기록p0부터) |
| 10 | Product UI is external; GUI foundation is long-term | G0 `c5a1185` · [GUI Boundary](../08-roadmap.md#814-gui-지원-계획) |
| 11 | Imaging gateway gate after P3b | [G3b ①–⑪](../08-roadmap.md#833-관문) |
| 12 | Reconciliation CLI is a product component; designated PHI export | G0 `c5a1185` · [Reconciliation CLI Formative Evaluation](../prereg/g3b-med-ops-formative.md) · Representative-user formative evaluation removed from gate conditions on 2026-12-06 by #19 |
| 13 | Patient/order revisions and boundary of lab unit correction/uncertainty | [External Review Round 2](../09-conservative-review.md#914-외부-검토-2차-반영2026-11-17) · [Transition Table](../../spec/gateway-transitions.md) |
| 14 | Sender-observed MLLP loopback ACK 250 ms | `bce65f1` · [Instrumentation and Current Observation Limits](../prereg/m2-a01-equivalence.md#루프백-기술-리허설과-채택-기준) |
| 15 | G2 `f64` unit oracle (398 cases) and sub-composition | `9dd771a` · [Numeric and Static-Rejection Composition](../prereg/m1-unit-oracle.md#g2-최소-사례와-채택-기준) |
| 16 | G0 automatic delegated judgment and P0 kickoff | `c5a1185` · [Judgment and Remaining Steps](../prereg/g0-review.md) |
| 19 | Removed participant and representative-user observations from gate conditions and stop criteria. Rationale: as a solo project, obtaining external observations is difficult | 2026-12-06 owner decision · [Decision Log](../08-roadmap.md#815-결정-기록) · [G1 Judgment](../prereg/g1-investment.md) · [G3b ⑨](../prereg/g3b-med-ops-formative.md) |
