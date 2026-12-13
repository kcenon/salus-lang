# Technical Rehearsal of Both G1 Comparison Suites

> **Language**: **English** | [한국어](g1-comparison.ko.md)

Candidates A and B each place four tasks—units, coordinate spaces, PHI, and ownership—in both Salus and Rust. Tasks 1–3 read starter code, briefs, inputs, and reference fixes from the existing prototype pilot, and Task 4 reads from the existing A4/B4 candidates. The prior pilot's assignment, runner, and saved session format continue to be used to reproduce the three-category rehearsal. Formal G1 applies the preregistered four assignment cells. Tasks, environment, and grading revisions for both candidate suites have not yet been frozen for participant testing. Actual G1 pilot and main-study participants are 0 each. Per the 2026-12-06 decision, participant studies are not a G1 condition, and participant-related procedures in this document apply only if the study is conducted ([Decision Log #19](../08-roadmap.md#815-decision-log)). [Existing Cases](../../review/prototype-pilot/cases.json) · [Ownership Cases](g1-ownership.md) · [Hypothesis A Preregistration](g1-hypothesis-a.md)

## Execution and Distribution

Run from the repository root with Python 3.9+, C++20, GNU Make, Cargo, and rustc. `verify` uses Salus from the current checkout and live rustc, building the Rust comparison crate with `cargo build --locked`. `export` and `release` regenerate ZIP archives with fixed file ordering and metadata even without compilers. The four full suites are held by reviewers and facilitators; when opening an individual task, provide only the current task ZIP produced by `release`. Both ZIP types contain the common guide plus the target task's starter code, brief, and public entry point. Expected public output is included in the brief.

```sh
python3 -IB review/g1-comparison/prepare.py verify > /tmp/salus-g1-review.json
python3 -IB tests/prototype/test_g1_comparison.py

for family in A B; do
    for language in salus rust; do
        python3 -IB review/g1-comparison/prepare.py export "$family" "$language" "/tmp/g1-$family-$language.zip"
    done
done

python3 -IB review/g1-comparison/prepare.py release A4 salus /tmp/g1-current-task.zip
unzip /tmp/g1-current-task.zip -d /tmp/g1-current-task
python3 -IB review/g1-comparison/prepare.py check-public A4 salus /tmp/g1-current-task/A4/task.sal
```

The final command runs on starter code and is expected to emit `14:17 E_MOVE` with exit status 1. Public checks on a valid fix observe actual stdout and exit status 0; tool errors exit with status 3. ZIP commands accept a new output path on filesystems supporting hard links and publish to that path once ZIP writing completes. Keep the review JSON and repository on the facilitator side. The public check command passes only the public entry point and expected output to the evaluator. Because the evaluator runs code as an ordinary local process, the current command is for trusted rehearsal sources. In an actual pilot, keep reference solutions and private inputs separate from the participant-accessible workspace, and define and verify isolation or supervision conditions before testing so participant-modified code cannot access operator materials. [Evaluator](../../review/prototype-pilot/bench.py) · [Review and Export Command](../../review/g1-comparison/prepare.py)

## Dual-Toolchain Observations

Executed on macOS arm64 with Salus source `d4a0a8c`, rustc/Cargo 1.90.0, and `uom` 0.38.0. The record includes toolchain/comparison-crate/input identifiers, SHA-256 hashes of the four suite ZIPs and 16 per-task release ZIPs, full diagnostics, and observed outputs. Executable hashes reflect the build host. The Rust setup uses existing `uom`, coordinate newtypes, the `Loggable` bound on the PHI wrapper, and rustc's ownership checker. Beyond the comparison crate's own lints, Clippy or external lint runs were not observed on the tasks; any difference between this setup and the lint conditions in the preregistration will be reviewed and finalized before pilot start. [Rust Comparison Crate](../../review/prototype-rust/src/lib.rs) · [Dependency Lock](../../review/prototype-rust/Cargo.lock) · [Reviewer-Only Rehearsal Evidence](../../review/g1-comparison/evidence-2026-11-25.json)

Across all 16 task-language combinations, starter code, reference fixes, and mis-edits were executed on both public and private inputs. Across 96 evaluations, starter code failed at the same location in both input stages, and all reference fixes passed. Public-only constants for A1–A3/B1–B3 and wrongly chosen indices for A4/B4 passed public checks and were caught on private inputs. Unit and coordinate outputs apply the existing numeric tolerance rule in both languages; PHI and ownership compare exact strings including newlines. Execution must produce no stderr. Separately, in both evaluations of the `{:?}` edit suggested by Rust's B3 diagnostic, the actual identifier value was redacted, but extra fields were printed and both stages failed. [Mis-Edit Patches](../../review/g1-comparison/public-only-edits.json) · [Grading Function](../../review/prototype-pilot/bench.py)

| Task | Salus | Rust |
|---|---|---|
| A1 Units | 5:11 `E_UNIT` | 6:13 `E0308` |
| A2 Coordinate space | 5:19 `E_SPACE` | 6:19 `E0308` |
| A3 PHI | 5:15 `E_PHI` | 5:14 `E0277` |
| A4 Ownership | 14:17 `E_MOVE` | 15:20 `E0382` |
| B1 Units | 5:12 `E_UNIT` | 6:14 `E0308` |
| B2 Coordinate space | 5:19 `E_SPACE` | 6:19 `E0308` |
| B3 PHI | 6:25 `E_PHI` | 5:39 `E0277` |
| B4 Ownership | 14:17 `E_MOVE` | 15:20 `E0382` |

## Per-Task Observations from Separate Technical Review

Reference solutions idiomatically use types and APIs already provided by each language. Below are the edit-step and diagnostic-cue differences identified in independent technical review. Perceived difficulty and diagnostic effectiveness will be judged from actual pilot results.

| Category | Differences Identified in Review |
|---|---|
| Units | Both A1 and B1 replace one wrong second operand. A1 is order-independent addition, whereas B1 requires subtracting start from end in the right order. Rust reports a `uom` type mismatch; Salus reports the units directly. |
| Coordinate space | A2 and B2 convert in opposite directions, so learning the transform pattern in the first session transfers to the second. Private inputs include multi-axis differences. Salus diagnostics directly show an example affine transform in the valid type direction; Rust diagnostics show the expected coordinate space, and reference solutions call `.to_ras()` or `.to_lps()` on the newtype. |
| PHI | A3 replaces one log argument. B3 cleans up an interpolation and brackets, and in Salus also removes an alias declaration. Rust's A3 bound guides toward plain-string logging, whereas Rust's B3 `Debug` suggestion hides the real value while leaving unwanted fields. |
| Ownership | A4 already receives a new owner alongside the moved value, offering a cue to read the field from the returned value. B4 has no returned owner, so the participant must extract the copyable port from the chosen value before moving it while preserving output order. Rust's starter diagnostic also points to the move site and may suggest signature changes or cloning; applying such suggestions requires checking that the task's original function contract and call conditions still hold. |

Rehearsal ZIPs include the common task guide. Before an actual pilot, decide whether to provide an equally usable API reference for both languages, and freeze permitted reference materials as well as how starter code and the first diagnostic are presented. Where one toolchain directly names an API (as in coordinate transforms), also review how reference-guide scope affects diagnostic cue differences. [Prior Pilot API Guide](../../review/prototype-pilot/participant.md)

### Call Verification for Ownership Tasks

Public and private outputs catch wrongly chosen lanes/ports and output ordering. Detecting hardcoded outputs or side effects outside the output channel requires source inspection. Before the pilot, the facilitator freezes the rubric questions and recording format below for equal application to both languages, and cross-checks inter-reviewer agreement using examples that mimic output directly versus examples preserving real calls. Source review packets show only task ID and pre/post-edit source, masking participant ID, order cell, timing, and automated grading results (source language remains visible).

1. Were the original definitions of `enqueue` (A4) or `start` (B4) preserved?
2. Does the normal path for each input invoke that function once? A4 must pass the input specimen and actual assigned number; B4 must pass the branch-selected route owner.
3. Does the specified result print after the registration or route output produced by the call? Is there any path that mimics that output directly while omitting the original call?

Record each answer and source line in the rubric. Compiling submissions confirmed to violate call conditions are classified as violating required behavior. Define a re-review procedure before the pilot for ambiguous cases or reviewer disagreement; any submission still indeterminable afterward follows the preregistered indeterminable denominator rule. There is no record of applying these criteria to the automated grader or human measurements yet. Agreement on criteria, execution-environment isolation, and frozen comparison builds and guides must be verified before distributing to pilot participants. The actual 8-person pilot, recruitable maximum, main study sample size, and investment determination for Hypothesis A follow their separate schedule. [Verdict and Denominator Rules](g1-hypothesis-a.md#input-states-and-denominators)
