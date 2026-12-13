# Hypothesis B MVP Authoring Cost Comparison Preregistration

> **Language**: **English** | [한국어](mvp-authoring-cost.ko.md)

The common acceptance, starting baseline, recording/accounting, and missing/shortfall follow-up decision procedures below have also been adopted. The word "Proposal" in section headings reflects how the draft distinguished these procedures. Actual starting baselines, effort, and G3 results will be recorded later. [2026-11-24 G0 Delegated Determination](g0-review.md)

At G3, compare the Salus MVP and Rust M2 on the same HL7 v2 ADT A01 workflow. Because `kcenon` authors both implementations, authoring order, prior knowledge, and reuse are recorded. Observations are scoped to this author and starting baseline. By user decision on 2026-11-24, thresholds of 120% authoring person-hours, 100% review defects, and 0 Salus defects when M2 has 0 defects were adopted. Acceptance, accounting, and follow-up decision procedures were drafted prior to G0 confirmation. Time, defects, and run counts from the diagnostics pilot and A01 technical rehearsals are not aggregated into this comparison. [Hypothesis B](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language) · [MVP Exit Criteria](../08-roadmap.md#89-definition-of-the-first-milestone-mvp)

## Common Workflow and Starting Baseline

- **Workflow and acceptance** · Compare MLLP receipt of synthetic A01, preservation of FHIR R4 Patient, ACK correlated to the original control ID, audit, and halt state against the same inputs and fixed expected values. Covers single admission, redelivery/rejection, and duplicate suppression after restart and response loss. Each implementation is compared both against the other implementation's observations and against independent expected values. M3 MVP controls applied to both sides, allowed deployment configurations, and the per-request loopback ACK criterion reside in the same acceptance specification. On 2026-11-24, ≤ 250 ms loopback was adopted. A08/A40 and Salus-specific dual execution/debugger features are recorded as work outside the common comparison, while still verified under Salus's G3 exit criteria. [Common Acceptance and Starting Baseline Proposal](b-a01-acceptance.md) · [A01 Expected Values and Reproduction Commands](m2-a01-equivalence.md) · [M3 and G3 Criteria](../08-roadmap.md#833-gates) · [Instrumentation Boundary and Adoption Rationale](m2-a01-equivalence.md#loopback-technical-rehearsal-and-adopted-criterion)
- **Starting point** · Confirm acceptance criteria and starting-baseline eligibility rules at G0. Before starting measured work on either side, freeze both implementations' actual commits, lockfiles/toolchain/runtime revisions, execution environment, and allowed reuse list. Because M2 MVP authoring precedes P3, this baseline record also precedes measured M2 work. Pin the revisions of common cases, FHIR server, and acceptance tests, along with input hashes, commands, and pass criteria. Record existing A01 workflow code in the starting baseline and per-case initial statuses (pass/fail/unexecuted with reasons) for both sides. Cross-check case by case that already-passing functionality and newly required functionality match across both sides; do not start accounting until discrepancies are resolved and an equivalent starting point is frozen. Use of existing shared test harnesses and pre-approved libraries is permitted; new workflow implementation and integration required on either side counts toward cost. If rehearsal workflow code is reused, document symmetric conditions and initial behavior.
- **Changes** · If requirements or acceptance specifications change, preserve prior records and apply the change rationale equally to both sides. Maintain raw logs contemporaneously with work. Never alter scope or raw records to favor a verdict after inspecting totals; justified corrections preserve both the prior value and reason. Incremental fixes under the same specification accumulate. If starting conditions or common requirements must change, preregister a separate comparison and do not merge it with prior observations.

| Preregistration & Starting Baseline Record | Timing | Values to Enter |
|---|---|---|
| Common requirements & hazard controls | Conditions fixed at G0 | Acceptance spec revision __ · M3 control list __ · Loopback ACK ≤ 250 ms (adopted 2026-11-24) |
| Source & environment | Revisions frozen before measured work | Salus start commit/tools/lockfile __ · Rust M2 start commit/tools/lockfile __ · Supported env & FHIR server rev __ |
| Common acceptance tests | Conditions fixed at G0; revisions frozen before work | Test revision & case/input hashes __ · Identical pass criteria & commands __ · Independent expected values rev __ · Per-case starting results __ |
| Reuse & order | Eligibility fixed at G0; comparison conditions frozen before work | Allowed dependencies/reuse/support paths on both sides __ · Work order __ · Existing behavior at starting baseline __ |
| Preregistration | G0 | User decision (2026-11-24) · Confirmation date/rev of remaining procedures __ · Separate Sol pre-review result __ |

## Accounting Rules Applied to Both Sides

| Metric | Common Rule |
|---|---|
| Authoring person-hours | Sum active working seconds from freezing the starting baseline and starting the first task on that implementation until the final revision completes both reproducible common acceptance passage and the review procedure below, reported in person-hours. Includes design, implementation, one-sided integration, test prep/analysis, and review response/fixes. AI prompt writing, output review, and integration count toward the relevant task; unattended tool runs, AI waits, and breaks are logged separately. Do not double-count concurrent tasks. Time preparing shared requirements, tests, and infrastructure is logged once as a separate shared item; never classify one-sided changes or adapters as shared. |
| Code volume | Sum added lines in tracked product source and one-sided integration source from starting baseline to final accepted revision—e.g., summing the added column of `git diff --no-ext-diff --no-textconv -M --numstat START END -- PATH...`. Modified lines count as added new lines; deletions, tests, shared harnesses, docs, generated artifacts, and vendored code are reported separately. Freeze included paths and exclusions for both sides beforehand. This metric measures churn and is not an independent criterion for language productivity or safety. |
| Review defect count | Count one reproducible defect per root cause violating common requirements, hazard controls, or acceptance criteria in that implementation. Submit the first revision passing the entire common acceptance suite on each side for the first formal review. Apply the same review scope, checklist, and procedure, recording fix reviews from the first reviewed revision through acceptance. Duplicate reports of the same root cause or reopenings after a fix link to the original ID and count once. Independent root causes get separate IDs; if the same bug occurs on both sides, count it on each side. Style and improvement suggestions are logged separately. A count of 0 defects is valid only with documented review scope and completion records. |
| Test iteration count | Count from the first full run of the frozen common acceptance suite through the passing run of the accepted revision, including pre-fix failures and the final passing run. Runs with identical execution state (source, tools, environment, config, inputs) count once while preserving re-run logs. Exclude runs that failed to produce workflow results due to infrastructure/tooling setup failures, attaching evidence. Implementation build failures, SUT startup errors, and incomplete runs count as failed attempts. If results vary under identical state, log and investigate a flaky defect and do not accept that run until the root cause is resolved. |

| Comparison Revision | Start & Accepted Revisions | Common Spec & Test Revision | Raw Record Location |
|---|---|---|---|
| Salus / Rust M2 | __ | __ | __ |

| Raw Record | Fields Recorded Per Row |
|---|---|
| Work intervals | Date · revision · activity · active seconds · excluded seconds · shared flag · evidence |
| Code volume | Start rev · accepted rev · included & excluded paths · command · totals |
| Review findings | Defect ID · target rev · violated criterion & repro · duplicate/reopen ID · verification status |
| Test runs | Sequence # · execution state · test version · command · result · exclusion reason · log |

In a single session where design took 40 min, one-sided integration 20 min, failure analysis 10 min, shared infrastructure 30 min, and unattended waiting 15 min, that implementation is charged 4,200 seconds (70 min). If defect A is reported twice and reopened after a fix alongside a separate defect B, the count is 2. Two failures on the same revision, one unrelated test-server setup failure, and one full pass on the fixed revision count as 2 iterations, with all run logs retained.

## Adopted Determination Criteria and Proposed Procedures

- **Adopted · Authoring person-hours ≤ 120%** · A planning allowance for modest extra effort in early tooling and integration (e.g., 2 extra hours in Salus for 10 hours in Rust). Not derived from empirical statistics or predicted pass probabilities.
- **Adopted · Review defect count ≤ 100%** · Confirmed extra defects in a new language are never offset by faster authoring. If M2 has 0 defects, Salus must also have 0 to pass this condition. Because counts are small, evaluate each defect's hazard and root cause as well. Separate safety, quality, and acceptance criteria are evaluated at each gate.
- **Proposed aggregation and determination procedure** · Determine only when inputs are comparable and both sides reach acceptance. Total person-hours must be positive on both sides. Compare aggregated active seconds via `5 × Salus ≤ 6 × M2` to prevent rounding from shifting the boundary. Compare defect counts via `Salus ≤ M2`. When M2 has 0 defects, apply the adopted 0-defect rule and record `undefined` for the ratio. Compute reporting ratios only when M2 is positive. Both time and defect conditions must pass for Hypothesis B to be met. Report code volume and test iterations alongside.
- **Proposed handling of missing/incomplete data** · Incomplete acceptance, missing accounting evidence, irreconcilable starting points, or a record with 0 active seconds on either side renders the result inconclusive. Never zero-fill or omit missing intervals. If recovered from raw records, use cumulative totals from the start. If comparison conditions must change, create a new preregistration while keeping prior results.
- **Proposed follow-up decisions** · If inconclusive, first supplement comparison conditions or evidence and hold the determination. If M2 is delayed, apply the one-time G3 grace period in 8.3.2 and its preregistered deadline. If comparable and not met, `kcenon` records the causes of cost/defects alongside remaining cost, risk, schedule, and effort. Continue development if causes are localized and there is evidence they can be resolved while preserving required controls. Consider scope reduction if causes are confined to separable non-essential features. Migrate diagnostic techniques to the alternative if causes span the language/toolchain and there is evidence the Rust path preserves required controls. Halt if neither path has evidence to cover required conditions and remaining work. This decision does not alter Hypothesis B's original outcome or G3's technical requirements.

### Boundary Examples

Each row below assumes acceptance and records are complete except where noted. No actual observations exist yet.

| Person-min Salus / M2 | Defects Salus / M2 | Determination Rationale | Result |
|---:|---:|---|---|
| 720 / 600 | 2 / 2 | Exactly 120% and 100%, matching both limits. | Met |
| 721 / 600 | 0 / 0 | `5 × 721 > 6 × 600`. Both have 0 defects. | Not met |
| 600 / 600 | 1 / 0 | Time is 100%, but Salus has 1 defect vs. M2's 0. | Not met |
| 600 / 600 | 0 / 0 | Time is 100%, both 0 defects after completed review. | Met |
| 600 / 0 | 0 / 0 | Active work total on one side is 0 seconds. | Inconclusive |
| 600 / 600 | Missing / 1 | Missing evidence for Salus defect count. | Inconclusive |
| 600 / 600 | 0 / 0 | One side did not reach common acceptance. | Inconclusive |

| Metric | Salus | M2 | Accounting Evidence or Exceptions |
|---|---|---|---|
| Authoring person-hours | __ | __ | __ |
| Code volume | __ | __ | __ |
| Review defect count | __ | __ | __ |
| Test iterations to pass | __ | __ | __ |

| Determination Date & Owner | Hypothesis B Verdict | Evidence & G0 Confirmed Revision | Follow-up Decision & Rationale |
|---|---|---|---|
| __ | __ | __ | __ |
