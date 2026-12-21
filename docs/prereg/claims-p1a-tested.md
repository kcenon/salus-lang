# Claims Tested in P1a

> **Language**: **English** | [한국어](claims-p1a-tested.ko.md)

On 2026-11-26, eight guarantees from the Claims Registry were tested on the prototype and promoted to "tested". CL-08 was reverted once after a counterexample emerged during cross-review, and then promoted again after fixing the toolchain. The toolchain source for testing the first seven matches `f8a1582`, and the additional cases for CL-08 and CL-32 were tested on `32f4230`, which fixed two discrepancies. The environment is macOS arm64. [Claims Registry](../../spec/claims.md) · [Promotion Rules](../08-roadmap.md#claim-ledger) · [Test Suite](../../tests/claims/README.md)

## Verdicts

In the registry, "tested" means there are tests including negative and boundary cases, expectations were derived independently of implementation output, and those tests pass. Initially, targets were restricted to claims whose "testable phase" was solely P1a and whose tests listed under "verification means" could be executed on the current prototype. That phase restriction was changed on 2026-11-30 (see [2026-11-30](#2026-11-30-claims-promoted-after-revising-verdict-criteria) below).

| Claim | Verdict | Scope and Rationale |
|---|---|---|
| CL-03 Quantities of different dimensions | Tested | Addition, subtraction, comparison, and assignment within the prototype's unit set |
| CL-19 No null/exceptions, exhaustive `match` | Tested | Exhaustiveness for supported pattern types. For null and exceptions: absence of those tokens in the design grammar, rejection of representative spellings, inability to assign or compute with `Option` as a bare value, and rejection of `match` omitting `Err` on `Result`. Rejection of using `Result` directly in a value position was not tested |
| CL-27 Temperatures with different origins | Tested | `f64` quantities. `f32` temperature points cannot even compute point − point (see "Discrepancies Found" below) |
| CL-31 Moves and borrows | Tested | Scope of the first-pass borrow checker |
| CL-32 Numeric conversions | Tested | Rejection of implicit conversions, rejection of tested potentially lossy type pairs (`i64→i32`, `i32→u8`, `u32↔i32`, `i64→f64`, `i32→f32`, `u32→f32`, `f64→i32`, `f64→f32`), and acceptance of tested lossless type pairs (`i32→i64`, `i32→f64`, `u32→f64`, `u8→i32`, `u8→u16`, `f32→f64`, `u8→f32`, `u16→f32`) |
| CL-41 Module boundaries | Tested | Local modules and re-exports |
| CL-62 Execute only checked programs | Tested | Static blocking in `check`, `run` (AST, MIR), and `build`. Default `run` executes the checked AST, and `--engine mir` executes MIR |
| CL-08 Discarded `Result` and futures | Tested | Discarding a **whole** `Result` or owned future in statements and declarations. A named binding is considered used if read on at least one branch. Values stored in a local `var` must be read on all paths before being overwritten, and the last assigned value must also be read before leaving the scope that declared the `var` (including via `return`, `break`, or `continue`; 2026-12-06, ANO-010). Out of scope: values inside tuples, fields, or `Option`; unused parameters; paths exiting via `?` propagation or panic; an initial value from a declaration not being read on an exit path; moving into a `move` closure without calling it; `var` across REPL cells; and whether a failure was handled after reading. Because safety-class profiles do not exist yet, "all safety classes" was not tested either |
| CL-07 No data races | Kept design-only (Send/Sync cases added) | On 2026-12-06, static `Send`/`Sync` checking at native worker (`spawn_parallel`) boundaries and 6 UI cases were added to `OBSERVED` (see [2026-12-06: CL-07 Send/Sync Checks](#2026-12-06-cl-07-sendsync-checks) below). Registry promotion awaits cross-review and owner confirmation; `Mutex<T>`, `RwLock<T>`, `RefCell<T>`, user `unsafe concept Send/Sync`, and auxiliary TSan instrumentation remain |
| CL-12 Range types and code systems | Kept design-only (deserialization cases added) | In addition to bounds and mixing rejections (HZ-P0-11), on 2026-12-06 external string deserialization (`from_str`) boundary cases for integer range types were added to `OBSERVED` (see [2026-12-06: CL-12 Deserialization Path](#2026-12-06-cl-12-deserialization-path) below). Registry promotion awaits cross-review and owner confirmation; `f32` `from_str`, `f64`-based range types, and struct/protocol parser paths remain |
| CL-04, CL-34, CL-36, CL-37, etc. | Kept design-only | The P1a rule portions work, but their testable phases extend to P2, P3, and P3b |
| CL-11, CL-35, CL-70 | Tested on 2026-11-30 | Kept design-only on 11-26 for the same reason as the row above. Cases were added on 2026-11-27 without changing status (see [2026-11-27](#2026-11-27-claims-with-cases-added-but-not-promoted) below), and promoted on 2026-11-30 under the revised criteria (see [2026-11-30](#2026-11-30-claims-promoted-after-revising-verdict-criteria) below) |

## What the Cases Discriminate

Case count is not evidence. Every case must catch a defect that would be missed without it, and that rationale is recorded in each case's `// rule:` line. Cases that merely repeated the same check path with different syntax were removed.

| Claim | Defects Caught by Reject Cases | Defects Caught by Accept Cases |
|---|---|---|
| CL-03 | Per-operator omissions (addition, subtraction, comparison). Adding a unitless number to a quantity. Units with different exponents (area vs. length). Assignment that fails to compute the unit produced by division. Separate path for integer quantities. Per-entry-point omissions in assignment (declaration, reassignment, argument, return, field) | Blanket rejection of quantity operations. Computing the wrong result unit. Treating different spellings of the same unit (`kg/m2`, `kg/m/m`) as distinct. Value of explicit scale conversion |
| CL-19 | Per-type exhaustiveness omissions (`bool`, enum, string, `Option`, `Result`). Missing a single value at a range boundary (`..0` and `1..=`). Listing all variants while omitting a payload value. Counting a guarded arm as exhaustive. `null` syntax and `throw` statements. Putting an absent value into a reference. Assigning or computing with an optional value as a bare value | Treating two ranges covering all of `i32` without a wildcard as non-exhaustive. Treating exhaustive payload enumeration as non-exhaustive. Swapping present vs. absent behavior of `??` |
| CL-27 | Point + point (both Celsius with identical scale, so this is the sole rejection reason). Point × scalar. Point as divisor. Rate of change formed from a point. `K as Cel`. Converting a difference back to a point via `as`. `[degR] as [degF]` | Result unit of point − point (`K` for Celsius, `[degR]` for Fahrenheit). Point ± difference. Sum of differences and rates of change. Explicit point conversion values. Absolute temperature conversion values |
| CL-31 | Use after move. Use after move in only one branch (`then` branch; `else` branch and later `match` arm added 2026-11-27). Returning a reference to a local owner (`&local` directly, or via a binding). Mutation during iteration. Receiver aliasing. Move while borrowed. `Option` comparison of an array element field, moving an array during index evaluation, and moving a field in a field chain inside a temporary with a destructor (added 2026-11-28) | Treating copy values as moves. Blocking moves of the same owner after a borrowing block ends. Treating simultaneous borrows of disjoint fields as aliasing. Double-dropping or leaking moved values (verified via audit lines) |
| CL-32 | Unannotated conversions (widening, int→float, mixed arithmetic). Rejecting lossy type pairs **even when the current value fits** (`i64(1) as i32`, `i64(1) as f64`). Same-width signedness conversion in both directions. Exceeding significand width (`i32 as f32`). Float→int, float narrowing | Rejecting lossless widening. `try_from` rejecting `u8` endpoints 0 and 255 or accepting −1 and 256 |
| CL-41 | Calling private functions. Reading private fields. External construction of structs with private fields. Assigning distinct types with identical shape. Returning private types. Extracting private payload values via patterns | Blocking passing public values. Treating re-export paths and direct paths as different types. Rejecting unused public declarations or payloads discarded with `_` |
| CL-08 | Standalone statement discard (`Result`, `Result<void>` overlapping implicit `Ok(())`). Missing `?` on `.await;` (the hazard cited in the design doc). Unawaited async calls and owned futures. Named `Result` and owned future bindings never read. Exempting underscore-prefixed names. Counting reads by name alone and missing shadowed outer bindings. Attaching the check only to simple declarations (or-name patterns, irrefutable `let … else`). Alternative discard spellings (`var _ \| _`). Reassigning an unread `var` (repro of issue #14), overwriting after reading on only one branch (bug of applying declaration-level "read on any branch counts as used" to reassignment), ignoring loop back-edges, ignoring the last assigned value, attaching reassignment checks only to `Result` (owned futures created by the same closure), checking the last value only at fallthrough end (`return Ok(());`, `continue` in loop body), checking the last value only at function body end (`var` declared in loop body) | Rejecting read bindings (`match` later, read on one branch, `.await` on a bound future, read or-name pattern). Treating variant-splitting `let Ok(…) = … else` as discard. `?` failing to propagate failure to the caller. Rejecting statement calls returning non-`Result` values. Rejecting reassignment after handling (handled on both branches, after `let _ =` discard, reassignment reading the previous value on RHS, loop that reads and reassigns, awaited future, `return` after handling, retry loop reassigning an outer `var` in the body and reading it after `break`). Treating `break` as exiting a `var` declared outside the loop and blocking retry loops. Treating `?` propagation as an explicit exit and blocking code with another expression's `?` between reassignment and read. Failing to propagate a reassigned value's failure to the caller |
| CL-62 | A toolchain that checks lazily during execution (errors in uncalled functions, move-check errors running separately from type checking, errors in merely imported modules) | Blocking all execution. Failing to distinguish runtime errors from static rejections (check passes, prior output is printed, then halts at that line) |

The `else`-branch and later-`match`-arm cases for CL-31 were added during source mutation testing on 2026-11-27, because a mutant that discarded the second branch's move state during branch merge (deleting `into.insert(…)` in `merge` of `ownership.cpp`) passed all existing cases. Both cases were verified to pass on the original and fail on that mutant. On 2026-11-28, three more cases were added while reviewing unprocessed survivors from Measurement 1: `reject-compare-option-of-indexed-element` (RHS moves the array during `Option` comparison of an array element field), `reject-index-moves-array` (index expression moves the array while indexing an element field), and `reject-move-field-inside-destructor-temporary` (moving a field in a field chain inside a temporary with a destructor). Because mutants deleting the loop-advance statement when stripping projections or climbing field chains make the toolchain non-terminating, they were placed in this suite (which has a per-case time limit) rather than the unit test table. Claim status was not changed. [Mutation Testing Baseline](toolchain-quality.md#mutation-testing)

Direct assignment of same-named types and payload construction/destructuring for CL-41 are also covered by an existing regression test. [Module Boundary Regression](../../tests/prototype/test_cli.py) (`test_nominal_module_boundaries_reject_private_types_fields_and_mismatches_before_output`)

CL-27's verification means includes conversion cross-checks against an independent oracle. This is handled by the M1 unit oracle, which compares values and units against exact rationals computed independently from UCUM definitions. [Unit Oracle](m1-unit-oracle.md#temperature-conversions-and-rounding)

## What the Tests Verify

- **Reject cases**: The diagnostic list from `check --max-errors 20` matches the single annotated file, line, and diagnostic ID (even duplicate emission of the same diagnostic fails). `run` on both AST and MIR exits with the **same static diagnostic** and empty stdout. `build` emits the same diagnostic and produces no binary.
- **Accept cases**: `check` passes with no output, and stdout of AST, MIR, and native matches expectations. Cases listing audit lines also check `audit:` lines on stderr.
- **Runtime error cases**: `check` passes, and all three engines emit prior output followed by `E_RUNTIME` at the annotated line with exit code 1.
- **Grammar**: Terminal symbols of the design grammar contain no `null`, `throw`, `try`, `catch`, etc. This catches only the introduction of those tokens.

Test sensitivity itself is checked by mutation tests: copies with a single altered expectation or source line, plus fake wrapper binaries around the toolchain (failing after entering the program, emitting duplicate diagnostics, swallowing a runtime panic and exiting normally) must fail the corresponding cases. [Mutation Tests](../../tests/claims/test_claims_harness.py)

## How Expectations Were Derived Independently of the Implementation

- Diagnostic IDs for reject cases were determined from the category of violated rule, and line numbers from the statement where the violation occurs (`match` uses the `match` keyword line). Columns and English wording are not compared.
- Accept cases **do not rely on display formatting.** Programs compare values against hand-computed expectations internally and print `true`/`false`, or print only integers and fixed strings. For example, `500 mL ÷ 4 h` is checked via `rate == 125.0[mL/h]`.
- Cases and expectations were written before running. Both the first batch and the second batch after cross-review matched expectations on the first run — though many cases added in the second batch had been run exploratorily in a temporary directory beforehand.
- Before writing cases, one conversion example was run to verify syntax accepted by the prototype. Because the test author had seen this prototype's diagnostics several times earlier that day while editing the user guide, authoring was not blind, though it was a separate session from the prototype implementation.
- The same diagnostic ID can arise from different causes — for example, an unawaited async call and a discarded owned future both emit `E_TYPE` via different check paths. Tests check only ID and line.

## Cross-Review

Codex Astra in a separate session reviewed the first batch. Review criteria were not case count, but discriminatory power, missing boundaries, alignment with claims, independence of expectations, and validity of promotion.

| Finding | Severity | Resolution |
|---|---|---|
| CL-08: Binding a failing `Result` with `let pending = store();` and not using it lets the outer function succeed | Blocker | Reproduced. Reverted promotion and filed ANO-006. Later fixed in the toolchain and re-promoted (see "Toolchain Fixes" below) |
| CL-62: Tests checked only `run` exit code and empty output, so failing after entering the program still passed | Blocker | Fixed to also compare engine diagnostics; verified with a fake-toolchain mutant |
| CL-08: Missing `.await;` without `?` (the hazard cited in the design doc) was absent | Major | Added a reject case and an accept case where adding `?` delivers `Err` to the caller |
| CL-19: Absence of syntax and safety of values are distinct observations | Major | Narrowed scope wording; added cases for passing `None` to a reference, plus payload and range boundaries |
| CL-27: Mixed-scale temperature point case is also rejected for scale mismatch; `f32` temperature points cannot even do point − point | Major | Removed mixed case and kept same-scale point + point; narrowed scope to `f64` |
| CL-31: Accept cases did not actually verify what they claimed (move after borrow of same owner, single drop) | Major | Rewrote cases and added audit-line checks; added simultaneous disjoint-field borrows |
| CL-31: The limitation statement "no syntax" was inaccurate | Major | Split into three cases under "Scope" below |
| CL-32: Rejects exactly representable conversions like `u8 as f32` | Major | Does not break the claim, but diverges from the design rule. Filed ANO-005 and listed accepted type pairs explicitly; added cases rejecting lossy pairs even when the value fits |
| CL-41: No payload-exposure case, and existing regression test was not linked as evidence | Major | Added the case and linked the existing test |
| Comparing diagnostics as a set misses duplicates; accept cases relied on output formatting | Minor | Changed to list comparison; switched accept cases to value comparisons |

The reviewer confirmed that keeping CL-07 and CL-12 as design-only was appropriate.

After fixes, the same reviewer re-checked only the items above. All blockers and majors were judged resolved with no new blockers or majors. Two minor scope overstatements remained (the `Result` description in CL-19 and "all rejections" in CL-32), and both the verdict table and registry wording were corrected. Re-verification concluded with this single pass.

## Toolchain Fixes

Two of the discrepancies found were fixed in the toolchain per the project owner's decision. Codex Sol handled implementation, Codex Astra handled cross-verification, and claim cases were authored with expectations derived independently from the contract.

| Decision | Contract | Outcome |
|---|---|---|
| For CL-08, widen the implementation rather than narrowing the claim text | Binding a whole `Result` or owned future to a name in a declaration without reading it yields `E_TYPE`; the sole intentional discard form is `let _ = expr;` | First implementation blocked only simple `let name =`. Cross-verification found that receiving the same value via or-patterns (`let r \| r =`, `var _ \| _ =`) or irrefutable `let … else` still produced `success` (blocker), and found a regression rejecting bindings read in a subsequent cell of the default REPL (major). Both were judged resolved in targeted re-verification after rework |
| Allow integer→float `as` whenever no value can lose precision | Allowed when every value of the source integer type is exactly representable in the target; decided by type pair, not value (`u8`·`u16` to `f32`; `u8`·`u16`·`u32`·`i32` to `f64`) | Regular expressions passed on the first implementation. Constant initializers rejecting `as f64` differently from regular expressions (a pre-existing limitation) were aligned during rework |

One flawed premise surfaced while authoring claim cases: the shadowed-binding case was initially written with two `let outcome` declarations in the same scope, which Salus forbids with `E_NAME`. Because the case's premise rather than the toolchain was wrong, it was rewritten to shadow in an inner block.

Boundaries remaining for CL-08 are as follows. Unspecialized generic method bodies are not checked (they are checked when called and specialized). This boundary narrowed with the ANO-008 fix on 2026-11-29: an unread `Result` bound in an uncalled method independently of `T` now emits `E_TYPE` at the definition site, while uncalled `F: Fn` callback methods and bodies whose validity depends on `T` are still checked only upon specialization. A type-annotated `let _: Result<…> = expr;` is not accepted as a discard form. Top-level cell bindings in the default REPL can be read in subsequent cells and are not flagged as unused.

On 2026-12-06, issue #14 (ANO-010) narrowed the `var` reassignment boundary. A `Result` or owned future stored in a local `var` must be read on all paths before being overwritten, and the last assigned value must also be read before leaving the scope that declared the `var`. Scope exits include fallthrough end and explicit exits (`return` checks all `var`s of the function; `break` and `continue` check `var`s declared in that loop body). The initial fix checked only fallthrough end; cross-verification found that `pending = store(300); return Ok(());` and `continue` in a loop body still dropped failures, and it was widened the same day. This rule is strictly safer than the existing declaration-level rule ("read on any branch counts as used"), which was left intact — a `let` read on only one branch still passes. Because the check rides on flow-sensitive move checking, it follows branch merges, loop back-edges, and timeout-body cancellation paths in the same way. Remaining boundaries: paths exiting via `?` propagation or panic are not checked (they report failure on exit, and checking them would reject common code like `pending = f(); let x = g()?; pending?;`); an initial value from a declaration not being read on an exit path remains a limitation of the declaration-level rule; `Result` inside tuples, struct fields, `Option`, `Vec`, and parameters are not checked; reassigning a top-level `var` across cells in the default REPL is not checked; regular closures cannot capture outer `var`s (`E_BORROW`), and moving into a `move` closure counts as a read so failing to call the closure can lose a failure; if any other type error occurs anywhere in the same body (even in a statement after the reassignment), reassignments in that body are not judged until that error is fixed (unlike `E_MOVE`, which is still reported for earlier statements). For the 9 new cases (8 reject, 1 accept), all 8 reject cases were confirmed to fail on the pre-fix toolchain (`6540fad`). The two explicit-exit cases (`return`, `continue`) were also confirmed to pass checking (and thus fail the test) on the initial fallthrough-only fix. The cases were also run against single-part mutated toolchains: omitting unread values from loop fixpoint comparison failed only the loop case; changing branch merge to "read on either branch counts as read" failed the one-branch and loop cases; disabling the last-value check failed only the last-value case; restricting reassignment checks to `Result` failed only the owned-future case; not recording reads failed only the accept case; disabling `return` checks failed only the `return` case; disabling `break`/`continue` checks failed only the `continue` case; checking last values only at function end failed only the inner-scope case; treating `?` as an exit failed only the accept case; and having `break`/`continue` check all function `var`s failed only the accept case (retry loop). The timeout-body cancellation path was given one row in the `ownership` table of `tests/unit/frontend.cpp`, confirming that a toolchain omitting unread values at suspension points from cancellation merges lets that input pass.

## Discrepancies Found

Three discrepancies between design rules and the prototype surfaced during test authoring and review; the fourth row was added on 2026-12-06 via issue #14.

| Discrepancy | Rule | Prototype | Resolution |
|---|---|---|---|
| Bound but unused `Result` and owned futures | CL-08: "discarding without using does not compile" | `let pending = store();` without using `pending` passes, and failure ends as success | ANO-006. Fixed in `32f4230` |
| `var` reassignment overwriting an unread `Result` | CL-08: "discarding without using does not compile" | `var pending = store(300); pending = store(7); pending?;` passes and the first failure vanishes, ending in `success` (`6540fad`) | ANO-010. Fixed on 2026-12-06 |
| Exactly representable int→`f32` conversion | [02 §2.3](../02-syntax.md#23-bindings-and-primitive-types): lossless numeric conversions use `as` | Rejects `u8 as f32` and `u16 as f32` with `cannot cast … without losing values` | ANO-005. Fixed in `32f4230` |
| Operations on `f32` temperature points | 03 §3.5: point − point is a difference | Rejects `f32[Cel]` point − point with `arithmetic on f32 temperature points is not supported` | Unimplemented. Scoped CL-27 to `f64` |

## What This "Tested" Status Means

- **Limited to prototype support.** Borrowing in CL-31 was tested on the first-pass checker. Passing a borrow to a task (`s.spawn(read(&owner))`) has syntax and is statically forbidden. General struct `&mut S` references have no syntax. Directly awaited async `&self` is supported but was not tested in this suite. CL-19 does not cover exhaustiveness of unimplemented patterns such as generic enums or tuple patterns containing literals. CL-32's `.into()` supports only `i64` targets.
- **Sample-based testing.** Passing cases show that the rule held on those samples, not a soundness proof of the checker. As the CL-08 counterexample demonstrated, counterexamples can exist outside the sample — even the first fix had counterexamples found during cross-verification.
- **Run on macOS arm64.** Static checks are platform-independent, but native execution of accept cases was not verified on the target platform Linux x86-64. The same suite was added to the Linux CI job, whose results have not yet been observed.
- **Cross-verification also has scope limits.** The reviewer did not run the full regression suite or all combinations of generic specialization and unit conversion.
- **Not "evidenced".** That promotion requires separate prior review and a record by `kcenon` cross-checking reproducible evidence.

## 2026-11-27: Claims with Cases Added but Not Promoted

On the `474b9a0` toolchain (source unchanged), cases were added for CL-11, CL-35, and CL-70. All three remained "design-only" and were placed in `OBSERVED` of `test_claims.py`. Environment: macOS arm64.

### Reasons for Not Promoting

- **Testable phase**: The 11-26 verdicts limited targets to claims whose "testable phase" was solely P1a, keeping claims spanning P2, P3, or P3b as design-only (verdict table above). All three claims extend beyond P1a (CL-11 to P3b, CL-35 and CL-70 to P2). Although the registry's promotion rules do not state phase as a condition, changing this restriction changes the verdict criteria and is `kcenon`'s decision.
- **Cross-review incomplete**: The eight claims on 11-26 were promoted after separate-session cross-review and targeted re-verification. For these cases, findings from the first review were fixed (see [Cross-Review](#cross-review-1) below), but targeted re-verification had not yet completed as of 11-27.

Once the phase restriction is lifted and cross-review completes, they can be promoted by recording the "Tested Scope" below in the status column. On 2026-11-30, the first condition (phase restriction) was changed and they were promoted, and the second condition (targeted re-verification) was completed the same day before committing (see [2026-11-30](#2026-11-30-claims-promoted-after-revising-verdict-criteria) below).

### Per-Candidate Verdicts

Candidates are claims in the registry with status "design-only" whose testable phases include P1a.

| Claim | Verdict | Tested Scope | Untested Scope and Rationale |
|---|---|---|---|
| CL-11 Coordinate systems | Cases added (partial) | Rejecting `Point3` coordinate-frame mixing: distance, declaration, reassignment, argument, return, field, array element, transform input, `as` re-annotation, two declared markers. Accept: same frame, point explicitly transformed via `Affine`, points passed through functions/structs/arrays, same declared marker | Vectors (no vector type in prototype). `Affine` between declared markers (only built-in LPS/RAS supported). Coordinate values produced by the P3b DICOM core |
| CL-35 Contracts | Cases added (partial) | False `pre`, `post` (tail expression and `return`), and `assert` panicking at the site across AST, MIR, and native with no body/post-call effects; accepting true contracts, boundary values, and pure function calls. Call paths: sync free functions plus one `&mut self` method `post` (evaluated on fields mutated by the body). Side-effect rejections: printing two calls deep, audit logging, input reading, `Cell` mutation, direct assignment to an outer binding inside a contract expression | See "Untested Scope in CL-35" below |
| CL-70 Indexing and division by zero | Cases added (partial) | Out-of-bounds indexing on both ends (−1 and length) for fixed arrays and `Vec`, and division by zero in `i32` `/`, `%`, `/=` panicking at the site across all three engines without returning a value. Valid endpoint indices and normal division by negative divisors. All indexing cases use `i32` elements with arrays/`Vec` and indices passed as function parameters | Optimizer configurations (not selectable); integers outside `i32` (arithmetic on `i64`, `u8`, etc. and integer quantity division are rejected by prototype `check`); `%=` (supported by prototype; compound assignment strips the operator character and shares the `/=` assignment path covered by the `/=` case, while `%` zero-checking is covered by the `%` case, though the combination was not tested separately); non-`i32` elements (unit quantities, structs, etc.); local-variable or constant indices; indexed writes (`values[i] = …`); eliminating checks via in-bounds proofs (no observation mechanism); `get`/`checked_div` (not present) |
| CL-04 PHI flow | Deferred | — | `E_PHI` exists for print/log/interpolation, but the `Phi::map` closure counterexample required by verification means cannot be built (`map` does not exist), and neither exception (`plaintext-accepted` channel, `review-export`) nor risk-control ID declarations exist to test exception boundaries |
| CL-72 PHI propagation & aggregation | Not currently possible | — | `Phi::map` and aggregation APIs do not exist (P3) |
| CL-34 Destructors | Deferred | — | Normal/unwind drops and double panics are observable, but rejecting awaiting/fallible destructors and `into_parts` do not exist and supervision boundaries are P1b; too large without scoping separately |
| CL-36 Initialization | Deferred | — | Uninitialized `let` is not in the grammar, so definite assignment analysis cannot be observed (syntax error fires first). Missing-field rejection and reverse-order drop on partial init are observable, but temporary-lifetime observation cases are not yet designed |
| CL-37 Unit conversion | Deferred | — | Scale and affine conversion values are already checked by the M1 oracle, and lossy integer conversion rejection by HZ-P0-12 tests. Two-engine bit comparison (P2, G2) and FMA cases are outside this scope |
| CL-07 Data races | Kept design-only | — | No `Send`/`Sync` checking (same verdict as 11-26) |
| CL-12 Range types | Kept design-only | — | No path to run deserialization tests (same verdict as 11-26) |
| CL-20 `dev::` | Not currently possible | — | `dev::`, `#[test_only]`, and profile separation do not exist in the prototype |
| CL-40 Macro isolation | Not currently possible | — | No user macros or `derive` (only built-in code macros) |
| CL-42 unsafe | Not currently possible | — | No `unsafe` blocks or external C ABI calls |

#### Untested Scope in CL-35

- **Verification comparison axis**: The registry's verification means specifies comparing true/false contracts "between default execution and release". The prototype has no release profile (`build --release` fails as an unknown option), so this comparison could not be run; optimization level is also not selectable. These cases cover cross-checking across AST, MIR, and native only.
- **Side-effect kinds**: Cases exist for stdout printing (function called two levels deep), audit logging, input reading, `Cell` mutation, and direct assignment to an outer binding in a contract expression. Atomic operations, tasks/channels, clocks, regular logging (`log::info`), binary I/O, mutable method calls in contract expressions, `Vec` mutation, `FnMut` closure calls, and `.await` have no cases; because they pass through different check sites in the prototype than printing/`Cell`, the existing cases do not substitute for them.
- **Call paths**: Panics on false contracts were checked on sync free functions and one `&mut self` method `post`. Method `pre`, `&self`/by-value receiver methods, associated functions, async functions, generic functions and methods, CPU job contracts, and side-effect rejection in method contract expressions have no cases.
- **Failure model**: Post-violation handling (3.10) is left to CL-34's scope.

### What the Cases Discriminate

| Claim | Defects Caught by Negative Cases | Defects Caught by Accept Cases |
|---|---|---|
| CL-11 | Per-entry-point omissions of frame comparison (declaration, reassignment, argument, return, field, array element — see caveat below). Omitting frame comparison in distance calculation. Transform checking only the output frame and ignoring the input frame. Bypassing mixing by re-annotating frame name with `as`. Distinguishing only built-in LPS/RAS while treating declared markers as identical | Blanket rejection of operations on frame-typed values. Leaving the original frame on a transformed result. `flip_xy` altering axes other than x and y (verified via distances 0 and 13 mm). Losing frame information through functions, structs, or arrays |
| CL-35 | Not checking false contracts (`pre`, tail-expr `post`, `return` `post`, and `assert` individually). Checking preconditions after the body. Skipping contract checks on a function after it passes once. Purity checking that inspects only direct calls or only one call level deep. Counting only stdout printing as a side effect (audit, input, `Cell` mutation). Checking only function-call effects while missing direct assignments in contract expressions. Omitting purity checks on `post` or `assert`. Checking contracts only on free functions while omitting methods. Evaluating method `post` on the pre-body receiver value | Panicking on true contracts. Blocking at equality boundaries. Blanket rejection of contract expressions containing function calls |
| CL-70 | Comparing upper bound with `>` and allowing index equal to length. Checking only upper bound and allowing negative indices. Checking bounds on arrays while omitting `Vec`. Omitting zero checks in `/` or separately implemented `%`. Compound assignment `/=` bypassing the zero check. A panicking call returning a value (no post-call output may appear) | Blocking one slot inside the valid boundary (index 0 and length − 1). Treating negative divisors as zero |

All six entry-point cases for CL-11 (`reject-let`, `reject-reassign`, `reject-argument`, `reject-return`, `reject-field`, `reject-array-element`) are rejected by the point branch of the shared assignment check (`require_assignable`) with the same diagnostic format ("… expects Point3<Lps> but receives Point3<Ras>; transform it explicitly"). As a coordinate-frame-specific defect they distinguish a single frame comparison in `same_type`, and beyond that they catch failure to invoke the shared assignment check at each entry point (a defect that would also surface for units or plain types). They are not counted as six independent pieces of evidence for frame checking — the same structure as CL-03, where assignment entry-point cases (declaration, reassignment, argument, return, field) are rejected by the unit branch of the shared assignment check. Because they do catch missing entry-point calls, all six cases were retained.

Because some claims have runtime panics as negative cases, the test suite lists the required case kinds per claim (static reject, runtime failure, accept) additively in `REQUIRED` and fails if any kind is missing. Accept cases count only cases with neither `reject` nor `fails`. The default requires reject and accept; CL-35 and CL-62 require all three; CL-70 requires runtime failure and accept. Initially there was only a separate list (`PANICS`) for CL-70, which was changed after cross-review pointed out that a copy deleting all four `fails-*` cases or `accept-true-contracts` from CL-35 still passed. Requirements for the existing eight claims did not weaken: `fails` cases are now excluded when counting accept cases, and CL-62 now also requires a `fails` case. Five harness mutations were added to verify that copies missing either CL-70 requirement, missing all CL-35 `fails-*` cases, missing CL-35 accept cases, or using a fake toolchain that swallows runtime panics and exits normally all fail.

### Expectations and Execution Results

Cases and expectations were written before running. Two items diverged on the first run: one was a wrong premise in the case, and the other was a discrepancy between the design and the prototype.

| Divergence | Judgment | Resolution |
|---|---|---|
| Passing `let values = [10, 20, 30];` to an `[i32; 3]` parameter yields `E_TYPE` | Untyped numeric literals default to `f64` ([Language Guide](../guide/language.md#integers-and-floats)). The case's premise was wrong | Annotated the array as `[i32; 3]` |
| `1.0 / 0.0` in `f64` yields `E_RUNTIME` across all three engines | Discrepancy between design and prototype. At the time, 03 3.3 stated "floats follow IEEE 754", whereas the prototype checks float divisor zero separately to halt with `division by zero` and documents rejecting non-finite results of binary arithmetic in [f64 NaN and Boundary Selection](p1a-doc-typecheck.md#f64-nan-and-bound-selection). Because CL-70 excludes float division, this is not a violation of CL-70 | Removed float division from the accept case and filed [ANO-007](../anomalies.md). On 2026-11-29 the owner directed proceeding per control's recommendation, and on 2026-11-30 the design doc ([03 3.3](../03-safety.md#33-eliminating-c-undefined-behavior-one-by-one)) was aligned with prototype behavior (halting with a runtime error) |

The remaining cases (diagnostic IDs and lines of 14 reject cases, panic lines and prior output of 10 `fails` cases, outputs of 3 accept cases) matched expectations on the first run. Three cases added after cross-review (`CL-35/reject-assign-in-assert`, `CL-35/fails-method-post`, `CL-70/fails-divide-assign-zero`) had been run in a temporary directory before being added to the suite and are therefore not counted as "written before running"; rejection of assignment inside contract expressions with `E_TYPE` on that line had already been confirmed during review. The suite now has 15 reject cases, 12 `fails` cases, and 3 accept cases.

### Sources of Expectations

In principle, expectations are derived from claim text and design docs; the following lacked explicit basis in design docs and were determined elsewhere.

| Expectation | Case | Source and Limitation |
|---|---|---|
| Truncation direction of integer division (`7 / -2 = -3`, `7 % -3 = 1`) | `CL-70/accept-valid-ends` | 03 3.3 specifies only panic on division by zero, not quotient direction; direction appears only in [Language Guide](../guide/language.md#integers-and-floats). Because the defect this case targets (treating negative divisors like zero) is exposed by returning a value, the exact magnitude is an additional check following the guide |
| `E_TYPE` for contract expression calling `Cell` mutation | `CL-35/reject-state-in-pre` | 03 3.4 states only that contract expressions must be side-effect-free and checked by the compiler. [Diagnostic Catalog](../../spec/diagnostics.md) lists `E_TYPE` for output, non-`bool`, atomics, and input in contracts, but not `Cell`, so the diagnostic ID is inferred |
| `E_TYPE` for contract expression calling audit logging | `CL-35/reject-audit-in-post` | Inferred the same way because the catalog does not specify whether "output" includes audit logging |
| `E_TYPE` for outer-binding assignment inside a contract expression | `CL-35/reject-assign-in-assert` | Inferred the same way because the catalog does not list assignment |

If an inferred diagnostic ID were wrong, the toolchain rejecting with a different ID would not violate the claim; these three cases thus substantiate "rejected at check time", while the exact ID belongs to the diagnostic catalog.

Independence of expectations has limitations: before writing CL-11 cases, the author read the list of `E_SPACE` sites in toolchain source to see which point operations the prototype supports, and checked supported syntax (field declarations, `&Vec<i32>` indexing, lack of `==` on `Point3`) using small programs in a temporary directory. Reporting locations for contract violations were taken from the rule in [Diagnostic Catalog](../../spec/diagnostics.md) ("at the `pre`/`post` location"). The author was a separate session from the prototype implementation.

### Discrimination Checks

Mutants at sites implementing the three claims were tested against the claims suite alone via `python3 -B tools/mutate.py --suites claims --only …`. Result files were kept in a temporary directory and are not included in baseline scores.

| Mutant | Altered Behavior | Failing Cases |
|---|---|---|
| `mir_vm.cpp:686:32:ge-gt` | MIR array upper bound `>=`→`>` | CL-70 `fails-array-past-end` |
| `mir_vm.cpp:987:23:or-and` | MIR `Vec` index check `\|\|`→`&&` (allows ≥ length) | CL-70 `fails-vec-past-end` |
| `engine.cpp:8761:27:lt-le` | AST array lower bound `< 0`→`<= 0` (panics on index 0) | CL-70 `accept-valid-ends`, CL-11 `accept-same-frame` |
| `engine.cpp:8755:35:or-and` | AST `Vec` index check `\|\|`→`&&` | CL-70 `fails-vec-past-end` |
| `i32.cpp:104:15:eq-ne` | `%` zero check `== 0`→`!= 0` | CL-70 `accept-valid-ends`, `fails-remainder-zero` |
| `mir_llvm.cpp:1765:9:stmt-del` | Delete native array index check | CL-70 `fails-array-negative`, `fails-array-past-end` (native) |
| `mir_llvm.cpp:1855:17:stmt-del` | Delete native `Vec` index check | CL-70 `fails-vec-negative`, `fails-vec-past-end` (native) |
| `mir_vm.cpp:748:13:stmt-del` | Delete MIR precondition violation panic | CL-35 `fails-pre` |
| `engine.cpp:8008:21:stmt-del` | Delete AST postcondition violation panic | CL-35 `fails-post-tail`, `fails-post-return` |
| `mir_llvm.cpp:2520:22:eq-ne` | Native `pre` contract identification `==`→`!=` | CL-35 `accept-true-contracts`, `fails-pre` (native) |
| `engine.cpp:2819:17:stmt-del` | Delete contract input-read rejection | CL-35 `reject-input-in-assert` |
| `engine.cpp:2821:55:stmt-del` | Delete contract `Cell` mutation rejection | CL-35 `reject-state-in-pre` |
| `engine.cpp:6558:58:ne-eq` | Distance frame comparison `!=`→`==` | CL-11 `accept-same-frame`, `reject-argument`, `reject-return` |

All 13 were caught, and none caused any of the existing eight claims' cases to fail (failing test lists contained only the new cases). The two mutants deleting native checks were caught only by native execution. Under the mutant inverting distance frame comparison, `reject-distance` still produced `E_SPACE`, while the accept case and two cases computing same-frame distance caught it. This is a sample of 13, not exhaustive mutation testing; the three cases added after cross-review were not included in this sample.

#### Distance-Specific Check Overlaps the Shared Assignment Check

Cross-review noted that a mutant deleting the distance-specific frame check (`engine.cpp:6559:17:stmt-del`) survives the claims suite. Re-running with the same command confirmed survival (killed 0, survived 1). The cause is type-checking order in `.distance()`: immediately after the distance-specific check (lines 6558–6563) compares the argument's frame, the shared assignment check (`require_assignable`, line 6564) runs on the same argument, compares frames via `same_type`, and emits the same `E_SPACE` at the same location (`e.args[1].pos`). The two diagnostics differ only in English wording, whereas the suite compares only file, line, and diagnostic ID.

Attempts to construct a program triggering only the distance-specific check could not produce a source rejected for a single reason: if the argument is not a point, neither check applies, and exploiting a check that `require_assignable` performs before frame comparison (`E_PHI` for protected values) yields a source with a second rejection reason, disqualifying it as evidence. Within the scope observed by this suite, the distance-specific check is therefore redundant with `require_assignable`. Comparing English wording would distinguish them, but the convention of not comparing wording ("How Expectations Were Derived Independently of the Implementation" above) was not changed. `reject-distance` was retained as a direct transcription of the hazard in 06 6.6, and its `// rule:` was updated to state "catches omission of both comparisons; does not catch omission of only the distance-specific check". Whether to remove the redundancy in the toolchain is left to a toolchain change.

### Cross-Review

A reviewer in a separate session reviewed the cases and records in this section once. Findings and resolutions are below. Targeted re-verification after fixes was performed on 2026-11-30 after promoting the three claims and before committing (see [2026-11-30 Cross-Review](#2026-11-30-claims-promoted-after-revising-verdict-criteria) below).

| Finding | Severity | Resolution |
|---|---|---|
| CL-35: "Untested Scope" omitted missing side-effect kinds (assignment, mutable methods, `Vec` mutation, `FnMut` calls, `.await`), call paths (methods, associated functions, async, generic methods, CPU jobs), and the unexecutable release comparison | Blocker | Documented under "Untested Scope in CL-35" above; added two cases for assignment rejection in contracts and method `post` panic |
| `PANICS` rule does not guard CL-35 (copies deleting `fails-*` or accept cases pass) | Minor | Switched to additive case-kind requirements in `REQUIRED` and added two harness mutations |
| CL-11 `reject-distance` does not independently distinguish the defect stated in `// rule:` | Minor | Documented under "Distance-Specific Check Overlaps the Shared Assignment Check" above |
| Six CL-11 entry-point cases distinguish only a single frame-checking defect | Minor | Documented in the paragraph under "What the Cases Discriminate" above |
| CL-70: missing rationale for untested `/=` and `%=`, and cases cover only `i32` elements and parameter paths | Minor | Added `/=` case and documented rationale for `%=` and remaining scope in the verdict table |
| Expectations absent from design docs (truncation direction, `E_TYPE` for `Cell`/audit) | Minor | Documented under "Sources of Expectations" above |
| `f64` division by zero was classified as "wrong case premise" | Minor | Corrected to design-vs-prototype discrepancy and filed ANO-007 |
| Wording ("two lists" in suite README, missing entry in fake-toolchain list) | Minor | Fixed |
| Typo ("uu16 arithmetic") in `u8` arithmetic rejection message | Minor | Could not reproduce: adding two `u8` values is rejected with `u8/u16 arithmetic requires explicit widening` (`engine.cpp` line 7090), and "uu16" does not appear in toolchain source; omitted from README for lack of basis |

## 2026-11-30: Claims Promoted After Revising Verdict Criteria

CL-11, CL-35, and CL-70 were promoted to "tested" with explicit scope. On 2026-11-29 the owner directed proceeding per control's recommendation. Neither cases nor toolchain source changed.

### Revised Verdict Criteria

The 11-26 verdicts restricted targets to claims whose "testable phase" was solely P1a. Starting 2026-11-30, claims whose phases extend beyond P1a may also be promoted once the portion testable in P1a has been tested per the registry's "tested" definition (passing tests with negative/boundary cases and independently derived expectations). In such cases, the status column's scope records both what was tested and what remains untested for later phases (P2, P3b, etc.). Because the registry's promotion rule text (08 8.6 "Statuses and Promotion") never stated phase as a condition, it required no edit.

### Promoted Status and Untested Portion

The status column scopes summarize "Tested Scope" and "Untested Scope" from [Per-Candidate Verdicts](#per-candidate-verdicts) above.

| Claim | Status Column Scope | Untested Portion for Later Phases |
|---|---|---|
| CL-11 | Rejection of LPS/RAS mixing in `Point3` distance, declaration, reassignment, argument, return, field, array element, transform input, `as` re-annotation, and mixing distinct declared markers in distance; acceptance of same frame and explicit transforms | Coordinate values produced by the P3b DICOM core. Vectors (absent from prototype) and `Affine` between declared markers (only built-in LPS/RAS supported) are also untested |
| CL-35 | Panics on false `pre`, `post`, and `assert` in sync free functions and false `post` in `&mut self` methods across AST, MIR, and native; rejection of contract expressions performing output, audit, input, `Cell` mutation, or outer-binding assignment | Release comparison in verification means (no release profile). Other side-effect kinds and call paths are listed under CL-35's [Untested Scope](#untested-scope-in-cl-35) above |
| CL-70 | Reading parameter-passed `i32` arrays/`Vec` at indices −1 and length, and `i32` `/`, `%`, `/=` division by zero panicking at the site across all three engines without returning a value | Optimizer configurations (not selectable), integers outside `i32` (prototype rejects arithmetic), indexed writes, and bounds-check elimination via in-bounds proofs |

Although CL-35 and CL-70 include P2 (native) in their phases, the prototype includes a native engine, so all three suites also run natively. Native execution ran on macOS arm64 and has not been verified on the target platform Linux x86-64 (see [What This "Tested" Status Means](#what-this-tested-status-means) above).

### Cross-Review

Of the two conditions noted on 11-27, the phase restriction was changed by this decision. The other condition — targeted re-verification of cross-review — had not been performed before promotion (all findings from the first review had been resolved; see [Cross-Review](#cross-review-1) above). Unlike the eight claims on 11-26, the order was "promote then re-verify": promoted without prior targeted re-verification, then re-verified by a separate session the same day before committing. Expectation sources and status-column scopes for all 30 cases were cross-checked, and all 22 mutants applied to a toolchain copy failed their corresponding cases. No blocker findings arose.

| Claim | Mutants (Count) | Result |
|---|---|---|
| CL-11 | Remove frame comparison in `same_type`, remove frame comparison on transform input, remove `as` re-annotation check, remove both distance comparisons, treat distinct declared markers as equal (5) | All failed on corresponding cases |
| CL-35 | Remove AST `pre` check, remove MIR `post` check, remove native `assert` check, omit `post` on `return` path only, omit `post` on methods only, remove contract assignment rejection, stop counting audit as output effect, track effects only one level deep, remove input-effect rejection, remove `Cell`-effect rejection (10) | All failed on corresponding cases |
| CL-70 | AST array upper bound `>=`→`>`, remove MIR `Vec` negative check, native array `ult`→`ule`, remove `i32` `/` zero check, remove native `%` zero check, bypass zero check on AST `/=` only, change MIR lowering of `/=` to another op (7) | All failed on corresponding cases |

Limitations of re-verification: 22 sample mutants rather than exhaustive mutation testing; execution environment macOS arm64 only; each of CL-35's five side-effect kinds (output, audit logging, input reading, `Cell` mutation, outer-binding assignment) is pinned by a case in only one contract kind (`pre`, `post`, or `assert`), and 9 of the remaining combinations were checked only by ad-hoc execution during re-verification with no committed cases.

### Guarantee Statement Deferred from Registration

On the same day, following the ANO-007 decision, panicking on float divisor zero and on float arithmetic producing infinity or NaN was added to the table row in [03 3.3](../03-safety.md#33-eliminating-c-undefined-behavior-one-by-one). This guarantee statement has no claim ID. Because `[CL-70]` in the same row covers only plain integer division by zero, its condition was updated to "float division is outside this claim's scope (specified separately in 03 3.3)". Whether to register a new claim is the owner's decision, so it was not registered; until registered, this rule is not counted in registry status totals.

### Why Only These Three Were Promoted

These three were the subject of the decision and the only 11-27 candidates with cases. Other candidates meeting the same condition (design-only and including P1a) have no cases per [Per-Candidate Verdicts](#per-candidate-verdicts): CL-04, CL-34, CL-36, and CL-37 are "deferred", and CL-20, CL-40, CL-42, and CL-72 are "not currently possible". CL-07 and CL-12 have P1a as their sole phase and were kept design-only because their verification means cannot be run, unrelated to this criterion change. Applying the revised criteria to them requires writing cases first.

### Test Suite Changes

Moved the three claims from `OBSERVED` to `PROMOTED` in `test_claims.py`, leaving `OBSERVED` empty. Because `REQUIRED` already covered claims in both lists, moving them did not alter requirements: CL-11 uses the default (reject + accept), CL-35 requires reject + runtime failure + accept, and CL-70 requires runtime failure + accept. Current counts satisfy these requirements: CL-11 has 10 reject and 1 accept; CL-35 has 5 reject, 5 runtime failure, and 1 accept; CL-70 has 7 runtime failure and 1 accept.

## Reproduction

```sh
make -C compiler/prototype
python3 -IB tests/claims/test_claims.py           # Validate claim cases and syntax
python3 -IB tests/claims/test_claims_harness.py   # Verify harness catches mismatched expectations and buggy behavior
python3 -IB tests/m1/test_unit_oracle.py          # Independent unit-conversion cross-check for CL-27
```

Results on 2026-11-26 were 4, 12, and 27 tests passing respectively. After adding CL-11, CL-35, CL-70 cases and 3 harness mutations on 2026-11-27, results were 4, 15, and 27 passing; after adding 3 cases and 2 harness mutations from cross-review, results were 4, 17, and 27 passing. After moving the three claims to `PROMOTED` on 2026-11-30, the first two commands passed 4 and 17 tests (the third was not re-run).

## 2026-12-06: CL-12 Deserialization Path

Issue #10 added the external scalar string deserialization path `T::from_str(text: str) -> Result<T, ParseError>` for integer-based range types (`u8`, `u16`, `u32`, `i32`, `i64`) across all three engines (AST, MIR, native).

- **Input representation**: Strict decimal integer strings (`str`). Empty strings, leading/trailing whitespace, `+`, `_`, non-digit characters, `-` for unsigned base types (including `-1`, `-0`), and values exceeding the base integer type's representable range (e.g., `65536` for `u16`, `2147483648` for `i32`) are all rejected.
- **Error delivery**: Delivered via two variants of the built-in `ParseError` enum. Malformed scalar strings or base-type overflows return `Err(ParseError::InvalidScalar)`, while values that parse into the base type but fall outside the declared range bounds return `Err(ParseError::OutOfRange)` to the caller. No valid range value is constructed on failure. Calling `from_str` in a constant context is rejected with `E_TYPE` (only `of` is allowed).
- **Supported types and cases (`tests/claims/CL-12/`)**:
  - `accept-deserialize-boundaries.sal`: Cross-checks across AST, MIR, and native for `HeartRate = u16 in 0..=350` (inclusive bounds `0`, `350`, interior `120`, outside `351`), `BeforeLimit = u16 in 0..350` (inclusive lower `0`, just below exclusive upper `349`, exclusive bound `350`, outside `351`), `SignedWindow = i32 in -2..2` (outside `-3`, inclusive lower `-2`, just below exclusive upper `1`, exclusive bound `2`), 8 malformed inputs, `?` error propagation, and equality comparison with `HeartRate::of(350)`.
  - 4 reject cases: `reject-const-out-of-range.sal` (out-of-range constant `of`), `reject-struct-literal-bypass.sal` (rejecting struct-literal construction bypass), `reject-from-str-in-const.sal` (rejecting `from_str` in constant context), and `reject-code-system-mix.sal` (rejecting `Code<Snomed>`→`Code<Loinc>` mixing).
- **Remaining construction paths**: `from_str` for `f32`-based range types, `f64`-based range types, and automatic deserialization paths in composite struct/JSON/HL7/FHIR parsers do not exist yet. `CL-12` remains in `OBSERVED` in the registry; promotion will be decided after separate cross-review and `kcenon`'s confirmation.
- **Test commands**: `make -C compiler/prototype`, then `python3 -IB tests/claims/test_claims.py` and `python3 -IB tests/claims/test_claims_harness.py`.

## 2026-12-06: CL-07 Send/Sync Checks

Issue #11 wired static `Send` (owned value transfer) and `Sync` (shared reference) checks (`is_send_type`, `is_sync_type`) into the compiler at the entry point dispatching work to the actual OS worker thread pool (`s.spawn_parallel`), distinguishing its boundary from single-threaded cooperative tasks (`s.spawn`).

### Dispatch Paths and Type Classification

| Type Category | Single-Thread Task (`s.spawn`) | Native Worker (`s.spawn_parallel`) | Rationale |
|---|---|---|---|
| Copy scalars (`bool`, `i32`, `i64`, `u8`, `u16`, `u32`, `f32`, `f64`, unit quantities, `Duration`, range types, `Point3`, `Affine`, code systems, `str` values, and fixed arrays `[T; N]` thereof) | Allowed | Allowed (`Send`) | Immutable value copy; no data races |
| `Channel<i32>`, `AtomicI32` | Allowed | Rejected (`E_TYPE`) | Allowed in single-threaded cooperative execution; shared handle transfer unsupported in current worker-pool ABI |
| `&Cell<i32>` | Rejected (async parameter restriction) | Rejected (`E_TYPE`, `!Sync`) | `Cell<i32>` is single-thread-only interior mutability (`!Sync`) |
| `&S` (struct containing `!Sync` field such as `Cell<i32>`) | Rejected (`E_BORROW`) | Rejected (`E_TYPE`, `!Sync`) | Recursive `is_sync_type` check blocks `!Sync` shared references at thread boundaries |
| `&S` (shared reference to `Sync` struct) | Rejected (`E_BORROW`) | Rejected (`E_BORROW`) | First-pass borrow checker rule (forbids child tasks from capturing struct references) |
| `&str` | Rejected (`E_TYPE`) | Rejected (`E_TYPE`) | Worker boundary allows only by-value `str` |
| `Arc<T>` (`T` is `!Sync`, e.g., `Arc<Cell<i32>>`) | Rejected (`E_MOVE`) | Rejected (`E_TYPE`, `!Send`) | `Arc<T>` is `Send` only when `T: Send + Sync` |
| Move-only owned values (`struct`, `enum`, `String`, `Vec<T>`, `Cell<i32>`, `Arc<i32>`) | Rejected (`E_MOVE`) | Rejected (`E_MOVE`) | Current reference engine and worker ABI pass only copyable values |

### Test Cases (`tests/claims/CL-07/`) and Remaining Scope

- `accept-worker-and-single-thread.sal`: Cross-checks allowed native-worker transfers (`i32`, `f64[mg]`, `str`, `[i32; 3]`) and single-thread task sharing of `Channel<i32>` and `AtomicI32` across AST, MIR, and native.
- 5 reject cases: `reject-non-sync-cell-ref.sal` (`&Cell<i32>` `E_TYPE`), `reject-non-sync-struct-ref.sal` (nested `!Sync` field `&Counter` `E_TYPE`), `reject-non-send-arc-cell.sal` (`Arc<Cell<i32>>` `!Send` `E_TYPE`), `reject-shared-struct-ref.sal` (`Sync` struct `&Config` `E_BORROW`), and `reject-move-only-value.sal` (move-only struct `E_MOVE`).
- **Unsupported types and remaining scope**: `Mutex<T>`, `RwLock<T>`, `RefCell<T>`, `Rc<T>`, user-defined `unsafe concept Send/Sync`, ownership transfer of move-only `Send` values to workers, and auxiliary verification with TSan-instrumented native builds do not exist yet. `CL-07` remains in `OBSERVED` in the registry; promotion will be decided after separate cross-review and `kcenon`'s confirmation.
- **Test commands**: `make -C compiler/prototype`, then `python3 -IB tests/claims/test_claims.py`.
