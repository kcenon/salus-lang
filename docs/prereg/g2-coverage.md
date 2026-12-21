# Coverage Lower Bounds for G2 Dual-Engine Testing

> **Language**: **English** | [한국어](g2-coverage.ko.md)

G0 defines the required number of tests per MIR construct, panic site, and concurrency operation. The preregistration assigns 16 cases to 24 observation points and records source-level semantics and expected results. The current prototype cross-checks source locations, effects, and final outcomes between the actual MIR interpreter and native executables across all 16 cases. [16-Case Measurement](#full-16-case-measurement-including-virtual-time-and-atomics) · [Roadmap Gates](../08-roadmap.md#833-gates) · [Behaviors Compared Between Engines](../04-dual-execution.md#46-guaranteeing-semantic-equivalence)

## Lower Bounds Fixed Before Implementation

| Category | Observation Points | Required Distinct Cases per Point |
|---|---|---|
| 8 MIR construct candidates | Binding, arithmetic, function call/return, true/false branch edges, normal-exit/unwind drops | 2 each for arithmetic, call, and return; 1 each for the rest |
| 6 panic site candidates | Integer division by zero, array bounds, signed integer overflow, precondition, postcondition, assertion | 1 each. A panic must occur at that location, and pre-panic output and unwind drops must match expected order and counts. |
| 10 concurrency operation candidates | Task spawn / scope join, channel send / receive, immediate-ready / suspending await, virtual timer / cancel, SeqCst store / load | 2 each with distinct schedules for spawn, join, send, receive, store, and load; 1 each for the rest |

Each case specifies one input, one fixed schedule, ordered observable effects, and a final return value or panic kind and location. `argument-order` must print `23` after the left and right argument outputs. `div-zero` must print only `first`, `second` and panic at the integer division expression. The two channel cases receive the same value 7 yet exercise different paths depending on whether the parent suspends. [Full Inputs and Expectations](../../review/g2-coverage/plan.json)

Registering the same input body and schedule under a new ID is an input error. Satisfying the concurrency lower bound of 2 requires reproducing once under each of two distinct schedules. A case counts only when **both** engines observe every point assigned to the case on the same input and schedule and match the preregistered expectation. Each panic case verifies one final panic location. Virtual clocks and scenario-fixed I/O are used; outputs on real-time hardware or production environments are verified separately.

## Running in the Repository

Run from the repository root with Python 3.9 or later. The first command computes whether the case assignments meet every lower bound. The second reads the bundled synthetic MIR and native observation files and verifies that both match expectations.

```sh
python3 -B review/g2-coverage/audit.py plan review/g2-coverage/plan.json
python3 -B review/g2-coverage/audit.py compare review/g2-coverage/plan.json \
  review/g2-coverage/examples/mir.json review/g2-coverage/examples/native.json
```

| Exit Code | Report `status` | Interpretation |
|---|---|---|
| 0 | `plan-ready`, `rehearsal-match` | The former means the plan's case assignments meet all lower bounds; the latter means the synthetic observation pair satisfied both expectations and lower bounds. |
| 1 | `plan-gap`, `rehearsal-gap` | Check `failures` for missing cases/points or mismatched observations. `points` shows lower bound (`minimum`), planned count (`planned`), and matched count (`matched`). |
| 2 | `invalid` | Check `error` for malformed files, duplicate IDs, plan hash mismatches, or execution conditions. |

When a plan entry has `form` `salus`, `input` holds the full executable source; when `scenario`, it describes in prose the input and stimulus to implement in later toolchains. Observation files bind to the exact bytes of the plan file via `plan_sha256`. `kind` is `synthetic`, `clock` is `virtual`, and `io` is `scripted`. Each row records case ID, schedule, reached point list (`hits`), ordered effects (`effects`), and final outcome (`outcome`). A panic `site` is the expression named in the scenario. Effects are compared including order and duplicates. [MIR Observation Example](../../review/g2-coverage/examples/mir.json) · [Native Observation Example](../../review/g2-coverage/examples/native.json)

To reproduce error detection, reverse the order of `effects` in the `div-zero` row of a copy of `native.json` and pass the copy as the last argument of the second command. It exits with code 1, reports a native output mismatch on `div-zero`, and drops `panic.integer-div-zero`'s matched count to 0.

With a C++20 compiler, GNU Make, and `clang++` for building LLVM IR, run the prototype, dual-engine, and comparator regression tests together with the commands below. Prototype tests run `check` and `run` on function call, branch, integer panic, contract, array bounds, and resource-drop cases and compare against preregistered results. A separate prototype-only `f64` case checks pre-error output and exact diagnostic location. [Prototype Tests](../../tests/g2/test_prototype.py) · [Comparator Tests](../../tests/g2/test_coverage.py)

```sh
make -C compiler/prototype
python3 -IB -m unittest discover -s tests/g2 -p 'test_*.py' -v
```

## Conditions for Moving to Formal Testing

G0 fixes the lower bounds and aggregation rules, and actual test artifacts are frozen before P2 begins. The 16 cases and 24-point lower bounds (8 constructs, 6 panics, 10 concurrency) from [the 096c95b plan](../../review/g2-coverage/plan.json) remain in force. Additional lower bounds apply **per comparable variant, per approved target, and separately to MIR and generated native** from the [Instruction, Panic, and Scheduler Inventory](g2-mir-inventory.md).

| Scope | Additional Minimum Observations and Expectations |
| --- | --- |
| MIR instructions | List the current 60 instructions plus any added before P2. For every instruction meaningful on both sides, at least 1 real pair with independent expected results at the same source location. Variants with different outcomes or ownership effects require 1 pair each (normal vs. cancel return, field/element copy vs. move, normal vs. unwind drop, pass vs. fail of runtime guards, etc.). |
| Panics & guards | At least 1 failure pair per executable site and termination variant; if a passing check path exists, at least 1 passing contrast pair as well. Beyond the 6 registered sites, separately list per-operation integer overflow, negative/empty array bounds, `f64` division by zero / non-finite arithmetic / conversion / distance, UTF-8 and input state, call/task failures, and double panic. Pin site, pre-panic effects, permitted cleanup, and terminal state as independent expectations. |
| Concurrency | At least 1 pair per meaningful outcome/transition variant of each operation. Paths whose state or result depends on execution order require at least 2 distinct reproducible schedules with per-schedule independent expectations. Distinguish FIFO, backpressure, ready/suspend, normal/cancel/global-abort wakeups and cleanup, timer registration/expiry/races, atomic load/store orderings, and logical start/collection of CPU jobs. Native-only effects of true parallel execution carry separate rationale. |

Of the 60 MIR instructions in the current inventory, 16 are directly registered, 16 indirectly, and 28 unregistered. A different caller or outcome sharing the same hit ID, a hit in only one engine, or checking only indirect effects leaves that instruction/variant unverified until direct observation is secured. Existing regressions are eligible for registration when each variant's source/execution path and fixed expectations are traceable and meet the bounds above. Debugger-only, internally unreachable, and host-dependent conditions stay in the list and are cross-checked against [Comparison Scope](../04-dual-execution.md#46-guaranteeing-semantic-equivalence) and both implementations. Missing observations, unsupported instrumentation, or absent expected results are not grounds for exclusion; without an explicit exclusion decision, items remain unverified. Missing required observations or expectations in final testing blocks passing G2.

Before P2 starts, `kcenon` freezes in a single commit: sources, inputs, virtual clocks, schedules, per-engine instrumentation sites and observation rules, expectations derived independently of implementation output, mandatory scope and exclusion rationales, and a separate Sol review record — alongside approved targets, build environments, and compiler/binary hashes for each subsequent run. If scope or instructions change after freeze, record the change rationale, new expectations, separate review, and a new revision; affected verdicts remain incomplete until the revised suite is re-run. Current rehearsal file hashes and passes are distinct from the final freeze and formal G2 verdict. [Test Freeze and G2 Pass Criteria](../08-roadmap.md#833-gates)

## 2026-11-18 Technical Rehearsal

16 synthetic observation pairs met the proposed lower bounds across all 24 points. Injecting the same wrong answer into both observations, or giving each engine only half the required points, caused the comparator to reject the case. Review caught and fixed bugs where registering the same input and schedule under a new ID or assigning a panic point to a normal return still passed plan validation.

Two planned cases were executed on the prototype in the first rehearsal. On a separate build that reversed function argument evaluation order, even though the final number `23` matched, `right` printed before `left` and the test failed. On a separate prototype-only error case, `first` and `second` were followed by `E_RUNTIME` at line 5, column 17. The remaining 14 cases were registered as scenarios at that time. All 20 regression tests covering the comparator and prototype passed on macOS with Python 3.9 and 3.13. [CI Workflow](../../.github/workflows/prototype-units.yml)

Implementation and fixes for the comparator used two external `claude-opus-5-5` calls. CLI logs recorded 78,234 input tokens (14 standard, 31,819 cache write, 46,401 cache read) and 15,275 output tokens. Combined execution time was 2m 9s, and wall time from start of the first call to end of the fix call was ~5m 5s. These measurements reflect those specific calls and may differ in subsequent work.

## Prototype Verification of Two Integer Panic Cases

Before implementing `i32` in the prototype, the following sources were mapped to the two panic sites in the existing plan. Both files must pass `check` silently and return exit code 1 from `run`.

| Case and Planned Site Marker | Actual Operator in Source | Pre-Error Stdout | Expected Runtime Diagnostic |
|---|---|---|---|
| `div-zero` / `divide` | [Division at line 4, col 18](../../review/g2-coverage/sources/div-zero.sal) | Two lines: `first`, `second` | `E_RUNTIME` with `i32 division by zero` |
| `overflow-add` / `checked-add` | [Addition at line 4, col 18](../../review/g2-coverage/sources/overflow-add.sal) | 0 lines | `E_RUNTIME` with `i32 overflow` |

Valid boundary values are −2,147,483,648 and 2,147,483,647. Integer division truncates toward zero. Dividing the minimum value by −1 or negating it must overflow. Out-of-range integer literals and implicit assignment of already-typed `f64` are static errors. The existing expression `7 / 2` without integer context still evaluates to `3.5`.

On 2026-11-18, running both files confirmed the outputs, exit codes, and locations above using the expectations registered in earlier commit `096c95b`. At the time integer panics were added, external behavior of 4 of 16 G2 planned cases had been verified on the C++ prototype, with 12 still at the scenario stage. Formal G2 applies dual-engine instrumentation and the [Test Freeze Procedure](#conditions-for-moving-to-formal-testing).

CLI regression tests apply all four arithmetic operations to every ordered pair of seven boundary values and compare against expectations computed with Python arbitrary-precision integers. Out of 196 cases, 150 normal results, 39 overflows, and 7 divisions by zero all matched across both optimized and ASan/UBSan builds. A separate build that floored negative quotients produced `-4` for `-7 / 2` and failed the regression test. [Independent CLI Tests](../../tests/prototype/test_cli.py) · [Signed 32-Bit Integer Usage](../usage.md#computing-with-signed-32-bit-integers)

Integer arithmetic, type checking, and engine wiring were implemented in two external `claude-opus-5-5` calls. Parallel wall time was ~3m 18s and sum of individual runtimes ~3m 43s. CLI measurements: 322,084 input tokens (24 standard, 47,210 cache write, 274,850 cache read) and 20,555 output tokens. These figures record those calls and may differ in subsequent work.

## Prototype Verification of True/False Branches

On 2026-11-18, preregistered `branch-true` and `branch-false` were executed with the same `sign(n: i32) -> i32` function. `check` exited silently. On input 1, `run` printed `then` and returned `1`; on input 0, it printed `else` and returned `-1`. Tests compare function stdout and the return value printed after `return=` by the caller against `effects` and `outcome` in the plan. [Executed Source](../../examples/branches.sal) · [Tests and Preregistered Expectations](../../tests/g2/test_prototype.py)

A separate build flipping condition truth produced `else` and `-1` on input 1 and failed the registered branch test. Verified cases on the original build reached 6 of 16; the remaining 10 and actual MIR/native instrumentation remained follow-up work.

One `claude-opus-5-5` call for the branch parser unit implementation took ~2m 45s, 121,297 input tokens (10 standard, 34,348 cache write, 86,939 cache read), and 16,471 output tokens. This reflects only that model call.

## Prototype Verification of Function Contracts

The entry condition of `positive-input` and return condition of `positive-result` were mapped to contracts at line 4, column 5 in each file. Both pass `check`. Passing 0 fails with no stdout for the former and after one `body` line for the latter. Tests compare contract kind, location, and pre-error output order. Verified planned cases on the C++ prototype reached 8 of 16. `unwind-assert` also specifies observing drop order of two guards after assertion failure. [Entry Source](../../review/g2-coverage/sources/precondition.sal) · [Return Source](../../review/g2-coverage/sources/postcondition.sal) · [Tests](../../tests/g2/test_prototype.py)

The `claude-opus-5-5` call authoring the contract parser took ~41s, 47,691 input tokens (6 standard, 22,097 cache write, 25,588 cache read), and 3,377 output tokens.

## Prototype Verification of Array Bounds Errors

On 2026-11-18, `out-of-bounds` was executed: a function receiving a length-2 array and index 2 printed `before` once and exited with `E_RUNTIME` at line 5, column 11 (the opening bracket of `values[index]`). A separate build moving the diagnostic to line 5, column 5 (start of the array name) failed location checking. The normal example printed `5 mg` and `9 mg` for the two endpoint elements. [Bounds Error Source](../../review/g2-coverage/sources/out-of-bounds.sal) · [Endpoint Elements Example](../../examples/arrays.sal) · [Location & Order Tests](../../tests/g2/test_prototype.py)

By the array milestone, 9 of 16 planned cases had been cross-checked on the C++ prototype. Formal G2 verdicts require execution observations from both MIR and native. [Preregistered Plan](../../review/g2-coverage/plan.json)

Two `claude-opus-5-5` calls for the array parser and type-checker/engine unit implementations took ~1m 25s and 6m 23s respectively, totaling 891,229 input tokens (38 standard, 96,922 cache write, 794,269 cache read) and 44,835 output tokens. Integration and verification time were separate.

## Guard Drops on Normal Exit and Panic

On 2026-11-18, `drop-normal` and `unwind-assert` were executed. In both programs, guards call `trace::audit(self.label)` through source-declared destructors. Normal exit finishes in order `stdout:body`, `audit:drop-inner`, `audit:drop-outer`. Assertion failure drops guards in the same order and then reports `E_RUNTIME` at the `assert` at line 13, column 9 corresponding to `check-state`, without printing `after`. Tests verify stdout and audit labels per stream and also compare combined effect ordering across both streams. [Normal Exit Source](../../review/g2-coverage/sources/drop-normal.sal) · [Assertion Failure Source](../../review/g2-coverage/sources/unwind-assert.sal) · [Preregistered Comparison Tests](../../tests/g2/test_prototype.py)

A separate build omitting drops only on panic exit passed the normal-exit case and failed the assertion-failure case by printing only `body` and missing both audit entries. By the guard milestone, 11 of 16 planned cases had been cross-checked against preregistered expectations on the C++ prototype. [G2 Plan](../../review/g2-coverage/plan.json)

Three `claude-opus-5-5` calls for parser, move-checker, and engine unit implementations took ~4m 24s, 2m 45s, and 8m 6s respectively, totaling 862,365 input tokens (46 standard, 151,000 cache write, 711,319 cache read) and 90,392 output tokens. Integration, fixes, and testing were separate.

## Immediate vs. Suspended Channel Receive

On 2026-11-18, `channel-ready` and `channel-suspend` were executed using the same Salus source: on an empty capacity-1 channel, a child sends `7` and the parent receives and prints it. Under both schedules, stdout was a single line `7` and exit code was 0. [Channel Source](../../examples/channel.sal) · [Schedule Selection Command](../usage.md#verifying-channel-receive-order)

| Planned Case | Observed Order Relative to Parent's First Receive |
|---|---|
| `channel-ready` | Parent spawns child; child sends and finishes; parent's first receive poll hits `await-ready`; parent receives, prints, and joins. |
| `channel-suspend` | After child spawn, parent's first receive poll hits `await-suspend`; child sends and wakes parent; parent receives, prints once, and joins. |

On a separate build modified to ignore sender-first scheduling, both runs still printed `7`, while the test checking observed ordering failed only on `channel-ready`. By the channel milestone, 13 of 16 planned cases had been verified on the C++ prototype. [Observation Tests](../../tests/g2/test_prototype.py) · [Preregistered Plan](../../review/g2-coverage/plan.json)

Three Claude Code `claude-opus-5-5` calls for parser/type-checker, scheduler, and interpreter unit implementations ran in parallel (~6m 56s, 5m 23s, 6m 12s), totaling 1,963,448 input tokens (56 standard, 246,087 cache write, 1,717,305 cache read) and 117,009 output tokens. Integration fixes and independent runtime tests followed separately.

## Observing Scope Cancellation on a Virtual Clock

On 2026-11-18, `timeout-cancel` was run with `deadline-first`. At tick 0, the parent set a 3-tick deadline and the child created a guard and slept until tick 5. When the deadline expired at tick 3, the child emitted `audit:drop-child` once, and after joining, the parent printed `timeout`. A subsequent wait by the parent advanced the clock to tick 5 with no further output from the child. [Salus Source](../../examples/timeout.sal) · [Command and Expected Output](../usage.md#reproducing-timeouts-with-the-virtual-clock)

On a separate build that delivered cancellation only to the scope owner, the child woke at tick 5 and printed `late`, failing the test. Changing the parent's final wait to 4 ticks kept audit and stdout identical, yet the verification script caught the final tick difference. Including timeout, 14 of 16 preregistered cases were verified on the C++ prototype. [G2 Observation Tests](../../tests/g2/test_prototype.py) · [Verification Script Tests](../../tests/verify/test_verify.py)

Two parallel Claude Code `claude-opus-5-5` calls for type/syntax checking and scheduler unit implementation took 3m 18s and 4m 49s, totaling 856,588 input tokens (28 standard, 135,321 cache write, 721,239 cache read) and 51,461 output tokens. Integration and testing were separate.

## SeqCst Store/Load Ordering and Return Values

On 2026-11-18, `atomic-before` and `atomic-after` were executed with the same source: writer and reader share an `AtomicI32` initialized to 0; the reader sends its single loaded value over a channel to the parent, which returns it from `main`. Both runs had empty stdout and audit logs and exit code 0. [Salus Source](../../examples/atomic.sal) · [How to Run](../usage.md#checking-return-values-of-atomic-loads)

| Case | Order Observed in Execution Trace | Return Value Read via `--trace-result` |
|---|---|---|
| `atomic-before` | Task 1 stored 1, then task 2 loaded it. | `i32:1` |
| `atomic-after` | Task 2 loaded first, then task 1 stored 1. | `i32:0` |

A separate build modified to always enqueue new children at the back returned 1 in both runs and failed `atomic-after`. The public verification script also failed both cases if the loaded value had 1 added before returning, even with matching operation order. Both branch cases likewise verify that `main` returns `sign`'s return value directly, comparing stdout and return values separately. [Return Value & Effect Tests](../../tests/g2/test_prototype.py) · [Verification Script Tests](../../tests/verify/test_verify.py)

All **16 preregistered cases** were executed on the C++ prototype and compared against expected effects and results. Formal G2 verdicts still require running the same inputs and schedules on both MIR and native engines and comparing observation points, effects, and return values or panics. [Preregistered Plan](../../review/g2-coverage/plan.json) · [Conditions for Moving to Formal Testing](#conditions-for-moving-to-formal-testing)

The Claude Code `claude-opus-5-5` call for atomic type checking and interpreter unit implementation took 2m 55s, 521,890 input tokens (18 standard, 74,567 cache write, 447,305 cache read), and 15,350 output tokens. Scheduler, CLI, integration fixes, and verification were separate.

## Serial Cases Measured on MIR and Native

On 2026-11-18 on macOS arm64, Salus sources passing shared type checking were lowered to typed MIR. The MIR interpreter executed frame slots and instructions, while the native path optimized LLVM IR generated from the same MIR with Clang into standalone binaries. [MIR Instruction Definitions](../../compiler/prototype/mir.hpp) · [Running Both Engines](../usage.md#running-the-same-source-on-mir-and-native)

| Preregistered Case | Results Observed on Both Engines |
|---|---|
| `argument-order`, `nested-call` | Printed `left → right → 23` and `inner → outer → 7` respectively and returned `unit`. Executed call, arithmetic, and return points, plus binding in the first case. |
| `branch-true`, `branch-false` | Input 1 traversed only the true edge, printed `then`, and returned 1; input 0 traversed only the false edge, printed `else`, and returned −1. |
| `div-zero`, `overflow-add` | Division by zero occurred after printing `first` and `second`; addition overflow occurred before any output. Both halted at line 4, column 18 of their respective sources. |
| `precondition`, `postcondition` | Both panics corresponded to line 4, column 5 of their sources: precondition violation before output, postcondition violation after printing `body`. |

`python3 -IB review/g2-coverage/measure.py` collects program and trace outputs separately, then re-runs on a merged stream to verify ordering up to termination. For each case, both engines' observations are compared individually against preregistered expectations, and points, lines, columns, and ordering are compared between the two runs. The JSON report records SHA-256 hashes of the plan, compiler, input sources, and generated binaries. Inverting an integer comparison in native IR detected a single-engine mismatch; inverting a condition in the input source so both engines produced the same wrong answer detected a dual mismatch. [Measurement Tool](../../review/g2-coverage/measure.py) · [Regression & Mutation Tests](../../tests/g2/test_engines.py)

The initial serial implementation cross-checked 8 of 16 cases across both real engines (compared to 16 on the existing AST prototype). Formal G2 verdicts require all cases, observation point lower bounds, and per-target-platform verification. [Formal Testing Conditions](#conditions-for-moving-to-formal-testing)

Two parallel Claude Code `claude-opus-5-5` calls for MIR interpreter and LLVM generator unit implementations took 1m 18s and 3m 41s, totaling 119,366 input tokens including cache (16 standard, 45,201 cache write, 74,149 cache read) and 34,585 output tokens. Type wiring, MIR lowering, build integration, and verification were separate.

### Fixed-Length Arrays and Linux x86-64 Execution

On 2026-11-18, adding `out-of-bounds` brought real dual-engine cross-checking to **9 of 16 cases**. Passing index 2 to a length-2 array caused both engines to print `before` and record `panic.index` at the opening bracket, emitting `E_RUNTIME` at line 5, column 11 with exit code 1. Shifting only the native location to column 12 failed location checking even though output and panic kind matched. [Case Source](../../review/g2-coverage/sources/out-of-bounds.sal) · [Measurement Tool](../../review/g2-coverage/measure.py)

Across macOS arm64 and Ubuntu 24.04 x86-64 user space, all 9 measured cases matched in source hashes, execution points, output order, and final results. Linux measurements ran x86-64 instructions under Rosetta inside an arm64 VM on Apple Silicon, building the Salus compiler with GCC 13.3 and generating/running x86-64 ELFs with Clang 18.1. Remaining cases at that time were 2 normal/unwind drop cases, 2 channel receive cases, 1 timeout cancel case, and 2 atomic load-ordering cases. [Preregistered Plan](../../review/g2-coverage/plan.json)

Array regression tests check evaluation counts of repeat initializers at lengths 0 and 2,147,483,647, error locations for negative and end indices, returning nested arrays, unit conversion, and protected-value output restrictions. Native lifetime tests read sub-arrays returned from recursive calls across 20 iterations in the same process, verifying that live allocation counts return to baseline each time. [Engine Regression Tests](../../tests/g2/test_engines.py) · [Allocation Checker](../../tests/g2/array_lifetime.cpp)

Two parallel Claude Code `claude-opus-5-5` calls for array unit implementation took 1m 27s and 2m 40s, totaling 115,548 input tokens (16 standard, 49,597 cache write, 65,935 cache read) and 29,012 output tokens. Integration, review, and platform verification were separate.

### Dual-Engine Comparison of Normal and Unwind Drops

On 2026-11-18, adding `drop-normal` and `unwind-assert` brought dual-engine cross-checking to **11 of 16 cases** in the G2 plan. Across macOS arm64 and Ubuntu 24.04 x86-64 user space, input source hashes and all 11 observation records matched (Ubuntu ran the GCC 13.3-built compiler and Clang 18.1-generated x86-64 ELFs under Rosetta on Apple Silicon). Remaining cases at this milestone were 2 channel receive cases, 1 timeout cancel case, and 2 atomic load-ordering cases. [Preregistered Plan](../../review/g2-coverage/plan.json) · [Measurement Command](../usage.md#running-the-same-source-on-mir-and-native)

| Case | Sequence Observed on Both Engines | Exit |
|---|---|---|
| `drop-normal` | After printing `body`, observed `mir.drop.normal` for the guard created at line 11, col 21, then the guard created at line 9, col 17. Each destructor wrote `drop-inner` and `drop-outer` to audit. | Returns `unit`, exit code 0 |
| `unwind-assert` | After printing `body`, observed `panic.assert` at line 13, col 9, followed by `mir.drop.unwind` and each audit entry for the same two guards. | `E_RUNTIME` at initial assertion location, exit code 1 |

A mutated build omitting drop calls in native exception-handling blocks passed normal exit and failed assertion failure due to missing both audit entries despite matching the initial diagnostic. A build performing drops while reporting the point name as normal drop was also caught by the test. A separate lifetime test ran nested structs and shared arrays through 20 normal returns and 20 panics each in the same process, confirming live allocation counts returned to baseline every time. [Regression & Mutation Tests](../../tests/g2/test_engines.py) · [Allocation Checker](../../tests/g2/array_lifetime.cpp)

Two parallel Claude Code `claude-opus-5-5` calls for guard unit implementations in the MIR interpreter and LLVM generator took 3m 15s and 5m 39s, totaling 256,797 input tokens (16 standard, 100,126 cache write, 156,655 cache read) and 63,650 output tokens. Integration, code review, and platform verification were separate.

### Cross-Checking Both Channel Receive Paths from the Same Binary

On 2026-11-18, source hashes and dual-engine observation records matched for **13 of 16 cases** in the G2 plan across macOS arm64 and Ubuntu 24.04 x86-64 user space (x86-64 ELFs run under Rosetta on Apple Silicon). Both channel cases use the same `examples/channel.sal` and the same native binary on a given platform, varying only runtime arguments. Remaining cases were `timeout-cancel`, `atomic-before`, and `atomic-after`. [Measurement Script](../../review/g2-coverage/measure.py) · [Run Commands](../usage.md#verifying-channel-receive-order)

| Case | First Receive at Line 11, Col 27 | Subsequent Observed Behavior |
|---|---|---|
| `channel-ready` · `sender-first` | Child sent and exited first, so parent recorded `task.await-ready`. | Parent received, printed `7` once, and joined. |
| `channel-suspend` · `receiver-first` | Parent recorded `task.await-suspend` on the empty channel. | Child's send woke parent once; parent received, printed `7` once, and joined. |

The measurer compares the first poll result at the receive site and the send/wake/output/join sequence against registered expectations. Both a mutant ignoring native runtime arguments and a mutant shifting the receive location by one column printed `7` and returned `unit`, yet failed measurement. Regression tests cover FIFO wakeup of two blocked senders, panic drop of a waiting guard, and reclamation of array arguments of a child cancelled before starting. [Dual-Engine Regression & Mutation Tests](../../tests/g2/test_engines.py)

Three parallel Claude Code `claude-opus-5-5` calls for task suspend/resume, MIR interpreter, and LLVM generator unit implementations took 2m 52s, 1m 26s, and 2m 45s, totaling 429,600 input tokens (34 standard, 101,699 cache write, 327,867 cache read) and 42,828 output tokens. Integration, code review, and per-platform verification were separate.

### Full 16-Case Measurement Including Virtual Time and Atomics

On November 18–19, 2026, all 16 preregistered cases were executed. Across macOS arm64 and Ubuntu 24.04 x86-64 user space, source hashes and the sequence, locations, and final outcomes observed by both engines matched across all 16 cases (Linux ran the x86-64 compiler and ELF binaries under Rosetta inside an arm64 VM on Apple Silicon). Counting only cases where both engines independently met registered expectations, all 24 points reached their lower bounds. Measurement command: `python3 -IB review/g2-coverage/measure.py`. [Measurement Tool](../../review/g2-coverage/measure.py) · [Preregistered Plan](../../review/g2-coverage/plan.json)

| Case | Behavior Verified in Execution | Final Result |
|---|---|---|
| `timeout-cancel` | Parent set a 3-tick deadline and child waited until tick 5. At tick 3, child woke and dropped its guard normally, emitting `audit:drop-child`. After child exited and joined, parent printed `timeout`. At tick 5, only parent woke. | `unit` |
| `atomic-before` | Task 1 stored 1 at line 4, col 10, then task 2 loaded once at line 8, col 22. | `i32:1` |
| `atomic-after` | Same source and same binary run with `load-first`. Task 2 loaded initial 0, then task 1 stored 1. | `i32:0` |

A native mutant shortening the parent's final sleep by 1 tick produced identical audit and stdout yet failed virtual-time verification. A mutant recording the actual atomic load and then returning a hardcoded 1 preserved `load-first` operation order yet failed return-value verification. Lifetime tests run a program with shared arrays and owned slots across a timed-out call 20 times in one process, verifying live allocation counts return to baseline each time. [Regression & Mutation Tests](../../tests/g2/test_engines.py) · [Timeout Reproduction](../usage.md#reproducing-timeouts-with-the-virtual-clock) · [Load-Order Reproduction](../usage.md#checking-return-values-of-atomic-loads)

These results are a technical rehearsal record for the current 16 cases and coverage lower bounds. Formal G2 verdicts apply roadmap gate conditions including test-suite freeze after separate prior review by `kcenon` and unit-conversion oracle cross-checks. [Formal G2 Conditions](../08-roadmap.md#833-gates)

Three parallel Claude Code `claude-opus-5-5` calls for MIR lowering, LLVM generator, and MIR interpreter unit implementations took 2m 44s, 1m 17s, and 47s, totaling 266,780 input tokens (24 standard, 88,846 cache write, 177,910 cache read) and 27,505 output tokens. Integration, review, and per-platform verification were separate.

### Reproducing All 16 Cases with Native Sanitizers

On 2026-11-19, the same plan was executed with both regular builds and `--sanitize-native` on macOS arm64 and Ubuntu 24.04 x86-64 user space. All four runs satisfied the 16 preregistered cases and all 24 point lower bounds, matching per-case output, panic locations, audit ordering, and schedule records across all four runs (Ubuntu x86-64 ELFs ran under Rosetta on Apple Silicon). [Reproduction Commands](../usage.md#reproducing-unit-conversions-and-native-memory-checks)

The LLVM generator attaches ASan attributes to functions, destructors, and task entry points; compiling the array example to an object file confirmed read/write instrumentation symbols. Clang applies ASan and UBSan to the C++ runtime built as a separate archive, and the measurer verifies the archive's instrumentation symbols and hash. A regression test placing a plain archive at the sanitized archive path fails with an environment error. Sanitizer diagnostics emitted alongside an intended language panic also count as measurement failures. [Measurement Tool](../../review/g2-coverage/measure.py) · [Regression Tests](../../tests/g2/test_engines.py)

Two parallel Claude Code `claude-opus-5-5` calls for the M1 comparator and LLVM function instrumentation took 67.0s and 56.5s, totaling 136,122 input tokens (14 standard, 57,054 cache write, 79,054 cache read) and 10,798 output tokens. Integration, review, and testing on both platforms were separate. [M1 Execution Results](m1-unit-oracle.md#2026-11-19-mir-vs-native-comparison)

In the same Ubuntu environment, enabling ASan and UBSan on the compiler with GCC 13 caused the AST engine to exhaust the 8 MiB host stack while evaluating `count(254)`. Coroutine call/return was refactored to drive the next frame to resume in a loop. Under the same stack size, `count(254)` returned 254, and a case exceeding the 256-level call limit panicked at the original location and dropped guards. A regression test evaluating nested contracts, suspending on a channel receive 32 async calls deep, and resuming at the same point also passed. The Opus call for this fix took 50.0s, 33,556 input tokens (6 standard, 15,612 cache write, 17,938 cache read), and 4,371 output tokens. [Coroutine Execution](../../compiler/prototype/routine.hpp) · [Recursion & Resume Tests](../../tests/g2/test_engines.py)

## 2026-11-19 Coordinate Transforms and Distance Rounding

The representative RAS/LPS transform and distance example was run across AST, MIR, and native; all three emitted `1 g`, `0 mm`, and `accepted`. Regression tests added both transform directions, points passed through arrays and structs, transforms passed to tasks, and normal completion and timeout of async functions returning coordinates. When distance overflows, panic location at `distance` and destructor order are checked even if the return value is unused. [Reproduction Command](../usage.md#aligning-ras-and-lps-to-compute-distance) · [Engine Regression Tests](../../tests/g2/test_engines.py)

Evaluating 729 integer vectors with each axis in 1–9 mm using three-argument `std::hypot` produced 170 differing results between macOS arm64 and Ubuntu 24.04 x86-64 — for example, `(1, 1, 3) mm` yielded adjacent `f64` values on the two platforms. The current distance function clears signs of axis differences and compares the sum of squares against rounding boundaries in integer arithmetic; both platforms return bit pattern `0x400a887293fd6f34` for that example. [Distance Function](../../compiler/prototype/spatial.cpp)

Stdout of 744 distances (the 729 vectors plus zero, subnormals, exponent extremes, and exact halfways) was compared. The test computes midpoints between each output and its adjacent `f64` values using Python `Fraction` to independently check that the exact sum of squares lies in the rounding interval. On both macOS and Ubuntu, the SHA-256 of all 744 lines was `0b5c1d9b611c960550a182ccc146420b1ccec4e649f961ac88ce97bc89c698ee` (Ubuntu x86-64 ELFs ran under Rosetta on Apple Silicon). These distance tests are tracked separately from the preregistered 16 G2 cases and 24 points.

```sh
make -C compiler/prototype all sanitized-runtime
python3 -IB tests/g2/test_engines.py compiler/prototype/build/salus --sanitize-native DualEngines.test_spatial_distances_round_to_the_nearest_even_binary64
```

Claude Code `claude-opus-5-5` calls for MIR lowering, MIR interpreter, LLVM generation, and the distance function took 80.3s, 50.2s, 91.1s, and 70.5s respectively (first three in parallel), totaling 455,039 input tokens (38 standard, 118,290 cache write, 336,711 cache read) and 24,421 output tokens. Integration, review, build, and testing were separate.

## 2026-11-19 String Interpolation and Value Lifetimes

<!-- doccheck-allow-start: hangul -->
Previously, `f"안녕, {name}!"` from the syntax guide halted with `E_MIR` in MIR execution and native build. Running the same source across AST, MIR, and LLVM native confirmed stdout `안녕, Salus!`. Returning interpolated strings from functions, storing them in arrays and structs, and joining or cancelling tasks that capture strings were also tested. [How to Run the Example](../usage.md#printing-interpolated-strings-across-all-three-executors)
<!-- doccheck-allow-end: hangul -->

Regression tests compare unit/coordinate formatting, Korean text, nested interpolation, NUL bytes, and audit-log escaping against independent expectations. A test interpolating 512 expressions verifies order and output bytes. If an earlier hole returns from the function, panics, or is cancelled by a virtual-clock timeout, no audit entry from later holes may appear. Programs interpolating protected values must emit `E_PHI` at the same location across all entry points. [Engine Regression Tests](../../tests/g2/test_engines.py)

Native binaries store string literals read-only and manage references to dynamically created strings across frames, aggregates, and task arguments. Normal return, panic, and cancellation were each repeated 20 times in the same process, comparing live allocations before and after each run. A control run omitting ref-release in LLVM IR for a string-only panic failed on the first iteration, whereas the original passed all 20 iterations confirming the same panic location. [Native String Implementation](../../compiler/prototype/native_text.cpp) · [Allocation Counter](../../tests/g2/array_lifetime.cpp)

```sh
make -C compiler/prototype all sanitized-runtime
python3 -IB tests/g2/test_engines.py compiler/prototype/build/salus --sanitize-native DualEngines.test_text_only_panic_releases_every_dynamic_string DualEngines.test_interpolation_resumes_a_hole_and_skips_later_holes_on_timeout
```

Three parallel Claude Code `claude-opus-5-5` calls for MIR lowering/execution, native string runtime, and LLVM generation took 119.1s, 99.1s, and 293.8s, totaling 1,089,878 input tokens (60 standard, 124,967 cache write, 964,851 cache read) and 44,271 output tokens. Integration, code review, and testing were separate. String regressions are tracked separately from the preregistered 16 G2 cases and 24 points.

## Project Verification and G2 Measurement

`verify` in `.salproj` cross-checks AST, MIR, and native outputs of user-selected tests. Lower bounds for the preregistered 16 cases and 24 points are computed by `review/g2-coverage/measure.py` from per-case source locations and observations in the plan. When handing off either result, record the command, baseline commit, and whether native sanitizers were enabled. [Dual-Engine Measurement Commands](../usage.md#reproducing-unit-conversions-and-native-memory-checks)

## Per-File Hits in Programs Linking Local Modules

`--trace-mir` hits for multi-file programs are verified separately rather than included in the preregistered 16 cases and 24 points; `measure.py`'s single-file regex, cases, and report format remain unchanged. `review/g2-coverage/linked.py` copies the three cases in `linked/` into a temporary directory whose name contains quotes, backslashes, colons, spaces, and Hangul, and runs them on the MIR VM and native binary. Every hit line is parsed strictly as JSON, checking that file indices match linked-order paths and that points, paths, lines, columns, and output/audit/task event ordering match recorded expectations. Output is split strictly on LF, and temporary directory names also include U+0085, U+2028, and U+2029 (which `str.splitlines()` treats as line breaks). Native binaries are executed after moving the source directory. A case counts as matching only when both the MIR VM and native binary actually ran; if build reported success without producing an executable binary, or if either engine's record is missing or malformed, it fails regardless of output comparison. Passing `--sanitize-native` links all three native builds against the ASan/UBSan runtime (`make sanitized-runtime`), and sanitizer mode of engine tests invokes the checker with this option. Exit code 0 (`linked-match`) when all cases match, 1 on mismatch, 2 on tool error.

| Case | Verified Behavior |
|---|---|
| `app` | Additions at line 5, col 18 in the entry source (0), `ward/left.sal` (1), and `ward/right.sal` (3) are distinguished solely by file. `mir.drop.normal` of a value created in left, passed through right, and dropped in app reports left's creation site. |
| `unwind` | After `panic.assert` in right, verifies `mir.drop.unwind` of the value created in left, `mir.return` of the destructor body, and diagnostic order in the panicking file. |
| `tasks` | Scheduler-selected deadline, sleep, cancel, and atomic store reside in `care/clock.sal`, while atomic load is in the entry source; file indices match `linked.sources` from `--explore-schedules`. |

Engine tests verify that this checker reports failures for sources swapping only the owning file (`left::make`↔`right::make`), sources swapping import order, records swapping two file paths, a compiler reporting build success without producing a runnable binary, and missing or malformed engine records. [Checker](../../review/g2-coverage/linked.py) · [Engine Tests](../../tests/g2/test_engines.py)

```sh
python3 -IB review/g2-coverage/linked.py
```

## 2026-11-24 Linux x86-64 Reproduction on QEMU

All 447 tracked files in the container were byte-compared against the Git archive of commit `c8640104d8873f548749dcfab9d6ea60feb6ac2f`. An Ubuntu 24.04.5 LTS `linux/amd64` container ran under QEMU 7.0.0 user mode inside a Colima aarch64 VM on Apple Silicon, reporting `Linux x86_64`. Tools: GCC 13.3.0, Clang 18.1.3, Python 3.12.3, GNU Make 4.3. Salus was built with GCC `-O1` (`-j2`), the regular runtime with the Makefile default `-O2`, and Clang compiled and linked Salus-emitted LLVM IR into ELFs.

The regular build satisfied **16/16** registered cases and **24/24** observation point lower bounds. Both unit harness tests also passed, including 10 rows checking `TakeField`/`TakeElement`, borrow/copy, and drop order. Preserving the measurer's temporary artifacts, `file` and `readelf -h` confirmed Salus and all 14 native binaries were ELF64 x86-64, linking all 14 hashes to the 16 JSON observations (each of the channel and atomic schedule pairs shares one binary). [Measurer](../../review/g2-coverage/measure.py) · [Unit Tests](../../tests/unit/frontend.cpp)

| Artifact | SHA-256 at Execution Time |
|---|---|
| `review/g2-coverage/plan.json` | `64a2f9ec1ab15fb4cea28c39f47e5d5ba83071c165a70e8a6bc11575eef63909` |
| `compiler/prototype/build/salus` | `630874ff93f87099dc9e9bbda0b3ae68a742449a48cdce15ecba31f11be305fc` |
| `libsalus_rt.a` | `897353643d52586f17b0eaed52b50f61b0d5a037ce6c038947f9a2432e2f9c1a` |
| `timeout.out` | `45637cd106e56277b323fd380a14544f8ab4a74b8d6a9e315e38c64e99f2281e` |
| Regular measurement JSON | `058800470cb3af901d7afa3c5b63115bd6f891a1d5f4d1d547b9ef5d5d04aeee` |
| GCC sanitized runtime `libsalus_rt_sanitized.a` | `ded47cb92a9846769310a3197d3a3424c2ef6f0678c52073fb5f33a5c8e1bdcc` |

Run from the repository root of a container prepared with the same source and tool versions. The raw JSON contains per-case source/binary hashes and both engines' records; the hashes above belong to that run's artifacts. In an independent re-run, source hashes, observations, and lower bounds matched, while hashes of the 14 native ELFs differed due to embedded temporary paths. [Measurement JSON](../../review/g2-coverage/evidence/c864010-linux-x86-64/normal.json) · [ELF Cross-Check](../../review/g2-coverage/evidence/c864010-linux-x86-64/normal-elf.txt) · [Unit Harness Log](../../review/g2-coverage/evidence/c864010-linux-x86-64/unit.txt) Independent human review and formal freeze follow the procedure in [G0 Review Materials](g0-review.md).

```sh
make -C compiler/prototype -j2 CXX=g++ CXXFLAGS=-O1
python3 -IB review/g2-coverage/measure.py > g2-linux-x86-64.json
CXX=g++ CXXFLAGS=-O1 python3 -IB tests/unit/test_frontend.py compiler/prototype/build/salus
file compiler/prototype/build/salus
readelf -h compiler/prototype/build/salus
```

On the baseline revision, the default Clang sanitized runtime build failed to compile due to an incomplete `PatternField` type in `syntax.hpp`. Building with `make -C compiler/prototype -j1 CXX=g++ CXXFLAGS=-O1 SALUS_RT_CXX=g++ sanitized-runtime` produced all 21 objects with GCC 13.3.0. Running `python3 -IB review/g2-coverage/measure.py --sanitize-native` with default sanitizer options generated binaries, but all 16 native runs terminated with status `-9` without final observations: the VM kernel killed the processes for out-of-memory (0/16 matched, all 24 lower bounds unmet; VM had 3.8 GiB RAM, no swap, and another compilation running concurrently). [Sanitized Attempt JSON](../../review/g2-coverage/evidence/c864010-linux-x86-64/sanitized.json) · [VM Kernel OOM Log](../../review/g2-coverage/evidence/c864010-linux-x86-64/sanitized-oom.txt)

### Recursive Pattern Header Fix Revision

In a separate source tree in the same Linux environment, a new unit test failed on baseline Clang 18.1.3 and passed after fixing vector initialization for recursive `Pattern` (checking aggregate shape and basic/nested pattern construction). On the fixed tree, `make -C compiler/prototype -j3 CXX=g++ CXXFLAGS=-O1 all sanitized-runtime` succeeded with all 21 sanitized runtime objects built by default Clang 18.1.3. Dual-engine measurement on the regular build satisfied 16/16 and 24/24, and all 3 frontend harness tests (including the new check) passed. [Unit Harness](../../tests/unit/test_frontend.py) · [Verified Changed-File Hashes](../../review/g2-coverage/evidence/pattern-header-fix-linux-x86-64/changed-source.sha256)

After other builds finished with 3519 MiB free RAM, running the sanitized x86-64 ELF of registered case `argument-order` standalone with default sanitizer options exited `-9` with no output and incremented the container's `oom_kill` counter from 32 to 33. Sanitized execution on the fixed revision stopped at this case. [Standalone Run Observation](../../review/g2-coverage/evidence/pattern-header-fix-linux-x86-64/sanitized-smoke.json)

### 2026-12-10 Linux x86-64 CI Re-Verification (Issues #13, #19)

On a GitHub Actions `ubuntu-latest` Linux x86-64 runner with ample memory (16,366,632 KiB; `.github/workflows/linux-x86-64-g2.yml`, run `48285360398`), both regular and sanitized builds were executed in full at the exact same commit `e6a359b73f98406d8c603bf03cc99f4c38480786`.

| Item | Value |
| --- | --- |
| Baseline commit | `e6a359b73f98406d8c603bf03cc99f4c38480786` |
| Host / kernel / memory | `x86_64`, Linux `7.0.0-1020-azure`, `16366632 KiB` (~15.6 GiB) |
| Compiler / Python | `Ubuntu clang version 21.1.8 (6ubuntu1)`, `Python 3.14.4` |
| Sanitizer options | LLVM `-fsanitize=address` + runtime ASan/UBSan (`["address", "undefined"]`) |
| Regular ELF (`normal.json`) | `status=scalar-match`, `16/16` cases matched, `24/24` observation point lower bounds met, `unmeasured=[]`, `floor_failures=[]` |
| Sanitized ELF (`sanitized.json`, `ANO-004`) | `status=scalar-match`, `16/16` cases matched, `24/24` observation point lower bounds met, `unmeasured=[]`, `floor_failures=[]`, `0` sanitizer errors |
| Independent UCUM oracle (`unit-oracle-398.json`, `#19`) | `status=pass`, `398/398` (`convert=88`, `dimension=302`, `precision=3`, `absolute-required=5`), `mir=398`, `native=398`, `failures=[]` |
| Raw evidence | [env.txt](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/env.txt) · [normal.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/normal.json) · [sanitized.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/sanitized.json) · [unit-oracle-398.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/unit-oracle-398.json) |
| Contract verification test | `python3 -IB tests/g2/test_g2_evidence_contract.py -v` |

The OOM termination in the 3.5 GiB QEMU container (`ANO-004`) did not reproduce in a formal Linux x86-64 environment with sufficient memory; all 16 cases (`argument-order`, `nested-call`, `branch-true`, `branch-false`, `drop-normal`, `div-zero`, `out-of-bounds`, `overflow-add`, `precondition`, `postcondition`, `unwind-assert`, `channel-ready`, `channel-suspend`, `timeout-cancel`, `atomic-before`, `atomic-after`) and all 24 observation points passed.
