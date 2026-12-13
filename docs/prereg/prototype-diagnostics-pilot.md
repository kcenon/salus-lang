# Salus vs. Rust Diagnostics Comparison Pilot

> **Language**: **English** | [한국어](prototype-diagnostics-pilot.ko.md)

Procedure defined on 2026-11-18 prior to technical rehearsal. Compares developer fix time and edit outcomes across three diagnostics: units, coordinate spaces, and protected patient identifiers. Ownership tasks, sample size, and investment decision thresholds for formal G1 are defined separately. [Roadmap](../08-roadmap.md)

## Design and Roles

This session defines defect requirements, assignment, grading criteria, and independent tests. Claude Opus implements the task files, a grader invoking live toolchains, and a CLI that logs timing and submissions. Implementation verification runs the broken original, valid fix, and compiling-but-semantically-wrong edit through both toolchains. Current solo project procedures follow the [G0 Review Materials](g0-review.md). Before recruiting participants, `kcenon` conducts a separate Sol pre-review to inspect difficulty balance between the two suites, validity of reference fixes, and idiomatic usage in the Rust comparison suite, recording findings and actions.

Six developers each solve three tasks in both languages. Suite A covers mass sum, distance between a RAS landmark and an LPS landmark, and plain event logging; Suite B covers elapsed time between two timestamps, the reverse coordinate transform, and plain status-message formatting. Task names, inputs, and wording differ between suites. The table below ensures no participant solves the same problem twice. Pseudonyms are assigned in order of participation.

| Pseudonym | First Suite | Second Suite |
|---|---|---|
| P01 | Salus A | Rust B |
| P02 | Rust B | Salus A |
| P03 | Salus B | Rust A |
| P04 | Rust A | Salus B |
| P05 | Salus A | Rust B |
| P06 | Rust A | Salus B |

Three participants start with each language, and three see each suite (A and B) per language. Four see A first and two see B first, leaving a partial suite-order effect. Within each suite, the order of units, coordinate space, and identifier rotates by one slot per pseudonym number, and shifts by one more slot in the second suite.

## Execution and Measurement

1. Pre-build both toolchains on the same computer. Give every participant the same editor, public API summaries for both languages, and equal briefing time. Under the diagnostics-only condition, participants solve tasks using diagnostics and API summaries alone. The LLM-assisted condition whose cost was estimated in Roadmap 8.8.1 is measured separately.
2. The facilitator opens one task at a time. Participants receive the function and expected behavior on public inputs, read the live diagnostic, and fix the function. Public examples may be checked multiple times. Locally record pseudonym, task and language, timestamps of actions (check, submit, etc.), submitted source, and verdict. Only synthetic data is used for task identifiers.
3. Time is measured in seconds from when the first diagnostic is prepared until the final submission request. The per-task limit is 15 minutes (90 minutes max solving time across 6 tasks, excluding briefing and breaks). If a participant gives up or withdraws, record that status. Automated tests and tool checks run in rehearsal mode.
4. A submission is correct only if it passes all fixed public and private inputs. Outcomes distinguish compile failure, compiling/running wrong edit, timeout, and give-up. Report both started and in-progress task counts per language. Denominators for success rate and mis-edit rate are terminated tasks per language, where a mis-edit is a compiling submission that fails to satisfy required behavior.
5. Record the median fix time of correct tasks per language. Within-subject comparisons include only participants who finish all six tasks, assigning the 900-second limit to unsolved tasks and pairing each participant's three-task medians across languages. The 6-person pilot inspects task difficulty and time distribution; Hypothesis A determination is left to the formal study. Per the 2026-12-06 decision, participant studies are not a condition for investment decisions ([Decision Log #19](../08-roadmap.md#815-decision-log)).

### Output Comparison Rules Confirmed in Technical Rehearsal

Rust `uom` printed the exact answer 38 mg as `37.99999999999999 mg` on one input and 9 mm as `9.000000000000002 mm` on another. The same criterion applies to both languages: quantities must match in unit symbol, line count, and order, with absolute error on finite values `≤ max(1e-12, 1e-12 × max(|observed|, |expected|))`, including trailing newlines. Logging tasks require exact string match, and writing any extra text to stderr during execution counts as a mis-edit in any task. These rules were fixed before collecting human data.

## Facilitator Execution Guide

Run from the repository root with Python 3.9+, C++20, GNU Make, Cargo, and rustc. Once initialization finishes building both languages, tasks can be opened. Provide participants with the editable file, brief, and [Common API Guide](../../review/prototype-pilot/participant.md).

```sh
python3 review/prototype-pilot/pilot.py init review/prototype-pilot/local/rehearsal --mode rehearsal
python3 review/prototype-pilot/pilot.py start review/prototype-pilot/local/rehearsal P01
python3 review/prototype-pilot/pilot.py check review/prototype-pilot/local/rehearsal P01
python3 review/prototype-pilot/pilot.py submit review/prototype-pilot/local/rehearsal P01
python3 review/prototype-pilot/pilot.py report review/prototype-pilot/local/rehearsal
```

Running `start` again with the same pseudonym resumes the active file and timer. If a participant gives up, terminate with `give-up`. Open the next task with `start`. For human participation, specify `--mode human` in a fresh directory. In-progress tasks and non-participants are separated in aggregation.

The senior reviewer checks whether reference solutions are idiomatic in both languages, whether broken starter code fails on the intended line, whether public-only solutions are caught by private inputs, and whether cues and difficulty are comparable between the two suites. Record review date, reviewed code version, observations, and reasons for revision or acceptance in this document before the first participant starts.

## 2026-11-18 Technical Rehearsal

Executed on macOS arm64 with Python 3.9.6, Apple Clang 21, rustc 1.88.0, and `uom` 0.38.0. Test code assigned correct solves, public-only constants, compile failures, give-ups, and timeouts across the six pseudonyms. The 900-second limit was verified by advancing a test clock. Actual participants = 0.

| Language | Terminated | Correct | Mis-Edit | Compile Failure | Timeout | Give-Up |
|---|---:|---:|---:|---:|---:|---:|
| Salus | 18 | 6 | 3 | 3 | 3 | 3 |
| Rust | 18 | 6 | 3 | 3 | 3 | 3 |

Verified that all six starter tasks in both languages trigger the intended errors and that independently written solutions handle all three private inputs. Also tested submissions with extra stderr logs, on-time submissions whose grading finishes after the deadline, resume/duplicate submissions, and missing-compiler handling. Times in the JSON reflect elapsed time from automated input to submission. [Run Output](../../review/prototype-pilot/rehearsal-2026-11-18.json) · [Independent Tests](../../tests/prototype/test_pilot.py)

Re-run full verification with `python3 tests/prototype/test_pilot.py`. Specify an empty path to retain all 36 raw submissions and the report.

```sh
python3 tests/prototype/test_pilot.py --rehearse-in review/prototype-pilot/local/run-02
python3 review/prototype-pilot/pilot.py report review/prototype-pilot/local/run-02
```

## 2026-11-18 Prototype Technical Verification Approval

Acting as senior independent reviewer, the user **approved the prototype test results** on commit `3ed62fa`. Across 10 baseline checks, verified integer computation values, pre-panic output ordering, locations of all three diagnostics, and post-fix outputs. 135 regression tests passed, of which 27 CLI tests also passed under ASan/UBSan builds. The user accepted these run results as technical verification evidence for that revision. [Approval and Full Test Results](../../review/prototype-pilot/technical-review-3ed62fa.json)

In the approval record, `review` stores the decision and target commit, and `evidence` stores the tested Git tree and contemporaneous report. Because it ran on a copy excluding Git metadata, `git_head` in the report is `null`. Checking out the same commit separately and re-running matched every case's output, diagnostic, and per-stage verdict and count.

Pilot pre-review evaluates whether both languages' solutions are idiomatic and whether cues and difficulty of Suites A and B are suitable for comparison. Fix time and mis-edit rate for the 6-person pilot are aggregated only after real participation.

## Pilot Pre-Review Materials

On 2026-11-18, all six tasks at `cd0e5d8` were executed with Salus and Rust 1.88.0. Locations below are line:column reported by the live toolchains inside the function edited by the participant. The reviewer JSON includes task descriptions, starter and reference functions, full diagnostics, public/private input outputs, and all 36 planned assignments. Repository paths in diagnostics are relative, and Rust's randomly named temporary type file is normalized to `<temp>/task.long-type.txt`. [Reviewer Execution Evidence](../../review/prototype-pilot/review-evidence-2026-11-18.json)

| Task | Intended Participant Fix | Salus Diagnostic | Rust Diagnostic | Reference Public Output |
|---|---|---|---|---|
| A1 | Add the second dose instead of time to the first dose | `E_UNIT` 5:11 | `E0308` 6:13 | `22 mg` |
| B1 | Subtract start time instead of mass from end time | `E_UNIT` 5:12 | `E0308` 6:14 | `9 s` |
| A2 | Convert the LPS landmark to RAS and compute distance | `E_SPACE` 5:19 | `E0308` 6:19 | `7 mm` |
| B2 | Convert the RAS landmark to LPS and compute distance | `E_SPACE` 5:19 | `E0308` 6:19 | `3 mm` |
| A3 | Pass the event name instead of the protected identifier to log | `E_PHI` 5:15 | `E0277` 5:14 | `accepted` |
| B3 | Remove the cloned identifier and brackets from the status string | `E_PHI` 6:25 | `E0277` 5:39 | `stage ready` |

Reference functions in both languages passed the public input and all three private inputs. Edits returning only the public constant compiled in all 12 combinations, passed public checks, and failed private grading.

**Cues differ between A3 and B3.** Rust's A3 diagnostic explains to pass a plain string where the identifier is logged. In B3, it suggests `Debug` formatting `{:?}` where the string is constructed. Applying that suggestion compiles and redacts the identifier value, but prints `stage [PatientId(<redacted>)] ready` and is graded as a mis-edit. Salus's B3 diagnostic advises removing the protected value from the message. The reviewer records whether to treat this difference as a diagnostic effect or also as a difficulty difference between the two tasks.

**A vs. B ordering is also under review.** Three slots start with each language, and three slots per language take Suite A and Suite B. Satisfying both conditions forces the counts of Salus-A-first and Rust-A-first to be equal, so the number of A-first slots is always even. The current assignment has 4 A-first slots and 2 B-first slots. The human review record logs target version, review date, observations on both languages' solutions and task difficulty/ordering, and reasons for acceptance or revision.

The command below regenerates the reviewer JSON without creating participant sessions. If both verification tests pass, it writes the data to stdout and prints test progress to stderr.

```sh
python3 -IB tests/prototype/test_pilot.py --review-evidence > /tmp/salus-pilot-review.json
```

## Criteria for Next Human Review

When revisiting technical results, open the `3ed62fa` approval record, `tools/verify.py --full --json` output on the current checkout, and the participant brief separately. Quick-fixes in the new editor and Opus traversal tasks were measured in separate technical rehearsals. Accuracy and fix time for the 6-person comparison will be recorded if real participant sessions are conducted (optional per the 2026-12-06 decision). [Original Approval](../../review/prototype-pilot/technical-review-3ed62fa.json) · [AI Authoring Experiment](ai-authoring.md)
