# Prototype Anomaly List

> **Language**: **English** | [한국어](anomalies.ko.md)

The P0 anomaly list was started on 2026-11-24. The initial observation/verification revision of each item is recorded in the table. When subsequent changes are applied, the status, environment, observation results, and re-verification basis are updated. The initial scope covers items reproduced in the repository or confirmed from historical evidence. Unimplemented design items as a whole are not counted as defects. [Development Log](08-roadmap.md#development-records-from-p0) · [Release Evidence Criteria](07-regulatory.md#77-trust-in-the-compiler-itself)

Intake, severity, status, and closure follow [Handling Defects and Changes in the Roadmap](08-roadmap.md#handling-defects-and-changes). The Severity column uses the [criteria table in 09](09-conservative-review.md#review-principles) (Critical, High, Medium, Low); if no bucket fits or no classification record exists, "Unclassified" and the reason are written. The first phrase of the Status column is one of the following four:

| First Phrase | Meaning |
| --- | --- |
| Open | Prior to root-cause confirmation or fix |
| Pending fix verification | Fixed, but no closure record (08 8.3.3) exists yet (whether re-verified is noted in the entry) |
| Closed | Closed by `kcenon` after recording a reproduction test and separate prior-review re-verification |
| Environment limit | A measurement-environment limitation not confirmed as an implementation defect; results from that environment are not counted as passing |

On 2026-11-27, existing items were retroactively classified for severity and status under this convention. No item has a closure record yet.

| ID | Target and Confirmed Impact | Severity | Status and Evidence |
| --- | --- | --- | --- |
| ANO-001 | When checking baseline `c864010` on an Ubuntu x86-64 QEMU guest with Clang 18.1.3, vector member initialization of recursive `Pattern` used an incomplete type, causing the default instrumented runtime build and standalone header check to fail. | Unclassified (build failure; the 09 criteria table is for design findings so no bucket fits, and no classification record exists) | Pending fix verification. Fixed in `28d97df`. A standalone header build regression is in [Required Harness](../tests/unit/test_frontend.py). [Linux Observation and Fix Scope](prereg/g2-coverage.md#2026-11-24-linux-x86-64-reproduction-on-qemu) and [P0 Completion Record](prereg/p0-completion.md) confirmed the fix and linked test. |
| ANO-002 | When running unit regressions first at baseline `c5a1185`, the strict parser's format pieces lacked BOM and whitespace spans, so the original source text could not be reconstructed from pieces alone. | Unclassified (no record of whether source reconstruction failure led to actual file content loss) | Pending fix verification. Fixed in `a510786` to preserve original source text and CST leaves for valid sources. Recovery CST for incomplete editing input is a separate scope. [Source Preservation Regression](../tests/unit/frontend.cpp) and [P0 Completion Record](prereg/p0-completion.md) confirmed the fix and linked test. |
| ANO-003 | During independent verification on Linux x86-64 QEMU of the 250 ms ACK criterion adopted in `bce65f1`, the generated native binary exceeded the deadline once. The observation was recorded in `11aa8a4`. The original report lacked request number and latency breakdown. | Unclassified (cause of the initial single QEMU overrun is unconfirmed; not reproduced in formal Linux x86-64 re-measurement) | Pending fix verification (not reproduced on re-measurement). On 2026-12-10 on GitHub Actions `ubuntu-latest` (Linux x86-64, 16 GiB RAM, Clang 21.1.8, rustc 1.100.1, run `48524009900`), per-request instrumentation (`measure_ack.py --repeats 10 --ack-deadline-ms 250`) ran `training-admission` and `retry-and-rejection` 10 times each across 4 engines (80 attempts total, 360 ACKs) with `0` deadline overruns, `0` build failures, and `0` aborts (native max `7.645 ms` and `6.791 ms`). The cause of the initial QEMU overrun remains unconfirmed due to missing logs. [Linux x86-64 Re-measurement](prereg/m2-a01-equivalence.md#2026-12-10-linux-x86-64-ci-re-measurement-issues-12-21) · [Raw Data](../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json) (awaiting `kcenon` closure record) |
| ANO-004 | On Linux x86-64 QEMU, 16 instrumented native cases at baseline `c864010` terminated due to out-of-memory. Even at the fixed revision `28d97df`, standalone instrumented runs terminated under the same environment limit. | Unclassified (not confirmed as an implementation defect) | Pending fix verification (environment re-verification passed). On 2026-12-10 on GitHub Actions `ubuntu-latest` (Linux x86-64, 16 GiB RAM, Clang 21.1.8, run `48285360398`), at baseline commit `e6a359b`, both standard ELF (16/16) and `--sanitize-native` (LLVM ASan + runtime ASan/UBSan, 16/16) passed with `scalar-match`, meeting the 24 observation-point lower bound and 0 sanitizer errors. [Re-verification Record](prereg/g2-coverage.md#2026-12-10-linux-x86-64-ci-re-verification-issues-13-19) · [Raw Data](../review/g2-coverage/evidence/e6a359b-linux-x86-64/sanitized.json) (awaiting `kcenon` closure record) |
| ANO-005 | In the implementation at `f8a1582`, `u8 as f32` and `u16 as f32` were rejected with `cannot cast … to f32 without losing values`. Because every value of both types is represented exactly in binary32, the design rule (lossless numeric conversion in 02 §2.3) allows them. Const initializers also rejected lossless `as f64` conversions. No potentially lossy conversion was accepted. | Unclassified (over-rejection relative to design rules; no claim was violated. Cross-review severity was "major", and there is no bucket classification record against the 09 table) | Pending fix verification. Fixed in `32f4230`. `as` is permitted whenever every value of the source integer type fits exactly in the target floating-point type, judged by type pair rather than value. Regular expressions and const initializers share the same rule. [Test](../tests/claims/CL-32/accept-lossless.sal) · [Progress](prereg/claims-p1a-tested.md#discrepancies-found) Judged resolved in a narrow re-verification in a separate session. |
| ANO-006 | In the same implementation, binding a failed `Result` or owned future to a name like `let pending = store();` without using it passed checking. Because the end of a `Result<void>` function implicitly yields `Ok(())`, a storage failure ended as success. | Critical (the guarantee in CL-08 did not hold and a storage failure ended as success. Cross-review severity was "blocking". Provisional in the 2026-11-27 retroactive classification; on 2026-11-29 the owner instructed to proceed per control's recommendation, and it was recorded as confirmed on 2026-11-30) | Pending fix verification. Fixed in `32f4230`. Binding an entire `Result` or owned future to a name in a declaration without reading that name produces `E_TYPE`, and the sole explicit discard syntax is `let _ = expr;`. The initial fix missed `let … else` with an irrefutable pattern and was closed after cross-verification. Destructuring, values inside fields, and whether a read value is actually handled remain out of scope. [Test](../tests/claims/CL-08) · [Progress](prereg/claims-p1a-tested.md#cross-review) Judged resolved in a narrow re-verification in a separate session. |
| ANO-007 | In the implementation at `474b9a0`, dividing `f64` by 0 causes AST, MIR, and native to all halt at the division site with `[E_RUNTIME] division by zero` and exit code 1. At the time, the "Integer division by zero" row of [03 §3.3](03-safety.md#33-eliminating-c-undefined-behavior-one-by-one) stated "floats follow IEEE 754", under which `1.0 / 0.0` would return infinity and continue execution. All three executors check float divisor zero separately (binary float arithmetic in `engine.cpp` and `mir_vm.cpp`, and division emission in `mir_llvm.cpp`), and the prototype policy rejecting non-finite results of binary arithmetic is documented in [NaN and Boundary Choices for f64](prereg/p1a-doc-typecheck.md#f64-nan-and-bound-selection). Reproduction and results are in "ANO-007 Reproduction" below. Because CL-70 excludes floating-point division, this does not violate that claim. Observed on 2026-11-27 while writing CL-70 cases. | Unclassified (pending `kcenon` judgment; halts more strictly than the design, and no bucket classification record against the 09 table exists yet) | Pending fix verification. On 2026-11-29, the owner instructed to proceed per control's recommendation, aligning the design documents to the prototype's behavior (halting with a runtime error) rather than changing the implementation. The rationale is that in a medical language, halting on the spot is safer than letting infinity/NaN silently flow into calculations, and the prototype already enforces a policy rejecting non-finite binary-arithmetic results. On 2026-11-30, the table row in [03 §3.3](03-safety.md#33-eliminating-c-undefined-behavior-one-by-one) (design wording and prototype-verified scope) and the [Language](guide/language.md#integers-and-floats), [Safety](guide/safety.md), and [Diagnostics](guide/diagnostics.md) guides were updated; implementation sources were not changed. Post-update 3-engine behavior was added to "ANO-007 Reproduction" below. Float division by zero was already pinned across all three executors by `E_RUNTIME-f64-division-by-zero` in [Diagnostics Catalog](../tests/prototype/test_diagnostics_catalog.py) and G2 engine tests (`1.0 / -0.0`, `/=`), and `E_RUNTIME-f64-zero-over-zero` for `0.0 / 0.0` was added alongside the update. The condition clause of [CL-70](../spec/claims.md) was updated from "IEEE 754 float division is separate" to "float division is outside the scope of this claim (specified separately in 03 3.3)", and the new float rule in 03 3.3 was not registered as a claim (registration is up to the owner). On the same day before commit, a separate session re-ran every row of the reproduction table below and obtained identical results. No closure record yet. [Progress](prereg/claims-p1a-tested.md#expectations-and-execution-results) |
| ANO-008 | The implementation at `f6b13fe` checked the body of a generic method on a nominal struct (`fn echo<T>(&self, v: T) -> T`) at specialization (call) time rather than at the definition site. Even if an uncalled generic method body contained an undeclared name or a type error unrelated to `T`, `salus check` exited with code 0 and `run` executed. Calling `echo::<i32>(7)` once or removing the type parameter to make it a regular method produced `E_NAME`/`E_TYPE` on that line. Line 214 of [02 §2.7](02-syntax.md#27-concepts-and-generics) states "generic bodies are checked at the definition site". The implementation note in [Synchronous Methods Taking Explicit Type Arguments](prereg/p1a-doc-typecheck.md#synchronous-methods-taking-explicit-type-arguments) (line 840) wrote "checks the signature, default expressions, contracts, local declarations, and body of used specializations", describing this behavior without flagging it as a divergence from 02 §2.7 or a known limitation. Reproduction and results are in "ANO-008 Reproduction" below. Observed on 2026-11-27. | Unclassified (pending `kcenon` judgment) (under-checking relative to the design; unused bodies do not run and so do not emit wrong values, but errors surface only on the first call-adding change. No bucket classification record against the 09 table exists yet) | Pending fix verification. On 2026-11-29, the implementation was updated toward definition-site checking, and on 2026-11-30 the criterion was revised after cross-verification found false rejections (treating diagnostics without concrete types in their text as `T`-independent errors). After checking all bodies, the checker probes each never-specialized generic method (explicit-type-argument methods and methods on generic structs) in a discardable analysis with test types `i32`, `bool`, and `String` one by one. Reported diagnostics are those raised in top-level statements that do not touch the type parameter. Touching statements are: statements mentioning `T` or a parameter whose type annotation uses `T` (including `self` of a generic-struct method); statements mentioning any word mentioned by an earlier touching statement; statements calling a generic method with explicit type arguments; and statements using `return`, `?`, `?.`, or a tail expression when the return type touches `T` or is inferred (`Result<_>`). Because words include type names, variant names, method names, and numeric literals, sharing even one word with a touching statement marks a statement as touching (e.g., `let m: Option<i32> = Some(missing);` after `let w: Option<T> = Some(v);`). When the return type touches `T`, statements containing tail expressions of local functions, closures, or blocks are also marked touching (`fn inner(n: i32) -> i32 { n + nope }` inside a `-> T` method). The property that non-touching statements yield the same check result under any `T` rests on two premises: the checker checks statements once in forward order without later statements altering earlier judgments, and the only ways a statement depends on `T` are the words, type arguments, and result positions above. The second premise failed twice during cross-reverification: an inferred return type could become `T` without writing `T`, and a generic-struct method could re-specialize itself without explicit type arguments via a concrete receiver type (`Node::<i32> { … }.count()`). The first was fixed by treating inferred return types as touching, and the second by not reporting re-specialization failures of the probed target itself. The premises were checked by code reading and comparing cross-verification inputs and all repository `.sal` files against the prior implementation, not formally proved. In addition, the checker reports missing return values at the end of a body when neither statements nor return type/contracts touch `T`, and unread `Result` values bound to non-touching names. Errors originating in other function bodies (specializations of other generic methods, lazily checked top-level functions) and errors from re-specializing the probed target with different type arguments are not reported. Specialized methods undergo only normal specialization checking, so diagnostics are not duplicated. Executors and MIR lowering were unchanged. Remaining scope: (1) errors inside touching statements are checked only at specialization time even if unrelated to `T`; operations whose validity depends on `T` (`v + 1`, `let n: i32 = v;`, moving `v` twice) all fall here due to the absence of concept constraints; (2) if all three probe types fail on an earlier touching statement, subsequent statements are not reached; (3) errors in signatures, default expressions, preconditions, and move checking are not reported; (4) module effect checking does not run during probe specialization, so a precondition calling a printing function (`pre(noisy())`) passes if uncalled; (5) if an uncalled generic method calls another generic method with fixed type arguments whose specialization fails (`self.inner::<i32>(1)` where `inner`'s body has `let b: bool = v;`), it is not reported; (6) `F: Fn` callback methods cannot be specialized without a closure type and are not body-checked when uncalled; (7) at most one definition-site diagnostic is emitted per uncalled method because probe specialization stops at the first error, so a body that produces two diagnostics under `--max-errors` when called (e.g., an error in a local function followed by an error in another statement) emits at most one when uncalled. The wording of 02 §2.7 was unchanged. [Diagnostics Catalog Tests](../tests/prototype/test_diagnostics_catalog.py) pin rejection (`E_NAME-generic-method-unused-body`, `E_TYPE-generic-method-unused-body`, `E_NAME-generic-struct-method-unused-body`, `E_TYPE-generic-method-unused-missing-return`, `E_TYPE-generic-method-unused-result`, `E_NAME-max-errors-generic-after-probe`), acceptance (`OK-generic-method-definition-valid`, `OK-generic-method-T-touching-signature`, `OK-generic-method-taint-rules`, `OK-generic-method-inferred-or-self-respecialized`, `OK-doc-omissions-generic-method`), single-diagnostic (`E_NAME-max-errors-generic-called-once`, `E_TYPE-max-errors-generic-nested-once`, `E_NAME-max-errors-generic-foreign-once`, `E_NAME-max-errors-generic-lazy-helper-once`), and remaining scope (`OK-generic-method-T-dependent-unused`, `OK-generic-method-shared-word-unused`, `OK-fn-bound-method-unused-body`). No separate-session re-verification yet. |
| ANO-009 | The implementation at `4306fe4` rejected a transform whose source frame differed from the point's frame (`Affine::<Ras, Lps>::flip_xy() * lps_point`) with `E_SPACE`, while suggesting ``use `Affine::<Lps,Lps>::flip_xy()` `` as the fix (or `Affine::<Ras,Ras>` when applying `Affine::<Lps, Ras>` to a RAS point). That suggested transform is itself rejected by the same implementation with `E_SPACE` (`would map a frame onto itself`). [Usage](usage.md#aligning-ras-and-lps-to-compute-distance) and [Nominal Coordinate Frame Implementation Record](prereg/p1a-doc-typecheck.md#preliminary-implementation-of-nominal-coordinate-systems) describe `flip_xy()` as converting between the two standard frames LPS and RAS, and because there are only two frames, this hint always pointed to a self-mapping transform. The rejection itself (code and location) matches the HZ-P0-02 control, and [Acceptance Scenarios](../tests/acceptance/hz-p0-02-frames.feature) do not assert on diagnostic hint text. The `E_SPACE-transform-wrong-source` case in [Diagnostics Catalog Tests](../tests/prototype/test_diagnostics_catalog.py) noted this wording as "suspected defect" and pinned the wording at the time, but it was not listed here. Reproduction and results are in "ANO-009 Reproduction" below. Observed on 2026-11-28 while writing HZ-P0-02 acceptance scenarios. | Unclassified (pending `kcenon` judgment) (the diagnostic hint points to a transform that the implementation itself rejects; frame mix-ups are still rejected and wrong values are not emitted, but a user following the hint hits a second `E_SPACE`. No bucket classification record against the 09 table exists yet) | Pending fix verification. On 2026-11-29, only the hint wording was fixed; the rejection code and location are unchanged. The new hint tells the user either to drop the transform because the point is already in the destination frame, or to use a transform starting from the point's frame (`Affine::<Lps,Ras>::flip_xy()` for an LPS point) to convert into the transform's source frame. Source code following either hint passes `check`, `run`, `run --engine mir`, and `build`. `E_SPACE-transform-wrong-source` in [Diagnostics Catalog Tests](../tests/prototype/test_diagnostics_catalog.py) pins the new wording, and `OK-transform-wrong-source-hints` pins that both hints pass. No separate-session re-verification yet. |
| ANO-010 | In the implementation at `6540fad`, reassigning to a local `var` holding an unread `Result` discarded the first value without a diagnostic. Because declaration-level usage checking (the ANO-006 fix) treated reading the name anywhere once as having read the whole declaration, in `var pending = store(300); pending = store(7); pending?;` the final `pending?` counted as having read the first value as well. `check` passed and both AST and MIR printed `7` and `success`, letting a storage failure end as success. Handling it on only one branch before overwriting, leaving the last assigned value unread, and overwriting an owned future from the same closure without awaiting it behaved identically. [CL-08](../spec/claims.md) states "discarding a `Result` or future without using it does not compile", and the hazard being prevented is HZ-P0-09. Observed in issue #14; reproduction and results are in "ANO-010 Reproduction" below. | Critical, provisional (pending `kcenon` confirmation) (the guarantee in CL-08 did not hold and a storage failure ended as success; another path to the same outcome as ANO-006) | Pending fix verification. Fixed on 2026-12-06 in the implementation. When assigning to a local `var` holding a tracked `Result` or owned future, if there is any path from the last write (declaration or assignment) to that assignment on which the name is not read, `E_TYPE` is emitted at the assignment site (it must be read on all paths before overwriting). Loops follow back-edges (values exiting via `break`/`continue` are checked outside the loop), and cancellation paths at suspension points inside timeout bodies are also counted as paths. If a reassigned value is not read before the end of the scope where the `var` was declared, `E_TYPE` is emitted at that assignment site. Scope ends include normal fall-through as well as explicit exits via `return` (all `var`s in the function), `break`, and `continue` (`var`s declared in that loop body). The initial fix checked only normal fall-through, allowing `pending = store(300); return Ok(());` and `continue` in a loop body to drop failures; it was extended to explicit exits after cross-verification the same day. Reassignment that reads the previous value on the RHS (`pending = retry(pending);`) reads before overwriting. This rule is strictly safer than the existing declaration-level rule ("used if read on at least one branch"), and the existing rule was left unchanged. The check was layered onto flow-sensitive move checking (`ownership.cpp`), and executors were not changed. Remaining scope: (1) exits via `?` propagation or panic are not flagged (the function is already terminating with failure, and flagging them would block common code like `pending = f(); let x = g()?; pending?;`); (2) limitations of the declaration-level rule remain (initial values unread on exit paths, `let` read on only one branch, or whether failure is actually handled after reading); (3) `Result` inside tuples, struct fields, `Option`, `Vec`, and parameters are not checked; (4) reassigning a cell top-level `var` from another cell in the default REPL is not checked; (5) regular closures cannot capture outer `var` (`E_BORROW`), and moving into a `move` closure counts as a read, so not calling that closure can still drop the failure; (6) if another type error occurs in any statement of the same body (even after the reassignment), reassignment in that body is not checked until that error is fixed (prior `E_MOVE` errors are still reported). [Tests](../tests/claims/CL-08) · `E_TYPE-reassigned-unread-result`, `E_TYPE-reassigned-unread-owned-future`, `E_TYPE-reassigned-result-never-read` in [Diagnostics Catalog](../tests/prototype/test_diagnostics_catalog.py) · [Progress](prereg/claims-p1a-tested.md#discrepancies-found) No separate-session re-verification yet. |
| ANO-011 | In the implementation at `3f45ee8`, calling an undeclared method or reading a nonexistent field on a captured local value inside an async closure (`async \|…\| { … }`) produced ``[E_TYPE] capturing owned value `store` in an async closure is not supported`` at the closure header instead of a name diagnostic like ``[E_NAME] … has no method `.put()` ``. The program is rejected, but the diagnostic code and location do not point to the actual cause (missing member). Declaring the method as `async fn put(&self, …)` produces ``[E_BORROW] an async closure cannot capture a borrow of `store` `` at the same header, and calling it outside the closure produces `E_NAME` at the call site. Reading an existing field (`store.id`) produces `E_BORROW`, and calling an unrelated undeclared function produces `E_NAME` at that site. The cause was that `closure_free_names` in `compiler/prototype/engine.cpp` left `borrow_arg` as `false` for missing members when scanning `Field`/`Method` in async closure bodies, misclassifying the receiver as an owned capture, and `place_type` did not check shadowing by closure parameters or locals. In the audit of committed `3f45ee8`, the README imaging gateway block was blocked earlier at 64:10 `Scp.accept`, so this behavior did not surface. During work on issue #8 when only documentation `accept` was declared (2026-12-06), the `E_BORROW` marker on line 65 appeared as a "diagnostic mismatch" due to this `E_TYPE`, reading like a divergence between docs and language. Reproduction and results are in "ANO-011 Reproduction" below. | Unclassified (pending `kcenon` judgment) (the diagnostic code and location point to the wrong cause; the program is still rejected and no wrong value is emitted, but the changed diagnostic code can alter doc-marker comparison classifications. No bucket classification record against the 09 table exists yet) | Pending fix verification. Fixed on 2026-12-06 in the implementation. Added `async_missing_member` to `closure_free_names` so accessing an undeclared method or nonexistent field on a captured value no longer classifies the receiver as an owned capture and instead collects the same location and code as `check_field`/`check_method` (`E_NAME`, `E_DOC_FRAGMENT` for omitted bodies, `E_TYPE` for numeric fields on non-tuples). `place_type` also checks shadowing by closure parameters and locals. `check_async_captures` reports real shared-borrow captures (`E_BORROW`) first, then unresolved member diagnostics (`E_NAME`, etc.), and then real owned captures (`E_TYPE`). Thus README line 65 (original with declared `Quarantine.put(&self)`) keeps 65:19 `E_BORROW`, while a copy without `put` stops at 67:37 `E_NAME` (`med.pacs.store::Quarantine has no method \`.put()\``). `E_NAME-async-closure-missing-method` and `E_NAME-async-closure-missing-field` in [Diagnostics Catalog](../tests/prototype/test_diagnostics_catalog.py) and `test_original_pacs_servers_pass_accept_and_record_whether_borrow_markers_are_reached` in [Source Location Comparison Tests](../tests/doc/test_compiler_examples.py) pin the new behavior. No separate-session re-verification or closure record yet. [Doc Typecheck Record](prereg/p1a-doc-typecheck.md#documentation-context-for-pacs-server-sop-acceptance-and-fhir-conversion-inputs) |
| ANO-012 | The implementation at `4c66154` rejects binding a mutating `move` closure (`FnMut`) with `let` at the binding site with ``[E_TYPE] a FnMut closure must be bound with var`` even when the closure is never called. [02 §2.9](02-syntax.md#29-closures-and-pipelines) states `var` as a condition for calling in its line 246 comment ("bind with var to call it") and line 270 rule ("to call it, the closure must be bound with `var`"). Under that wording, an uncalled `let` binding would be allowed. The prototype rejects more strictly than the design document's wording, without accepting anything it should reject. The rejection site is the closure binding check in `compiler/prototype/engine.cpp` (`closure.access == CaptureAccess::Mutate && !st.is_mutable`). Other documents state this as a binding rule without a call condition: the [Closure Table in the Guide](guide/language.md#capturing-closures-and-pipes) lists `var` as the binding for closures mutating captured values, and the [Sync Owned Closure Record](prereg/p1a-doc-typecheck.md#expression-bodies-and-call-modes-of-synchronous-owned-closures) writes "`FnMut` binds the new closure with `var`". Two implementation test suites (`move-closure-field-assignment-is-mutation` and `move-closure-vec-push-is-mutation` in `tests/unit/frontend.cpp`, and `test_owned_move_closure_rejects_move_reentrancy_and_unimplemented_rebinding` in `tests/prototype/test_cli.py`) pin rejecting an uncalled `let` binding as current behavior. `spec/diagnostics.md` has no description of this diagnostic. Even among documents, 02 §2.9 differs from the guide and record. Surfaced while checking §2.9 line 246 during work on issue #93. Reproduction and results are in "ANO-012 Reproduction" below. | Unclassified (pending `kcenon` judgment) (over-rejection relative to design wording; no claim is broken and no wrong value is emitted. Same direction as ANO-005. No bucket classification record against the 09 table exists) | Open. Direction not yet decided; neither implementation nor original text was changed. There are two options: update 02 §2.9 to a binding rule ("`FnMut` closures are bound with `var`") to match the prototype and guide, or change the implementation to accept `let` binding and reject at the call site (updating expected results in the two test suites above). The line 246 check in [Doc Typecheck Record](prereg/p1a-doc-typecheck.md#29-closures-and-pipelines) and `test_section_2_9_registered_inputs_pass_values_and_check_each_pipe_stage` in [Source Location Comparison Tests](../tests/doc/test_compiler_examples.py) pin rejection of the `let` copy as current behavior. |

### ANO-007 Reproduction

Written in a `text` block so it is excluded from documentation example collection (doccheck).

```text
module ano_float_divide;

fn ratio(value: f64, divisor: f64) -> f64 {
    value / divisor
}

fn main() {
    io::println(ratio(1.0, 4.0) == 0.25);
    io::println(ratio(1.0, 0.0) > 1.0);
    io::println("after");
}
```

This source was saved as `float-divide.sal` and run with `salus check`, `salus run --engine ast`, `salus run --engine mir`, and the executable produced by `salus build -o …` (macOS arm64, implementation at `474b9a0`). `check` passes with no output. All three executors print one line `true`, write `float-divide.sal:4:11: [E_RUNTIME] division by zero` to stderr, and exit with code 1. Under the wording of 03 §3.3 at the time, the output would have been three lines: `true`, `true`, `after`.

On 2026-11-30, while updating the design documents, the following variants were run with the implementation at `a07a6d1` (macOS arm64). Execution cases receive values as function parameters and print `before` and `after` around the calculation. All three executors (`run --engine ast`, `run --engine mir`, and the binary after `build`) produced identical stdout, identical diagnostics (including line/column), and identical exit codes across all variants. Every halting variant printed only `before` and did not print `after`.

| Variant | `check` | Three Executors |
|---|---|---|
| `f64`: `1.0 / 0.0`, `-1.0 / 0.0`, `1.0 / -0.0`, `0.0 / 0.0` | Pass | `[E_RUNTIME] division by zero` at the division site, exit code 1 |
| `f64`, `f32`, `f64[mL]`, `f32[%]`: `x /= 0.0` | Pass | Same diagnostic at `/=` site |
| `f32`: `1.0 / 0.0`, `0.0 / -0.0`, `f32[%]` by `f32[%]`, and `f32[%]` by unitless `0` | Pass | Same diagnostic |
| `f64[mL] / f64[h]`: `500.0[mL] / 0.0[h]`, and `f64[mL]` divided by unitless `0.0` | Pass | Same diagnostic |
| `let r = 1.0 / 0.0;` and `500.0[mL] / 0.0` written directly in `main` | Pass (not constant-folded) | Same diagnostic |
| Module constant `const R: f64 = 1.0 / 0.0;` | `[E_TYPE] division by zero in const initializer`, exit code 1 | Same static diagnostic; `build` produces no executable |
| `f64`: `1.0e308 * 10.0`, `1.0e308 + 1.0e308`, `-1.0e308 - 1.0e308`, `1.0e300 / 1.0e-300`, `x += 1.0e308` (`x` is `1.0e308`) | Pass | ``[E_RUNTIME] numeric overflow: the result of `…` is not a finite f64`` at that operator |
| `f64::INFINITY + 1.0`, `f64::NAN + 1.0`, `1.0 / f64::NAN` | Pass | Same overflow diagnostic |
| `f32`: `3.0e38 * 10.0`, `3.0e38 + 3.0e38`, `-3.0e38 - 3.0e38`, `3.0e38 / 0.001`, `x += 3.0e38` (`x` is `3.0e38`) | Pass | ``… the result of `…` is not a finite f32`` |
| `1.0 / f64::INFINITY == 0.0`, `1.0e-300 / 1.0e300 == 0.0` | Pass | Prints `true` and continues execution, exit code 0 |
| `f64`: `a % b` | ``[E_TYPE] operator `%` needs two i32 operands, got f64 and f64; …`` | Same static diagnostic |

### ANO-008 Reproduction

As in ANO-007, written in a `text` block.

```text
module unused;

struct Probe {
    fn echo<T>(&self, v: T) -> T {
        let x = undeclared_name;
        v
    }
}

fn main() {
    let probe = Probe {};
    io::println(1);
}
```

This source was saved as `unused.sal` and run with the implementation at `f6b13fe` (macOS arm64). Results:

| Variant | `salus check` | `salus run` |
|---|---|---|
| Source as above (`echo` not called) | No output, exit code 0 | `1`, exit code 0 |
| Replace `io::println(1);` with `io::println(probe.echo::<i32>(7));` | ``unused.sal:5:17: [E_NAME] unknown name `undeclared_name`; …``, exit code 1 | Same diagnostic, exit code 1 |
| Replace `fn echo<T>(&self, v: T) -> T` with `fn echo(&self, v: i32) -> i32` (not called) | Same `5:17` `E_NAME`, exit code 1 | Same diagnostic, exit code 1 |
| Replace line 5 with `let x: i32 = true;` (not called) | No output, exit code 0 | `1`, exit code 0 |
| Replace `io::println(1);` in the variant above as in row 2 | `unused.sal:5:22: [E_TYPE] let x expects i32 but receives bool`, exit code 1 | Same diagnostic, exit code 1 |

Under 02 §2.7, rows 1 and 4 should also emit diagnostics at the definition site (line 5).

On 2026-11-29, the same five variants were re-run on the fixed implementation (macOS arm64). `run --engine mir` and `build` also produce the same diagnostics and exit code 1 as `check`.

| Variant | `salus check` | `salus run` |
|---|---|---|
| Source as above | ``unused.sal:5:17: [E_NAME] unknown name `undeclared_name`; …``, exit code 1 | Same diagnostic, exit code 1 |
| Call `echo::<i32>(7)` | Same `5:17` `E_NAME`, exit code 1 | Same diagnostic, exit code 1 |
| Remove the type parameter | Same `5:17` `E_NAME`, exit code 1 | Same diagnostic, exit code 1 |
| Replace line 5 with `let x: i32 = true;` | `unused.sal:5:22: [E_TYPE] let x expects i32 but receives bool`, exit code 1 | Same diagnostic, exit code 1 |
| Call `echo::<i32>(7)` in the variant above | Same `5:22` `E_TYPE`, exit code 1 | Same diagnostic, exit code 1 |

When called, running `check --max-errors 5` still emits the `5:17` diagnostic only once.

### ANO-009 Reproduction

As in ANO-007, written in a `text` block.

```text
module ano;

fn main() {
    let p = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);
    let q = Affine::<Ras, Lps>::flip_xy() * p;
    io::println(q.distance(q));
}
```

This source was saved as `ano.sal` and run with `salus check` on the implementation at `4306fe4` (macOS arm64). `run --engine ast`, `run --engine mir`, and `build` produce the same diagnostic and exit code 1.

| Variant | `salus check` |
|---|---|
| Source as above | ``ano.sal:5:43: [E_SPACE] Affine<Ras,Lps> transforms points in Ras but the point is Point3<Lps>; use `Affine::<Lps,Lps>::flip_xy()` or transform the point into Ras first``, exit code 1 |
| Change `Lps` on line 4 to `Ras`, and `Affine::<Ras, Lps>` on line 5 to `Affine::<Lps, Ras>` | At the same location: ``… but the point is Point3<Ras>; use `Affine::<Ras,Ras>::flip_xy()` or transform the point into Lps first``, exit code 1 |
| Follow the hint and change line 5 to `let q = Affine::<Lps, Lps>::flip_xy() * p;` | ``ano.sal:5:13: [E_SPACE] `Affine::<Lps,Lps>::flip_xy` would map a frame onto itself; flip_xy converts between different frames, e.g. Affine::<Ras,Lps>::flip_xy() or Affine::<Lps,Ras>::flip_xy()``, exit code 1 |

As the third row's diagnostic states, `flip_xy` converts between two different frames, so the hints in rows 1 and 2 do not point to a valid transform.

Results on the fixed implementation on 2026-11-29 (macOS arm64) are as follows. The diagnostic location and code are unchanged.

| Variant | Result |
|---|---|
| Source as above | ``ano.sal:5:43: [E_SPACE] Affine<Ras,Lps> transforms points in Ras but the point is Point3<Lps>; the point is already in Lps, so drop the transform, or use `Affine::<Lps,Ras>::flip_xy()` to convert it into Ras``, exit code 1 |
| Variant from row 2 | At the same location: ``… but the point is Point3<Ras>; the point is already in Ras, so drop the transform, or use `Affine::<Ras,Lps>::flip_xy()` to convert it into Lps``, exit code 1 |
| Follow hint 1: change line 5 to `let q = p;` | `check` passes; `run --engine ast` and `run --engine mir` print `0 mm`, exit code 0 |
| Follow hint 2: change line 5 to `let q = Affine::<Lps, Ras>::flip_xy() * p;` | `check` passes; `run --engine ast`, `run --engine mir`, and the binary after `build` print `0 mm`, exit code 0 |

### ANO-010 Reproduction

As in ANO-007, written in a `text` block.

```text
module ano;

fn store(raw: i32) -> Result<void> {
    let byte = u8::try_from(raw)?;
    io::println(byte);
}

fn outer() -> Result<void> {
    var pending = store(300);
    pending = store(7);
    pending?;
}

fn main() {
    match outer() {
        Ok(()) => io::println("success"),
        Err(_) => io::println("failed"),
    }
}
```

This source was saved as `ano.sal` and run with `salus check`, `run --engine ast`, and `run --engine mir` on the implementation at `6540fad` (macOS arm64).

| Variant | Result at `6540fad` |
|---|---|
| Source as above | `check` passes; both AST and MIR print `7`, `success`, exit code 0 |
| Insert three lines `if false {`, `pending?;`, `}` after line 9 (handled on one branch only) | `check` passes; both AST and MIR print `7`, `success`, exit code 0 |
| Replace lines 9–11 with `var pending = store(7);`, `pending?;`, `pending = store(300);` (last value unread) | `check` passes; both AST and MIR print `7`, `success`, exit code 0 |
| Append `pending?;` to the variant in row 3 (control) | `check` passes; both AST and MIR print `7`, `failed`, exit code 0 |
| Append `return Ok(());` to the variant in row 3 (explicit exit) | `check` passes; both AST and MIR print `7`, `success`, exit code 0 |

Results on the fixed implementation on 2026-12-06 (macOS arm64) are as follows. `check`, `run --engine ast`, and `run --engine mir` emit the same diagnostic and exit code 1 with no stdout.

| Variant | Result |
|---|---|
| Source as above | ``ano.sal:10:5: [E_TYPE] unused Result in `pending` is overwritten; handle it or discard it with `let _ = pending;` on every path before assigning`` |
| Variant from row 2 | ``ano.sal:13:5: [E_TYPE] unused Result in `pending` is overwritten; …`` (overwriting assignment) |
| Variant from row 3 | ``ano.sal:11:5: [E_TYPE] unused Result assigned to `pending`; handle it or discard it with `let _ = pending;` `` |
| Variant from row 4 (control) | `check` passes; both AST and MIR print `7`, `failed`, exit code 0 |
| Variant from row 5 | Same as row 3: ``ano.sal:11:5: [E_TYPE] unused Result assigned to `pending`; …`` |

### ANO-011 Reproduction

As in ANO-007, written in a `text` block. The base source (`noput.sal`) is as follows:

```text
module probe_noput;

struct Store {
    id: i32;
}

fn main() {
    let store = Store { id: 1 };
    let handler = async |req: i32| {
        store.put(req).await;
    };
    io::println("done");
}
```

Ran `salus check` on the implementation at `3f45ee8` (macOS arm64). All variants exit with code 1.

| Variant | Result |
|---|---|
| Source as above | ``noput.sal:9:19: [E_TYPE] capturing owned value `store` in an async closure is not supported`` |
| Add `async fn put(&self, req: i32) { io::println(req); }` to `Store` | ``withput.sal:10:19: [E_BORROW] an async closure cannot capture a borrow of `store` `` (expected borrow diagnostic) |
| Replace closure body with `let n = store.nofield;` (missing field) | ``nofield.sal:9:19: [E_TYPE] capturing owned value `store` in an async closure is not supported`` (same owned-capture diagnostic) |
| Replace closure body with `let n = store.id;` (existing field) | ``field.sal:9:19: [E_BORROW] an async closure cannot capture a borrow of `store` `` |
| Replace closure body with `nofn(req);` (undeclared function unrelated to capture) | ``freefn.sal:10:9: [E_NAME] unknown function `nofn`; …`` (correct diagnostic) |
| Call `store.put(1);` directly in `main` without a closure | ``direct.sal:9:11: [E_NAME] Store has no method `.put()` `` (correct diagnostic) |
| Change closure to sync `\|req: i32\| { store.put(req); }` | ``sync.sal:10:9: [E_BORROW] a non-capturing closure cannot capture `store`; pass it as a parameter``. Same diagnostic even if `put` is declared. Because plain sync closures disallow capture altogether, the rejection reason is valid, though `E_NAME` is not reported |
| Change closure to `move \|req: i32\| { store.put(req); }` | ``move.sal:10:15: [E_NAME] Store has no method `.put()` `` (correct diagnostic) |
| Change closure to `async move \|req: i32\|` | ``amove.sal:9:19: [E_SYNTAX] keyword 'async' cannot start an expression; …`` (form unsupported, so not comparable) |

When an async closure captures two local values—one used via a shared-receiver method and the other via an undeclared method—only the single shared-borrow `E_BORROW` is reported regardless of use order or declaration order. If neither value has the method, only the single `E_TYPE` for the first-used value is reported. In the README line 65 comparison, this priority explains why `quarantine`'s `E_BORROW` fired even though `journal.receive(…)` in the same closure was undeclared.

### ANO-012 Reproduction

As in ANO-007, written in a `text` block. Checked by varying only line 10 of the base source.

```text
module fm;
struct Message { number: i32; }
struct Queue {
    sum: i32;
    fn push(&mut self, msg: Message) { self.sum += msg.number; }
    fn peek(&self, msg: Message) -> i32 { self.sum + msg.number }
}
fn main() {
    var queue = Queue { sum: 0 };
    let sender = move |msg: Message| queue.push(msg);
}
```

Ran `salus check` and `salus run --engine ast` on the implementation at `4c66154` (macOS arm64). Both commands produced identical exit codes and diagnostics.

| Line 10 (and Line 11) | Result |
|---|---|
| `let sender = move \|msg: Message\| queue.push(msg);` (uncalled) | Exit 1. ``10:5: [E_TYPE] a FnMut closure must be bound with var`` |
| `var sender = move \|msg: Message\| queue.push(msg);` (uncalled) | Exit 0 |
| `let reader = move \|msg: Message\| queue.peek(msg);` (does not mutate captured value) | Exit 0 |
| Bound with `let` and called on line 11 with `sender(Message { number: 3 });` | Exit 1. Same line 10 col 5 (binding site) diagnostic as when uncalled; also rejected under 02 §2.9's wording |
| Bound with `var` and called on line 11 | Exit 0 |
| Without `move`: `let sender = \|msg: Message\| queue.push(msg);` | Exit 1. ``10:33: [E_BORROW] a non-capturing closure cannot capture `queue`; pass it as a parameter`` (capturing in plain closures is outside supported scope) |
| Without `move`, bound with `var` | Exit 1. ``10:5: [E_TYPE] a closure requires an unannotated local let binding in a function`` |

Whether called or not, the diagnostic is emitted at the binding site rather than the call site.

### Closure Evidence Comparison for Pending-Fix-Verification Items (2026-12-06, Issue #100)

On 2026-12-06, at baseline commit `e8904c9` (macOS arm64), the fix commits, regression commands, re-run results, and remaining closure requirements were compared for the 9 items pending fix verification (`ANO-001`, `002`, `005`–`011`). Unresolved observations `ANO-003` (#12, open), `ANO-004` (#13, environment limit), and `ANO-012` (open, awaiting design/implementation choice) are separated from this set.

| Item | Fix Commit | Reproduction / Regression Command | `e8904c9` Re-run Result | Independent Re-verification | Remaining Closure Requirements (`kcenon` Judgment) |
|---|---|---|---|---|---|
| `ANO-001` | `28d97df` | `python3 -IB tests/unit/test_frontend.py` (`test_pattern_header_with_native_compiler`) | Pass (3/3) | Confirmed in P0 completion record | `kcenon` severity confirmation & closure record (Linux Clang re-verification requires CI/Linux environment) |
| `ANO-002` | `a510786` | `python3 -IB tests/unit/test_frontend.py` (`format_pieces: 4 passed`) | Pass (3/3) | Confirmed in P0 completion record | `kcenon` severity confirmation & closure record |
| `ANO-005` | `32f4230` | `python3 -IB tests/claims/test_claims.py` (`CL-32/accept-lossless.sal`) | Pass (4/4, AST/MIR/native) | Resolved in separate-session narrow re-verification | `kcenon` severity confirmation & closure record |
| `ANO-006` | `32f4230` | `python3 -IB tests/claims/test_claims.py` (`tests/claims/CL-08/`) | Pass (4/4, AST/MIR/native) | Resolved in separate-session narrow re-verification | `kcenon` closure record (severity "Critical" confirmed on 2026-11-30) |
| `ANO-007` | `eb01755` (doc alignment) | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_runtime` | Pass (`f64-division-by-zero`, `f64-zero-over-zero`) | 2026-11-30 separate-session full-row re-run | `kcenon` severity confirmation, closure record, and decision on registering 03 §3.3 float rule as a claim |
| `ANO-008` | `a07a6d1` | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_types -k test_names` | Pass (all definition-site reject/accept/single-diagnostic cases) | 2026-12-07 separate-session re-verification complete (`75098fd`, check/AST/MIR/native match) | `kcenon` severity confirmation & closure record |
| `ANO-009` | `a07a6d1` | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_match_unit_space_phi_move` | Pass (`E_SPACE-transform-wrong-source`, `OK-transform-wrong-source-hints`) | 2026-12-07 separate-session re-verification complete (`75098fd`, check/AST/MIR/native match) | `kcenon` severity confirmation & closure record |
| `ANO-010` | `3f45ee8` | `python3 -IB tests/claims/test_claims.py` (`CL-08`), `test_diagnostics_catalog.py -k test_types` | Pass (9 CL-08 cases + 3 catalog cases) | 2026-12-07 separate-session re-verification complete (`75098fd`, check/AST/MIR/native match) | `kcenon` severity confirmation ("Critical" provisional) & closure record |
| `ANO-011` | `f2a6480` | `test_diagnostics_catalog.py -k test_names`, `tests/doc/test_compiler_examples.py` | Pass (2 catalog cases + 81/81 source comparisons) | 2026-12-07 separate-session re-verification complete (`75098fd`, check/AST/MIR/native match) | `kcenon` severity confirmation & closure record |

All 9 items pass regression tests at the current baseline (`75098fd`, macOS arm64). In a separate session on 2026-12-07, 12 reproduction and control cases for `ANO-008`–`ANO-011` were directly executed across all 4 paths—`salus check`, `run --engine ast`, `run --engine mir`, and `build` (plus running the native binary for passing control cases)—confirming identical diagnostics (line/column/code), outputs, and exit codes. Because the closure procedure (08 §8.3.3, §8.11) still requires `kcenon`'s severity confirmation and closure record, all 9 items retain the "Pending fix verification" status.

#### Independent Re-verification Results for `ANO-008`–`ANO-011` (2026-12-07, Baseline `75098fd`, macOS arm64)

| Item | Re-verification Case | `check` | `run --engine ast` | `run --engine mir` | `build` / Native Run | Match |
|---|---|---|---|---|---|---|
| `ANO-008` | Uncalled generic method with undeclared name (`unused.sal`) | Exit 1, `5:17 [E_NAME]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-008` | Uncalled generic method with type error (`unused_type.sal`) | Exit 1, `5:22 [E_TYPE]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-008` | Called generic method (`called.sal`) | Exit 1, `5:17 [E_NAME]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-009` | Source coordinate frame mismatch (`ano.sal`) | Exit 1, `5:43 [E_SPACE]` (updated hint wording) | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-009` | Apply hint 1: drop transform (`ano_h1.sal`) | Exit 0 | Exit 0, `0 mm` | Exit 0, `0 mm` | Build succeeded, run `0 mm` (exit 0) | Match |
| `ANO-009` | Apply hint 2: `Affine::<Lps, Ras>` (`ano_h2.sal`) | Exit 0 | Exit 0, `0 mm` | Exit 0, `0 mm` | Build succeeded, run `0 mm` (exit 0) | Match |
| `ANO-010` | Overwriting unread `Result` (`ano10.sal`) | Exit 1, `10:5 [E_TYPE]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-010` | Last-assigned `Result` unread (`ano10_last.sal`) | Exit 1, `11:5 [E_TYPE]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-010` | Normal handling control (`ano10_ok.sal`) | Exit 0 | Exit 0, `7` / `failed` | Exit 0, `7` / `failed` | Build succeeded, run `7` / `failed` (exit 0) | Match |
| `ANO-011` | Async closure undeclared method (`noput.sal`) | Exit 1, `10:15 [E_NAME]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-011` | Async closure nonexistent field (`nofield.sal`) | Exit 1, `10:23 [E_NAME]` | Identical | Identical | Build rejected, identical diagnostic | Match |
| `ANO-011` | Control with declared `put(&self)` (`withput.sal`) | Exit 1, `12:19 [E_BORROW]` | Identical | Identical | Build rejected, identical diagnostic | Match |

#### `ANO-012` Direction Options Comparison and Recommendation (`FnMut` `let` Binding Rule)

| Comparison Axis | Option ① (Recommended): Align Docs to Binding Rule | Option ②: Change Implementation to Call-Site Rejection |
|---|---|---|
| Files to change | Update `docs/02-syntax.md` §2.9 (lines 246, 270) to "`FnMut` closures are bound with `var`"; supplement diagnostic description in `spec/diagnostics.md` | Relax binding rejection at `compiler/prototype/engine.cpp:4176` + add call-site rejection for immutable `FnMut` bindings; update `docs/guide/language.md` and `docs/prereg/p1a-doc-typecheck.md` |
| Test impact | No changes needed to 3 existing test locations (`tests/unit/frontend.cpp:1641,1645`, `tests/prototype/test_cli.py:4799`, `tests/doc/test_compiler_examples.py:505-510`) (zero regression risk) | Must update expected results in 3 existing test locations + write new call-site rejection regression tests |
| Safety and consistency | Forces mutable state to be declared explicitly (`var`) at declaration time, preventing confusion from mutable closures hidden in immutable bindings; matches the guide and records | Similar to Rust's allowance of uncalled `let f = ...`, but diverges from the Salus guide, and allowing uncalled `FnMut` has little practical benefit |

- **Recommendation**: **Option ①** — the binding rule in the prototype and guide is more conservative and safer, and consistency can be achieved by updating two lines of documentation plus the diagnostic spec. Final direction will be applied after `kcenon`'s decision.

#### Owner (`kcenon`) Final Judgment Table (Issue #100)

| Item | Current Status | Independent Re-verification | Recommended Judgment | Unexecuted Environment Limits | `kcenon` Decision |
|---|---|---|---|---|---|
| `ANO-001` | Pending fix verification | Confirmed in P0 completion record | Confirm severity, then `Closed` | Linux x86-64 Clang rebuild requires CI/Linux environment | [ ] Closed / [ ] Defer |
| `ANO-002` | Pending fix verification | Confirmed in P0 completion record | Confirm severity, then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-005` | Pending fix verification | Confirmed resolved in separate session | Confirm severity, then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-006` | Pending fix verification | Confirmed resolved in separate session | `Closed` (Critical confirmed) | None | [ ] Closed / [ ] Defer |
| `ANO-007` | Pending fix verification | 2026-11-30 full-row re-verification | Confirm severity, then `Closed` + decide whether to register 03 §3.3 float rule as a claim | None | [ ] Closed / [ ] Defer |
| `ANO-008` | Pending fix verification | 2026-12-07 3-engine re-verification | Confirm severity, then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-009` | Pending fix verification | 2026-12-07 3-engine re-verification | Confirm severity, then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-010` | Pending fix verification | 2026-12-07 3-engine re-verification | Confirm severity ("Critical"), then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-011` | Pending fix verification | 2026-12-07 3-engine re-verification | Confirm severity, then `Closed` | None | [ ] Closed / [ ] Defer |
| `ANO-012` | Open | 2026-12-07 impact analysis complete | Adopt Option ① (align docs to binding rule) | None | [ ] ① / [ ] ② |

Past design findings and their basis revisions are in [Conservative Review](09-conservative-review.md). Current product risk or gate passage cannot be determined solely from the items in this list and their point-in-time status.
