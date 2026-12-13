# G0 Per-Target Verification CPU Budget Proposal

> **Language**: **English** | [한국어](verification-cpu-budget.ko.md)

The per-target minimums and accounting policy have been adopted. No qualifying cumulative measurements exist yet. [2026-11-24 G0 Delegated Judgment](g0-review.md) No qualifying per-target CPU time has been verified from prior tests. This document covers the accounting policy and synthetic worked examples. [Verification Strategy §8.6](../08-roadmap.md#86-verification-strategy) · [G3·G3b Gates](../08-roadmap.md#833-gates)

## Per-Target Minimums

| Target | Minimum CPU Time (core-hours) | Applicable Gate |
| --- | ---: | --- |
| Salus source parser | 8 | G3·G3b shared toolchain |
| Salus compiler (non-parsing paths) | 16 | G3·G3b shared toolchain |
| HL7 v2 message parser | 8 | G3; re-verify included scope at G3b |
| MLLP boundary | 4 | G3; re-verify included scope at G3b |
| FHIR parser | 8 | G3; re-verify included scope at G3b |
| `std.net` | 8 | G3·G3b shared networking |
| `med.ops` operator boundary API | 8 | G3 scope, and expanded scope at G3b (permissions, emergency actions, etc.) |
| DICOM dataset parser | 12 | G3b |
| DICOM Upper Layer (UL) | 8 | G3b |
| `med.ops` reconciliation CLI | 8 | G3b |
| Bitstream codecs | 8 | Gate for the feature that brings an actual decoder into verification scope. If P3b only stores/forwards, there is no P3b codec budget. Codecs first introduced in P4 are judged at the P4 completion gate |

These minimums apply to the initial resource plan: 4 hours for small boundaries, 8 hours for core components, and 12/16 hours for the broad processing surface of the DICOM dataset parser and compiler. Applicable targets and independent aggregation units are approved against the actual component allocation table and risk scope. Alerts, review exports, and deferred audit records are included in the §8.6 threat model. Separately from the minimums in this table, control tests and product-specific verification for the corresponding gate are checked. Prior records of received-byte preservation or JPEG-LS throughput are not credited as codec verification time. Meeting a CPU minimum alone does not demonstrate risk-control effectiveness or verification coverage adequacy. [Phase Component Allocation](../08-roadmap.md#834-component-allocation-table) · [Planned Imaging Codec Scope](../08-roadmap.md#812-scope-of-v1)

## Accounting and Judgment

1. **Units and source.** Record the sum of user CPU and system CPU consumed by processes/workers assigned to verifying an approved target, in CPU seconds. Convert 3,600 seconds to 1 core-hour, and evaluate minimums against unrounded seconds. Wall-clock elapsed time and worker count are recorded separately and never used as proxies for CPU time. When instrumented inside a guest, record guest CPU and do not add host emulation CPU. Wait and queue time do not count as CPU. Exclude time spent building verification binaries, setup/reporting overhead, and CPU from other tests. Actual CPU spent on approved compiler verification is credited to the compiler target.
2. **Count once.** Sum verifiable raw CPU counter deltas per worker and interval. If a process-group total already includes its workers, do not add worker subtotals again. Each interval is identified by run ID, instrumentation scope, and start/end checkpoints. Assign a new run ID on every restart so PID reuse cannot cause overlapping records. Duplicate uploads, re-reports, and overlapping checkpoints are counted once. If a run covers multiple verification targets without separable CPU attribution, do not split or allocate it across targets. Distinct actual runs may be summed when incremental intervals are backed by evidence.
3. **Interruptions and missing data.** On interruption or resumption, count only intervals that belong to verification activity and have complete preserved counters. Intervals after the last checkpoint, runs missing CPU data, and aggregates with unidentifiable intervals receive zero credited time and are listed as unverified. Never estimate CPU usage from run names or wall-clock records alone.
4. **Target version and reuse.** Raw records bind target ID, applied path and version/build hash, semantics-affecting dependencies/options/instrumentation settings/runtime environment, CPU measurement evidence, gate, and crash-tracking ID. If the target verification path or instrumentation conditions change, aggregate time for the new combination separately. For documentation-only edits, record identification evidence showing that the actual executable target did not change. G3b may reference G3 evidence when it proves the same target, build, environment, and verification scope. Referencing evidence across two gates neither increases total executed time nor transfers credit to another target's minimum.
5. **Completion criteria.** Every applicable target must have credited CPU seconds ≥ its minimum and **0 unresolved crashes**. Crashes whose cause is unconfirmed due to incomplete evidence remain unresolved. Cleanly handled expected rejections are recorded separately, and duplicate incidents are merged only with evidence of a common root cause. Open incidents never close automatically when versions change or runs end; the owner closes them by matching root cause, remediation, verification evidence, and version. If either time data or incident records cannot be verified, the evidence is incomplete. [Pre-Gate Re-Review](../08-roadmap.md#833-gates)

## Synthetic Arithmetic Check

Cross-check the following figures for an arbitrary target subject to an 8 core-hour minimum.

| Synthetic Record | Accounting Result |
| --- | --- |
| Two workers consume 9,000 s and 7,200 s of CPU during the same 3-hour wall-clock window. A group counter covering both workers also reports 16,200 s | 16,200 s = 4.5 core-hours. No double counting |
| Another run is interrupted: 12,600 s up to a valid initial checkpoint, counters unknown afterward. The 12,600 s interval is uploaded once more | +12,600 s. Total for the same target version = 28,800 s = 8 core-hours, exactly meeting the minimum. Completion still requires confirming incident records |
| In the second run above, either the qualifying interval is 1 s shorter or there is 1 open crash | Fails time at 28,799 s, or fails crash criterion despite 28,800 s |
| 3,600 s recorded on a separate version, or only 12 hours of wall-clock time recorded | +0 s to the existing version's 28,800 s. The separate version has 3,600 s; actual CPU time for the wall-clock-only run is unverified |

`kcenon` verifies the actual applicable targets, executable builds, and raw measurement records at each gate review.
