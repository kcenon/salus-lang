# Resolving Diagnostics

> **Language**: **English** | [한국어](diagnostics.ko.md)

A diagnostic is a single line of the form `file:line:col: [CODE] description`. Lines and columns are 1-based, and columns count Unicode characters. This document summarizes common causes and fixes by code. Official code definitions are in [spec/diagnostics.md](../../spec/diagnostics.md).

```text
dose.sal:4:27: [E_UNIT] cannot add f64[mg] and f64[g]; both measure the same dimension at a different scale and Salus never converts implicitly; convert explicitly with `as f64[mg]`
```

- By default, `check` reports only the first error. Pass `--max-errors N` to report up to N independent errors. If the body of a local function with a resolved signature has an error, subsequent statements are still checked.
- If any static diagnostic ("Check-Phase Diagnostics" below) occurs, the program does not run and exits with code 1.
- Only `E_RUNTIME` occurs at runtime. Any output produced before the panic remains, and the exit code is 1.

## Check-Phase Diagnostics

### E_SYNTAX — Invalid syntax

| Common cause | Fix |
|---|---|
| Missing `module name;` on the first line of the file | Add the module declaration as the first declaration |
| Missing expression or semicolon (`total += ;`) | Fill in what is missing at the indicated column |
| Struct literal written directly in an `if` or `for` header | Wrap it in parentheses, e.g. `(Feed { … })` |
| Used syntax that is not yet implemented | Check [Syntax Not Yet Available](language.md#syntax-not-yet-available) |

### E_NAME — Name not found

Check spelling, capitalization, and `import` statements. Functions from another module are called as `module_tail::fn`. If imported with an alias (`import a.b as x;`), you must use the alias. This also triggers if you use a nonexistent variant of `task::Priority`.

### E_TYPE — Type mismatch

| Message | Cause and fix |
|---|---|
| `cannot assign to immutable binding … declare it with var` | Assigned to a `let` binding. Declare it with `var` |
| `operator … needs two i32 operands … got f64 and i32` | Mixed an `i32` operand with a `f64` value or decimal literal (`1.0`). Convert intentionally (`as f64`) or keep both sides `i32` |
| `unused Result; handle it or bind it with let _ =` | Discarded a `Result`. Handle it with `match` or `?`, or explicitly discard with `let _ = …;` |
| ``unused Result bound to `saved` `` · `unused owned future bound to …` | Bound to a name and never read. Handle that binding with `match`, `?`, or `.await`. To discard intentionally, use `let _ = …;` instead of naming it |
| ``unused Result in `pending` is overwritten`` · ``unused Result assigned to `pending` `` | A `Result` stored in a `var` was overwritten on some path without being read (first), or the last assigned value was never read before leaving the `var`'s declaring scope or exiting via `return`, `break`, or `continue` (second). Handle it with `match` or `?` on every branch before reassigning, or discard with `let _ = pending;`. Inside loops, read it before the next iteration's assignment. Owned futures report `unused owned future in …` and are handled with `.await` |
| ``discard with `let _ =` `` | Discarded a `Result` or future using a different form such as `var _ = …;` or `let _ \| _ = …;`. Write `let _ = …;` |
| `cannot cast … without losing values` | The source type contains values the target cannot represent (`i32 as f32`, `i64 as f64`, `u32 as i32`). Checked by type even if the current value is small. Use a wider target (`f64`) or check with `try_from` |
| `array index expects i32` | The index expression is not `i32` |
| `contract predicate expects bool` | A `pre`, `post`, or `assert` condition is not `bool` |
| Out-of-range integer literal | Passed a value like `2147483648` to `i32` or `256` to `u8` |
| ``constant is outside `HeartRate` range 0..=350`` | A range-type constant (`HeartRate::of(400)`) is out of range. Fix the value, or use `HeartRate::new(…)` returning `Result` if the value is determined at runtime |
| `expects Code<Loinc> but receives Code<Snomed>` | Mixed code systems. Pass a code from the expected system |
| `a LOINC literal has an invalid Mod 10 check digit` | The code spelling is wrong. Likely a transcription typo — re-check against the source terminology |
| `… is an async function; await the call directly …` | Called an async function without awaiting it. Append `.await` or `spawn` it inside a task scope |
| `expects F but receives G` (two range types with the same bounds) | Range types with different names are distinct types. Construct a value of the receiving type |
| I/O inside a contract or CPU job | Contract predicates and functions submitted to `spawn_parallel` cannot perform external effects |

### E_UNIT — Unit mismatch

| Situation | Fix |
|---|---|
| Same dimension, different scale (`mg` and `g`) | Convert one side with `as f64[mg]`. There is no implicit conversion |
| Different dimensions (`mg` and `mL`) | The formula is wrong. Multiply or divide by a bridging quantity such as concentration or density |
| Mismatch with return type unit | Convert the result with `as` to the return unit, or fix the signature |
| Added two temperature points | Add a temperature difference (`K`) to a point. Subtract two points to obtain a difference |
| Array elements have different units | Convert elements to a common unit |
| `integer unit conversion would divide and could lose a remainder` | Converted an integer quantity to a larger unit (`i32[ms]` → `i32[s]`). Compute in the smaller unit, or use `f64` quantities if rounding is acceptable |
| `forbidden unit abbreviation 'cc' …; use 'mL' instead` | Forbidden abbreviation. Replace with the suggested UCUM unit |

### E_SPACE — Coordinate frame mismatch

`Point3<Lps>` and `Point3<Ras>` were used together. Convert one side first as suggested by the message: `Affine::<Ras, Lps>::flip_xy() * point`.

### E_PHI — Plaintext output of a protected value

A value wrapped in `Phi::new(…)` was passed to `io::println`, `log::info`, `f"…"` interpolation, a plain string function, or a string pattern. Remove the protected value from the message and keep only non-identifying content such as status or counts.

### E_MOVE — Use of a moved value

| Message | Fix |
|---|---|
| `use of moved value 'x'` | `x` was used after being passed to a function, assigned to another binding, passed to a `self`-receiver method, destructured from a tuple, or captured by a `move` closure. Borrow with `&x` if read-only access suffices, have the function return the value, or extract needed fields before moving |
| `loop may move 'x' more than once` | The same value is moved on every loop iteration. Create a fresh value each iteration or borrow it |

### E_BORROW · E_LIFETIME — Borrow rule violation

| Diagnostic | Cause | Fix |
|---|---|---|
| `E_LIFETIME` | Returned a reference to a local value from a function or let it escape its owner's block | Return an owned value (`String`) instead of a reference |
| `E_BORROW` `cannot change … while a shared … reference is live` | Moved or reassigned the owner while a borrow was active | Move or modify after the reference is no longer used |
| `E_BORROW` `a non-capturing closure cannot capture …` | A closure or local function referenced an outer local variable | Pass the needed values as parameters, or use a `move \|…\| …` closure |
| `E_BORROW` (method arguments) | Evaluating arguments to an `&mut self` method read or modified fields of the same receiver | Read the needed values into local variables before the call |
| `E_BORROW` `cannot change a Vec while it is borrowed for iteration` | Called `push` or `remove` on a `Vec` inside `for x in &values` | Mutate after the loop finishes, or use `retain` |
| `E_BORROW` ``cannot move … out of a shared borrow with `*` `` | Tried to dereference with `*` a struct, string, or borrowed enum bound by matching a borrowed element | Read its fields or pass it as a shared parameter. `*` is only supported on `bool`, `i32`, `i64`, `f32`, and `f64` bindings. Using `*` on a non-reference yields `E_TYPE` ``cannot dereference … that is not a reference``; using `*` on a borrowed binding of an unsupported type (`u8`, range types, `str`, etc.) yields `E_TYPE` ``dereferencing borrowed … is not supported yet`` |
| `E_BORROW` (other) | Patterns not yet accepted by Phase-1 borrow checking, such as storing references in structs or passing them to tasks | Pass by value or transfer ownership |

### E_MATCH — Non-exhaustive pattern match

| Message | Fix |
|---|---|
| `non-exhaustive match: missing 5` · `missing Job::Held` | Add an arm handling the reported value or variant. A guarded arm (`if`) must still have a fallback when the guard is false |
| `missing other strings` | A string `match` requires a `_ =>` wildcard arm |
| `unreachable match arm` | An earlier arm already matches everything. Reorder or remove the arm. If an earlier arm wrote an unqualified variant like `Idle =>`, it acted as a catch-all name binding; qualify it as `Job::Idle` (only `Some`, `None`, `Ok`, and `Err` may omit the enum name) |
| `the else block of a pattern binding must exit` | The `else` block of `let … else { }` must terminate with `return`, `break`, or `continue` |

### E_MIR — Not yet supported by the MIR lowering pass

`check` and AST execution succeed, but `run`, `build`, and `debug` cannot lower that construct yet. Use the AST interpreter (`salus run --engine ast`), or rewrite the indicated construct into a supported form.

### E_AST — Outside the frozen AST interpreter feature set

The AST interpreter is frozen at its bounded comparison feature set ([ADR-017](../adr/adr-017-execution-engine-consolidation.md)). `check`, default `salus run` (`--engine mir`), default `salus repl` (`--engine mir`), and `salus build` accept the construct, while `--engine ast` rejects it before any program output and `salus repl --engine ast` rejects the cell before committing it (preserving earlier bindings). Run with default `salus run` (`--engine mir`), default `salus repl` (`--engine mir`), `salus build`, or `salus repl --engine native`.

### E_PROFILE — Safety class profile rule violation

Triggered by `#![safety_class(A|B|C)]` profile rules:

- Importing a lower safety-class module from a higher-class module (for example Class B importing Class A `salus.net`) — isolate lower-class boundaries in the permitted class or align module classes.
- Calling `dev::*` or `#[test]` functions from product code — move development helpers behind tests or `dev` modules.
- Class C profile restrictions: using `async fn`/`task::*`, explicit `panic()`, `.unwrap()`/`.expect()`, recursion, bare `f32`/`f64` fields in exported types, dynamic allocation/formatting outside `#[init]`, calling `#[init]` inside loops or non-`#[init]`/`main` functions, or loops without static bounds or `#[bounded(N)]`. Note that `unsafe` blocks inside Class C report `E_TYPE` and forbidden plaintext network primitives report `E_PHI`.

## Module and Project Diagnostics

| Code | Cause | Fix |
|---|---|---|
| `E_MODULE_NOT_FOUND` | `a/b.sal` for `import a.b;` does not exist under the module root, or `salus.*` stdlib files are missing next to the binary | Verify local module files match the entry path; for `salus.*` imports, ensure `share/salus/stdlib` is installed alongside `bin/salus` (via `install.sh`) or set `SALUS_STDLIB_DIR` / `SALUS_HOME` |
| `E_MODULE_NAME` | The file's `module` declaration does not match the imported name (case-sensitive) | Make them match |
| `E_MODULE_CYCLE` | Modules import each other in a cycle | Extract the shared part into a third module |
| `E_MODULE_PRIVATE` | Accessed a non-`export`ed item or private field of another module | Mark the definition `export` or go through a public function |
| `E_MODULE_QUALIFIER` | A qualifier (alias or last segment) collides with another import or a built-in name (`io`, `text`, etc.) | Assign an alias with `import … as alias;` |
| `E_MODULE_UNSUPPORTED` | Unsupported module operation: aliasing/selective-importing/re-exporting built-in `std`/`med` libraries, using local imports on directory-less `--stdin` / `repl` / `trace --impact`, or outdated debug editor protocol | Remove alias/selective/re-export syntax on built-in modules, supply a real file/project root, or negotiate editor `sources` support |
| `E_PROJECT` | A `.salproj` directive is misspelled, unknown, or duplicated | Use only supported directives (`entry`, `checks`, `requirements`, `runtime_backend`, `kcenon_adapters`, `report`, `report_format`) at most once each |
| `E_PROJECT_IO` | Cannot read the `.salproj` file (exit code 2) | Check the file path |

## Test, Traceability, Evidence & Sealed Diagnostics

| Code | Cause | Fix |
|---|---|---|
| `E_TEST_DIFF` | The same test produced different results across AST, MIR, and native | Likely a compiler/runtime bug. Report the source and all three outputs together |
| `E_TEST_NONE` | No `#[test]` functions found in the selected scope | Add tests or check the path and `--filter` |
| `E_TRACE_IMPLEMENTATION` | A requirement ID in the list has no `#[req]` or `#[risk_control]` implementation | Annotate the implementing function |
| `E_TRACE_TEST` | No test has `#[verifies]` for that ID | Annotate a test with `#[verifies]` |
| `E_TRACE_PUBLIC` | A public implementation function lacks `#[req]` | Link it to a requirement |
| `E_TRACE_CONFLICT` | The same ID was declared with conflicting kinds or hazards | Unify the declarations |
| `E_TRACE_IO` · `E_TRACE_EMPTY` · `E_TRACE_INVENTORY` · `E_TRACE_DUPLICATE_TEST_ID` | Requirements/source file could not be read, contained no IDs, had invalid inventory syntax, or declared duplicate `test_id` | Fix file path, add trace IDs, fix inventory lines, or make `test_id` values unique |
| `E_TRACE_EVIDENCE` · `E_TRACE_EVIDENCE_UNKNOWN_ID` · `E_TRACE_EVIDENCE_FAILED` | External `--evidence` report failed schema validation, referenced an unknown ID, or reported a non-passing result | Regenerate valid evidence JSON with known IDs and passing checks |
| `E_IMPACT_GIT` | `salus trace --impact` failed to inspect Git history/diff | Run inside a valid Git worktree with accessible base commits |
| `E_EVIDENCE_USABILITY` | `salus evidence` detected missing or invalid `usability_notes` fields (`formative_usability`, `representative_user_participants`, `residual_use_risks`, `manufacturer_duties`) | Provide complete IEC 62366 usability metadata in the evidence input |
| `E_SEALED_TTL` · `E_SEALED_EXPIRED` | `salus seal`/`unseal` retention was outside `1..=90` days, metadata was malformed, or the sealed bundle's TTL expired | Specify `--retention` in `1..=90` days or purge the expired sealed diagnostic bundle |

## Lint and Runtime Warnings

| Code | Cause | Fix |
|---|---|---|
| `W_MED_UNSAFE_BLOCK` | `salus lint` flagged an `unsafe` block requiring clinical safety review before release | Review the FFI/pointer boundary and record sign-off in the release audit manifest |
| `W_MED_FLOAT_EQ` | `salus lint` flagged direct `==` / `!=` comparison on floating-point values | Compare the absolute difference against an explicit tolerance |
| `W_MED_PHI_REVEAL_TO_OUTPUT` | `salus lint` flagged `.reveal(...)` passed directly to `io::println` or `log::info` | Route through an explicit display/masking policy instead of logging revealed plaintext |
| `W_MED_PLAINTEXT_NO_REASON` | `salus lint` flagged `#[allow(plaintext)]` with a missing or whitespace-only `reason = "..."` | Supply a non-empty `reason = "..."` explaining network isolation and device controls |
| `W_MED_MIXED_SAFETY_CLASS` | `salus lint` flagged multiple IEC 62304 safety classes linked in one program (`CL-13`) | Segregate classes across OS/process boundaries or align `#![safety_class(...)]` directives |
| `W_FP_ENV` | Native runtime detected that an `extern "C"` call mutated the x87/SSE/FPSR rounding mode or FTZ/DAZ state and restored the previous environment | Inspect the foreign C function and restore floating-point state before returning |

## Runtime Diagnostics: E_RUNTIME

The program reached an unrecoverable state and halted (panicked). Live values run their destructors, and the program exits with code 1.

| Message | Cause | Fix |
|---|---|---|
| `i32 overflow in +` | Integer arithmetic overflowed | Use a wider type (`i64`) or bound inputs with `pre` |
| `i32 division by zero` | Divided by zero (also when the right operand of `%` is 0) | Check before dividing; you can use short-circuit `&&` like `x > 0 && total / x >= 3` |
| `i32 overflow in %` | Remainder whose quotient overflows `i32`, such as `-2147483648 % -1` | As with `/`, avoid dividing the minimum value by −1 |
| `division by zero` | Divided a floating-point value (`f64` or `f32`, including unit quantities) by `0.0` or `-0.0` (including `/=`), or computed `0.0 / 0.0`. Salus never returns infinity or NaN. `1.0 / 0.0` in a module `const` initializer is rejected at check time with `E_TYPE` (`division by zero in const initializer`) | Check the divisor before dividing, just as with integers |
| `numeric overflow: the result of * is not a finite f64` | Floating-point arithmetic (including `+=`) produced infinity or NaN (overflow, adding `f64::NAN`, etc.). `*` may be any operator and `f64` may be `f32` | Bound inputs with `pre`, and filter special values with `is_finite()` before computing |
| `array index out of bounds` · `Vec index out of bounds` (at the opening `[`) | Index is negative or `>= len()` | Express caller responsibility with `pre(index >= 0)` and `pre(index < items.len())` |
| `assertion failed` | An `assert` predicate evaluated to false | An assumption was violated. Run with `panic on` in the debugger to inspect values |
| `precondition failed in f` | The caller of `f` violated a `pre` contract | Fix the caller |
| `postcondition failed in f` | The body of `f` violated its `post` contract | Fix the function body |
| `task deadlock: task 0 blocked on receive` | All tasks are waiting on each other | Check channel send/receive pairing and capacity; inspect ordering with `--trace-tasks` |
| `double panic while unwinding` | A destructor panicked while already unwinding a panic | Remove fallible operations from destructors |

To investigate a panic, enter `panic on` and then `c` in `salus debug` to stop before unwinding begins. [Debugging and Execution Recording](debugging.md)

## When main returns Err

When `main() -> Result<void>` returns `Err` or `?` propagates an error out of `main`, cleanup runs, the following single line is written to stderr, and the process exits with code 1:

```text
salus: [E_MAIN_ERR] main returned Err
```

The text is fixed and does not print the error payload or location. To report the cause, `match` the error inside `main` and print it yourself.

## Tool Messages

Lines starting with `salus: …` without a `[CODE]` tag indicate tool usage or environment issues (exit code 2), not source errors. Check option spelling, file paths, and whether `clang++` is installed for native builds. If replay prints `cannot read a valid recording`, verify that the same key (`record.key`) used to create the recording is present.
