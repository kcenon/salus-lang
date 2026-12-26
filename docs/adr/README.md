# Architecture Decision Records

> **Language**: **English** | [한국어](README.ko.md)

On 2026-11-24, when P0 recording began, previously made decisions and their basis revisions were migrated here. The date in each entry reflects the original time of the decision. The rationale at the time of selection is in 09, while the current scope of application is in 08 and the revisions linked from this table. When a decision changes, the new applicable revision and reason are linked under the same ID while preserving the rationale of the prior decision. [Development Log](../08-roadmap.md#development-records-from-p0) · [Decision Records](../prereg/g0-review.md) · [Grammar Clauses and Tests](../../spec/grammar-conformance.md) · [Anomaly List](../anomalies.md)

## Ten Decisions from the Initial Design Review

Based on the 2026-11-17 review and the initial preserved Git revision `0a49604`. Where current content has changed, the applicable basis is linked alongside. [Original Findings and Alternatives](../09-conservative-review.md#90-conclusion)

| ID | Decision and Rationale | Current Application |
| --- | --- | --- |
| ADR-001 | Scoped release observation restrictions to the removal of toolchain-provided facilities. Blocking external observation cannot be guaranteed; anti-attach and self-verification are selected per product based on risk. | [Release Boundary](../04-dual-execution.md#452-blocking-observation-in-release-binaries-five-layers-and-their-status) |
| ADR-002 | Split operational records into audit, security events, and diagnostic/operational logs, with offset-based crash signatures and optional sealed diagnostics. Chosen to address both per-channel purpose and field reproduction. | [Field Response](../04-dual-execution.md#453-solving-field-issues-anyway) |
| ADR-003 | Poll borrowed child tasks on the same thread as the parent, and restrict cross-thread transfers to owned values. Avoids moving borrowed frames or using borrows after cancellation. | [Tasks and Cancellation](../02-syntax.md#210-async-and-structured-concurrency) |
| ADR-004 | Separated optional operations from error propagation and made discarded `Result` values a static error. Defined initial unit conversion as `x × c` and restricted integer `as` casts to the multiplicative direction. Separate rounding for multiplication and addition in affine conversions with differing origins is a follow-up decision. | [Numeric Rules](../02-syntax.md#23-bindings-and-primitive-types) · [Errors and Optionals](../02-syntax.md#28-errors-and-optionals) |
| ADR-005 | Applied range checks and abnormal-value tests to NaN and similar values. Clamping to a maximum can cause invalid input to be mistaken for a safe value. Traceability tools verify test links, while review verifies the adequacy of assertions. | [Range Types](../03-safety.md#36-range-types-and-code-system-types) · [Traceability](../07-regulatory.md#73-traceability) |
| ADR-006 | Permitted an approved HAL and trusted-base boundary in the long-term Class C design. Import-direction restrictions and runtime isolation are verified separately. | [Profiles and Long-Term Scope](../07-regulatory.md#72-safety-class-profiles) |
| ADR-007 | Quarantined order-mismatched images and compared patient identifier assigning authorities. The persistent order ledger handles ORC-1, and FHIR writes are placed in an outbox. Validation of patient/order revisions is a follow-up design to reduce source loss and erroneous patient registration. | [Gateway Work Transitions](../../spec/gateway-transitions.md) |
| ADR-008 | Interpreted DICOM stored values/units/rows-columns, FHIR modifierExtension, character sets, and de-identification context individually. Medical meaning cannot be assumed from a single default or type name. | [FHIR](../05-network-hl7.md#53-fhir) · [DICOM](../06-pacs-3d.md#61-dicom-data-model) |
| ADR-009 | Separated standard editions and legal applicability, Salus coding rules, and product-organization submission judgments. | [Standards and Responsibilities](../07-regulatory.md#71-applicable-standards-and-salus-touchpoints) · [G0 Public Basis](../prereg/g0-standards.md) |
| ADR-010 | Accumulated language-independent assets early and established a single A01 MVP with stop rules. Deferred 3D, precision mode, Class C, and C++ header interoperability. | [Phases and Gates](../08-roadmap.md#83-dual-tracks-phases-and-gates) · [Investment Decision](../prereg/g1-investment.md) |
| ADR-011 | Introduced a deterministic UI model (Display List) and Zero-SOUP linear-resource (`term::*`) TUI architecture ahead of long-term GUI infrastructure. The model layer is verified across three engines (`salus verify`), and terminal control is isolated in `live_io`. | [TUI Architecture and API Specification](../tui-architecture.md) · [GUI Boundary](../08-roadmap.md#814-gui-support-plan) |
| ADR-012 | Adopted the Safety-First Medical Systems Language scope (Option A) with first-class C-ABI core embeddability: unboxed LLVM value aggregates, `#[repr(C)]` FFI, iterative drops, intrusive `Arc<T>`, `-O3` release builds (ThinLTO deferred), and bounded `#488`–`#490` milestones under `bus factor = 1`. | [ADR-012](adr-012-systems-vs-domain-core.md) · [Conservative Status](../guide/status.md) |
| ADR-013 | Codified the POSIX-only v0.x/v1 platform boundary (`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`), added fail-closed CMake/C++/CLI `--target` guards for unsupported Windows hosts/triples (`#89` deferral), and documented the per-platform CI scope across Linux x86-64, macOS arm64, and Linux arm64. | [ADR-013](adr-013-posix-v1-platform-policy.md) · [Safety Manual](../safety-manual.md) |
| ADR-014 | Organized `compiler/prototype/` into six architectural layers (`frontend`, `typeck`, `mir`, `codegen`, `runtime`, `cli`), split CMake compilation into layered `OBJECT` libraries, and standardized `GNUInstallDirs` `install()` and `CPack` packaging. | [ADR-014](adr-014-compiler-layered-modularization.md) · [Issue #525](https://github.com/kcenon/salus-lang/issues/525) |
| ADR-015 | Extracted neutral `salus::rt::GenSlotTable` into `runtime/abi/salus_rt_handle_table.hpp`, added process-exit teardown for pool/executor/DICOM SCP registries, and repositioned `salus.pool` around RAII `WorkerPool`. | [ADR-015](adr-015-runtime-lifecycle-and-pool-boundary.md) · [Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| ADR-016 | Standardized async coroutine execution on `CoroTasks` + `Scheduler` + `IoReactor` and CPU pools on `salus_rt_pool_*`, retiring the unwired `salus_rt_exec_*` ABI header and shim (9 to 8 C ABI headers). | [ADR-016](adr-016-async-executor-and-coro-runtime.md) · [Runtime ABI](../runtime/kcenon-runtime-abi.md) |
| ADR-017 | Audited all AST interpreter (`engine_interpreter.cpp`, 4,016 LOC) call sites and `salus repl` migration effort (~600-900 LOC `MirReplSession` + ~400-600 LOC CLI/test cutover), recommending gated consolidation onto MIR VM with mandatory `mir::verify` (`CL-02`) and `CL-62` updates before AST retirement (`Proposed`, zero code deleted). | [ADR-017](adr-017-execution-engine-consolidation.md) · [04 §4.2](../04-dual-execution.md#42-why-split-at-mir) |

## Index of Project Decisions

Preserves the exact numbering listed in [08 §8.15 Decision Log](../08-roadmap.md#815-decision-log). This table does not redefine applicability conditions or actual verification timing.

| Original Number | Decision | Basis Revision or Applicable Document |
| --- | --- | --- |
| 1 | Tracks L & M and gates G0–G4/G3b | 2026-11-17 plan · [Phases and Gates](../08-roadmap.md#83-dual-tracks-phases-and-gates) |
| 2 | Rust reference M2/M4 and G1 comparison setup | 2026-11-24 G0 confirmation `c5a1185` · [M2 Equivalence](../prereg/m2-a01-equivalence.md) |
| 3 | Deferred 3D rendering to long-term scope | 2026-11-17 decision · [Long-Term Scope](../08-roadmap.md#813-long-term-roadmap) |
| 4 | v1 targets Linux x86-64 only | G0 `c5a1185` · [v1 Scope](../08-roadmap.md#812-scope-of-v1) |
| 5 | Uncapped P0/P1a/Track M; separate budget from P1b onward | `3af9f8e` · [Investment and Deferral](../prereg/g1-investment.md) |
| 6 | G1 Hypothesis A control, analysis, and sample registration method | `024c0de`, G0 `c5a1185` · [Preregistration](../prereg/g1-hypothesis-a.md) · Participant experiments made optional on 2026-12-06 by #19 |
| 7 | Solo development, verification, and judgment with separate Sol review | `f1b086e`, one-time G0 delegation `c5a1185` · [Roles](../08-roadmap.md#811-roles-development-records-and-primary-source-verification) |
| 8 | Observation-blocking layers 4 and 5 are per-product choices | [Release Boundary](../04-dual-execution.md#452-blocking-observation-in-release-binaries-five-layers-and-their-status) |
| 9 | Local Git, apply after identifying reviewed revision, commit signing optional | Initial commit `0a49604`, G0 `c5a1185` · [Version Control](../08-roadmap.md#development-records-from-p0) |
| 10 | Product UI is external; GUI foundation is long-term | G0 `c5a1185` · [GUI Boundary](../08-roadmap.md#814-gui-support-plan) |
| 11 | Imaging gateway gate after P3b | [G3b ①–⑪](../08-roadmap.md#833-gates) |
| 12 | Reconciliation CLI is a product component; designated PHI export | G0 `c5a1185` · [Reconciliation CLI Formative Evaluation](../prereg/g3b-med-ops-formative.md) · Representative-user formative evaluation removed from gate conditions on 2026-12-06 by #19 |
| 13 | Patient/order revisions and boundary of lab unit correction/uncertainty | [External Review Round 2](../09-conservative-review.md#914-external-review-round-2-incorporation-2026-11-17) · [Transition Table](../../spec/gateway-transitions.md) |
| 14 | Sender-observed MLLP loopback ACK 250 ms | `bce65f1` · [Instrumentation and Current Observation Limits](../prereg/m2-a01-equivalence.md#loopback-technical-rehearsal-and-adopted-criterion) |
| 15 | G2 `f64` unit oracle (398 cases) and sub-composition | `9dd771a` · [Numeric and Static-Rejection Composition](../prereg/m1-unit-oracle.md#g2-minimum-cases-and-adoption-criteria) |
| 16 | G0 automatic delegated judgment and P0 kickoff | `c5a1185` · [Judgment and Remaining Steps](../prereg/g0-review.md) |
| 17 | P0 completion (design EBNF freeze and pass-1 hazard review) | [Adjudication and Repro](../prereg/p0-completion.md) |
| 18 | P1a entry (prior model, UCUM cross-check, minimal UI baseline) | [Adjudication and Repro](../prereg/p1a-entry.md) |
| 19 | Removed participant and representative-user observations from gate conditions and stop criteria. Rationale: as a solo project, obtaining external observations is difficult | 2026-12-06 owner decision · [Decision Log](../08-roadmap.md#815-decision-log) · [G1 Judgment](../prereg/g1-investment.md) · [G3b ⑨](../prereg/g3b-med-ops-formative.md) |
| 20 | P1a exit approval | 2026-12-15 owner approval (`develop` @ `fbf59ad`) · [Exit Evidence and Sign-Off](../prereg/p1a-exit-evidence.md) |
| 21 | G1 continue and #36 procedure approval | 2026-12-17 owner approval (`develop` @ `ed3b86b`) · [G1 Decision Package](../prereg/g1-decision-package.md) · [P3 Entry Freeze](../prereg/p3-entry-freeze.md) |
| 22 | P1b/P2 exit and G2 semantic equivalence pass | 2026-12-17 owner approval (`develop` @ `8cb8c74`) · [P1b Checklist](../prereg/p1b-tooling-checklist.md) · [G2 Native Freeze](../prereg/g2-native-freeze.md) |
| 23 | Two-tier solo-project LLM-proxy gate (`#71`, `#73`) | 2026-12-18 owner decision · [Decision Log](../08-roadmap.md#815-decision-log) · [G4 Decision Package](../prereg/g4-decision-package.md) |
| 24 | Conservative re-evaluation baseline & remediation roadmap (`#479`, `#480`) | 2026-12-19 owner decision · [Decision Log](../08-roadmap.md#815-decision-log) · [P0–P5 Roadmap](../08-roadmap.md#83-dual-tracks-phases-and-gates) |
