# G2 MIR Operations vs. Registered Observation Points

> **Language**: **English** | [한국어](g2-mir-inventory.ko.md)

The current prototype's [`mir::Op`](../../compiler/prototype/mir.hpp) was cross-checked against [lowering](../../compiler/prototype/mir_lower.cpp), the [MIR VM](../../compiler/prototype/mir_vm.cpp), and [native LLVM codegen](../../compiler/prototype/mir_llvm.cpp). Task observations were also cross-checked against the [stackful task API](../../compiler/prototype/task_runtime.cpp) and [scheduler](../../compiler/prototype/scheduler.cpp) shared by both engines. The registered scope comprises 16 cases and 24 points in the [G2 plan](../../review/g2-coverage/plan.json). The [harness](../../review/g2-coverage/measure.py) checks source locations, effects, and results with `--trace-mir` and `--trace-result`, adding `--trace-tasks` for concurrency cases. Stripping instrumentation from release artifacts is verified under [separate criteria](../04-dual-execution.md#452-blocking-observation-in-release-binaries-five-layers-and-their-status).

**Direct** means a registered hit tied to the execution or check of that operation; shared hits list the case and variant evidence in the table. **Indirect** means evidence mapped to a specific effect or result by following the executed source and lowering; it does not imply that mutating only that operation would fail the test. **None** means no observation is mapped to the operation in this plan; evidence from separate regression tests is noted below.

## MIR Operations

| MIR Operation | Classification | Registered Points | Current Evidence and Limitations |
|---|---|---|---|
| `Integer` | Indirect | — | Return value `1` in `branch-true`, initial value `0` in atomic operations. Internal constants such as array lengths and enum tags are not distinguished. |
| `Float` | Indirect | — | Literals `2` and `3` passed to `f64` parameters in `argument-order` and result `23` of `a * 10 + b`. Special `f64` values and rounding boundaries are separate. |
| `ExplicitNonfinite` | None | — | Loads explicit special values such as `f64::NAN` and infinity and their unit-annotated bits without checking. This is the only constant path that bypasses `Float`'s non-finite literal panic and is outside the registered set. `test_f64_is_finite_observes_explicit_values_and_units` compares it across all three engines. |
| `FloatMin` | None | — | `f64` `min`. NaN-operand results and single evaluation of both arguments are covered by separate three-engine regressions such as `test_f64_nan_min_max_compare_observe_and_evaluate_operands_once`. Does not emit a registered arithmetic hit. |
| `FloatMax` | None | — | `f64` `max`. Shares the execution path and separate regressions with `FloatMin` and is outside the registered set. |
| `FloatIsNan` | None | — | NaN predicate. Returns `Bool` and emits no hit. `test_f64_nan_min_max_preserve_type_and_finite_check_boundaries` checks boundary values. |
| `FloatIsFinite` | None | — | Finiteness predicate. Explicit special values, units, and width boundaries are checked by `test_f64_is_finite_preserves_width_unit_and_qualifier_boundaries`. Outside the registered set. |
| `Boolean` | Indirect | — | Assertion failure on literal `false` in `unwind-assert`. Comparison results are produced by `Binary`. |
| `String` | Indirect | — | `left`/`right` outputs in `argument-order` and string literals in `drop-normal` audits. Dynamic strings are separate. |
| `Copy` | None | — | Copies in assignment, operand snapshots, and move paths are not checked separately. `Copy` emits no `mir.bind` hit. |
| `Bind` | Direct | `mir.bind` | Result binding in `argument-order`. Variants for owned values, borrowed slots, and rebinding are not distinguished. Slot initialization for closure captures is in a separate regression. |
| `Unary` | Indirect | — | `!completed` and `timeout` output in `timeout-cancel`. Integer negation overflow is not in the registered cases. |
| `Binary` | Direct | `mir.arithmetic`, `panic.integer-div-zero`, `panic.integer-overflow` | `f64` addition/multiplication, `i32` division by zero and addition overflow. Comparisons do not emit arithmetic hits. `ApplyAffine` and `Distance` also use the arithmetic ID, and the integer overflow ID is shared with `Unary`. `i32` `%` also emits the same div-zero and overflow IDs but is not in the registered cases; `test_remainder_truncates_toward_zero_and_panics_like_division_in_every_engine` checks it separately. |
| `ToFloat` | None | — | No registered point for casts from `i32` to `f64`. |
| `Scale` | None | — | Scale factors and affine offsets are not observed as registered arithmetic hits. |
| `ScaleI32` | None | — | Exact scaled conversion for integer quantities. Emits `panic.integer-overflow` on overflow, but the registered case is `Binary` addition. `test_i32_unit_conversion_reports_static_and_dynamic_overflow` distinguishes constant-expression and runtime overflow. |
| `ScaleI64` | None | — | Scaled conversion for `i64` quantities. Uses the same overflow ID as `ScaleI32`; `test_i64_quantity_distinguishes_compile_and_runtime_overflow_and_unit_errors` distinguishes compile-time and runtime overflow. |
| `DurationFromSeconds` | None | — | Rounds `f64` seconds to the nearest integer `Duration`. Non-finite inputs emit unregistered `panic.float-overflow`, and out-of-range values emit `panic.integer-overflow`. `test_duration_explicit_nearest_rounds_exact_binary64_and_diagnoses_errors` checks rounding and both errors. |
| `Protect` | None | — | PHI creation and propagation paths are outside the registered set. |
| `Reveal` | None | — | `Phi<T>::reveal` audited access path is verified across 3 engines in `test_phi_generic.py` (#46). |
| `MakePoint` | None | — | Coordinate construction is outside the registered set. |
| `AffineFlip` | None | — | LPS/RAS transform construction is outside the registered set. |
| `ApplyAffine` | None | — | Engines emit `mir.arithmetic`, but the registered case for that ID is scalar `f64` arithmetic. |
| `Distance` | None | — | Shares `mir.arithmetic`, but no distance operation is in the registered cases. |
| `MakeArray` | Indirect | — | `out-of-bounds` passes two element literals and fails at length-2 bounds. Element ordering and lifetime are not verified by this result. |
| `RepeatArray` | None | — | Initialization and cloning paths for repeat arrays are outside the registered set. |
| `IndexArray` | Direct | `panic.index` | Only the failing `i32` read in `out-of-bounds` is registered. Valid reads, negative/empty arrays, and the shared check ID in `TakeElement` are separate. |
| `TakeElement` | None | — | Successful owned-element move is not registered. Shares its bounds-check ID with `IndexArray`. |
| `ArraySet` | None | — | The registered `panic.index` and `mir.bind` hits come from an array read and a local binding. Writes to Copy and owned arrays use the same IDs and are exercised separately in [array assignment tests](../../tests/prototype/test_array_assign_and_float_range.py). |
| `MakeStruct` | Indirect | — | Field values of `Guard` constructed in `drop-normal` appear in the destructor audit. Partial construction and enum layouts are separate. |
| `Field` | Indirect | — | Destructors in `drop-normal` and `unwind-assert` read `self.label` for auditing. |
| `TakeField` | None | — | Owned field moves and partial moves are outside the registered set. |
| `StoreField` | None | — | Field assignment installs the new value before dropping the previously owned field and emits `mir.bind`. Because `mir.bind` in registered `argument-order` comes from local binding, it is not evidence for this op. Install/drop order is checked by `test_mutable_receiver_replacement_installs_new_field_before_a_panicking_drop`. |
| `Drop` | Direct | `mir.drop.normal`, `mir.drop.unwind` | Registered cases observe `Guard`'s user destructor. Hits use the object construction site and also fire on implicit panic unwinding. Not every `Drop` op or reference release is counted. |
| `ArcWrap` | None | — | Moves a struct constructed by `Arc::new` into a shared handle. Single release at the last owner is checked by `test_arc_handles_share_one_payload_and_release_it_at_last_owner`. Outside the registered set. |
| `ArcClone` | None | — | New handle incrementing the reference count. Shares the separate regression with `ArcWrap` checking per-handle release order. |
| `ArcBorrow` | None | — | Borrows the inner box inside a handle for a method receiver. Does not alter ownership or reference count and emits no hit. |
| `ChannelNew` | Indirect | — | Capacity-1 buffer and received value `7` in the two channel cases. Invalid capacities and creation failures are separate. |
| `Send` | Direct | `task.send`, `task.await-ready` | Only immediate sends in the two channel cases are registered. Resuming a blocked sender upon receive may also use the same send ID. |
| `Receive` | Direct | `task.receive`, `task.await-ready`, `task.await-suspend` | Verifies both immediate receive and resume-after-suspend at the same receive site. |
| `ScopeOpen` | Indirect | — | Children spawned in the two channel cases join with the parent. `task.scope-join` does not directly mark scope opening. |
| `TimedOpen` | Direct | `task.timer`, `task.cancel` | Registration of the 3-tick deadline in `timeout-cancel` and scheduler expiry cancellation. The timer ID is shared with sleep; already-elapsed and negative deadlines are separate. |
| `ScopeJoin` | Direct | `task.scope-join`, `task.await-ready` | Floor is met by immediate joins in the two channel cases. The scheduler may also emit the same ID when re-joining while closing an expired scope. |
| `ScopeClose` | Indirect | — | After child cleanup completes in `timeout-cancel`, the parent prints `timeout` on the `false` result. Join hits do not identify the close op. |
| `Spawn` | Direct | `task.spawn` | Regular task creation in the two channel schedules. CPU job creation, execution, and collection are separate. |
| `SpawnJob` | None | — | `task.spawn-job` for CPU jobs is not a registered ID. |
| `NextJob` | None | — | Collection and awaiting of CPU jobs are outside the registered set. Shared await IDs do not cover CPU jobs. |
| `ClockNow` | None | — | `clock tick=…` records virtual-clock progression. Results of reading the clock are not in the registered set. |
| `SleepUntil` | Direct | `task.timer` | Registration of the sleep timer in `timeout-cancel` plus separate wake/cancel records. A timer hit alone does not indicate wakeup or immediate completion. |
| `AtomicNew` | Indirect | — | Reads initial value `0` before the first store in `atomic-after`. Hits attach to loads and stores. |
| `AtomicLoad` | Direct | `task.seqcst-load` | Verifies actual reads and returned values `1` and `0` in both schedules. |
| `AtomicStore` | Direct | `task.seqcst-store` | Verifies actual store locations and execution order in both schedules. |
| `JumpExpired` | None | — | The 3-tick deadline has not yet expired upon opening. The edge skipping the body on an already-expired deadline is not registered. |
| `JumpCancelled` | Indirect | — | The child in `timeout-cancel` skips normal flow after sleeping to drop `Guard`. Scheduler cancel records do not mark individual branches. |
| `CancelReturn` | Indirect | — | The child in `timeout-cancel` exits via cancellation and joins. `mir.return` attaches only to normal `Return`. |
| `DevBreakpointIf` | None | — | Development-only breakpoint hook (`#103`). `tests/prototype/test_supervisor_and_dev.py` checks argument-evaluation parity across all three engines. |
| `DevTrace` | None | — | Development-only trace hook (`#103`). Native evaluates only the arguments and does not emit the hook. |
| `Supervise` | None | — | Supervisor child-task failure notification and restart-limit operation (`#18`). `tests/prototype/test_supervisor_and_dev.py` checks all three engines and record/replay. |
| `Call` | Direct | `mir.call` | Synchronous function calls in `argument-order` and `nested-call`. No evidence that async, contract, or recursive calls each meet the floor. Local closure calls passing owned captures are in a separate regression. |
| `Print` | Indirect | — | Compares content, ordering, and duplicates of registered `stdout`. Logging formats and unit-printing variants are separate. |
| `Format` | None | — | String interpolation is outside the registered set. The synthetic entry point for the branch case omits the original example's interpolation. |
| `Audit` | Indirect | — | Compares content and ordering of `trace::audit` in registered cleanup cases. |
| `Guard` | Direct | `panic.pre`, `panic.post`, `panic.assert` | Registers failing locations of preconditions, postconditions, and assertions respectively. Passing conditions and nested panics are separate. |
| `Branch` | Direct | `mir.branch.true`, `mir.branch.false` | Registers true and false edges of the same conditional expression. Does not count branches generated by short-circuiting, patterns, or loops. |
| `Jump` | None | — | Unconditional jumps are not separately identified. `mir.branch.*` covers conditional branches. |
| `Return` | Direct | `mir.return` | Compares normal returns in the two call cases. Cancel returns and owned-value move variants are separate. |
| `LiveIo` | None | — | External effects of live sockets and journals are outside the scripted I/O scope of the registered set. |
| `ReadLine` | None | — | Standard input is closed in registered runs and no registered case checks input consumption. |
| `TextField` | None | — | Delimiter-based field reading is outside the registered set. |
| `TextFieldCount` | None | — | Delimiter-based field counting is outside the registered set. |
| `TextByteLen` | None | — | UTF-8 byte length is outside the registered set. |
| `TextContainsOnly` | None | — | Allowed-character checking and rejection paths are outside the registered set. |
| `TextParseIntOk` | None | — | Decimal scalar format and base-range validation for integer range-type deserialization (`from_str`) is outside the registered set. `tests/claims/CL-12/` compares all three engines. |
| `TextParseIntValue` | None | — | Scalar extraction for integer range-type deserialization (`from_str`) is outside the registered set. `tests/claims/CL-12/` compares all three engines. |
| `CodeValid` | None | — | External input validation for `loinc::parse`/`snomed::parse`/`kcd8::parse`/`kcd9::parse` is compared across all three engines in `tests/prototype/test_coding_parse.py` (#47). |
| `IntUnitConvertOk` | None | — | Exact divisibility and signed range validity check for integer unit conversions (`checked_convert` / `round_convert`). Outside the registered set; verified in `test_integer_unit_convert.py`, `hz-p0-12-integer-units.feature`, and `test_diagnostics_catalog.py`. |
| `IntUnitConvertValue` | None | — | 128-bit rational scaled integer unit conversion value computation on valid conversions (`checked_convert` / `round_convert`). Outside the registered set; verified in `test_integer_unit_convert.py`, `hz-p0-12-integer-units.feature`, and `test_diagnostics_catalog.py`. |
| `Site` | None | — | Debug lowering only. Standard native lowering does not emit it, and codegen emits no separate behavior for this op. |
| `Unreachable` | None | — | Emitted after `assert(false)`, but execution stops at the preceding panic. Not counted as execution evidence. |
| `MakeRange` | None | — | Closed and half-open range construction is outside the registered set. |
| `RangeHasNext` | None | — | Loop continuation and termination checks are outside the registered set. |
| `RangeTake` | None | — | Range progression and integer boundaries are outside the registered set. |
| `CellAddress` | None | — | Paths pointing to an owned slot via a local shared borrow are outside the registered set. Covered by separate MIR and three-engine regressions. |
| `CellRead` | None | — | Reading an alias observes an integer stored into the same owned slot through another alias. Covered by a separate three-engine regression. |
| `CellWrite` | None | — | Writing through a shared reference and continuing to use the receiver is outside the registered set. Covered by a separate three-engine regression. |
| `WidenUnsigned` | None | — | Widening narrow unsigned values is outside the registered set. A separate three-engine regression checks preservation of maximum values. |
| `WidenSigned` | None | — | `i32 → i64` sign extension is outside the registered set. A separate three-engine regression checks negative and boundary values. |
| `NarrowI32U8` | None | — | Executes only on the success path of checked `i32 → u8`. A separate three-engine regression checks boundary values and early return on failure. |
| `VecLen` | None | — | `len()` and termination boundary for shared iteration and `retain`. Cleans up any remaining `retain` gap first. Dynamic length is checked by `test_vector_owns_pushed_elements_and_observes_dynamic_length`. |
| `VecPush` | None | — | Empties the source slot only after growth succeeds. Length limit and allocation failure use unregistered `panic.vector`. Cleanup on argument-evaluation failure is checked by `test_vector_push_argument_failure_cleans_up_once`. |
| `VecElement` | None | — | Borrows an element at an index already validated by iteration or `retain`. This op itself performs no bounds check. Loan release during shared iteration is checked by `test_vector_shared_iteration_preserves_elements_and_releases_the_loan`. |
| `VecIndex` | None | — | Source `v[i]`. Borrows the element after bounds checking and emits `panic.index` if out of bounds. Registered `out-of-bounds` reads an array and is therefore not evidence for this op. Index equal to length, negative, minimum, empty `Vec`, and non-moving reads are compared across all three engines by `test_vec_index_borrows_elements_and_panics_at_the_bracket_in_every_engine`. |
| `VecRemove` | None | — | Bounds-checks and extracts an element. Emits `panic.index` if out of bounds, but registered `out-of-bounds` is an array read. Leaving elements intact while unwinding on failure is checked by `test_vector_remove_bounds_unwind_without_removing_elements`. |
| `VecRetainKeep` | None | — | Moves a kept element ahead of the gap in `retain`. Order preservation is checked by `test_vector_retain_borrows_each_element_and_keeps_encounter_order`. |
| `VecRetainReject` | None | — | Extracts ownership of a discarded element and hands it to the drop path. Unwinding remaining elements when the predicate panics is checked by `test_vector_retain_panic_preserves_the_remaining_elements_for_unwind`. |
| `VecRetainFinish` | None | — | Closes any remaining gap when `retain` ends. `VecLen`, `VecPush`, and `VecRemove` also perform this cleanup first. Outside the registered set. |
| `VecSet` | None | — | Bounds-checked indexed vector element update. Outside the registered set; verified in separate three-engine regressions. |
| `ExternCall` | None | — | Native `extern "C"` FFI call inside an audited `#[safety("...")] unsafe` block. Outside the registered set; verified by `test_native_extern_c.py`, `test_rt_*_abi.py`, and `test_kcenon_live_link.py`. |
| `TextTrim` | None | — | Extended `text::trim` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextStartsWith` | None | — | Extended `text::starts_with` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextEndsWith` | None | — | Extended `text::ends_with` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextContains` | None | — | Extended `text::contains` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextIndexOf` | None | — | Extended `text::index_of` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextByteAt` | None | — | Extended `text::byte_at` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextSlice` | None | — | Extended `text::slice` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `TextReplace` | None | — | Extended `text::replace` helper. Outside the registered set; verified in `test_ergonomics_text_dx.py` and `test_diagnostics_catalog.py`. |
| `CellSwap` | None | — | Moves out of `Cell<T>` (`.replace` and `.into_inner`) for Copy and move-only payloads. Outside the registered set; verified in `test_sync_and_collections.py` and `test_diagnostics_catalog.py`. |
| `VecSwapRemove` | None | — | O(1) swap-remove at validated index on `Vec<T>`. Outside the registered set; verified in `test_sync_and_collections.py` and `test_diagnostics_catalog.py`. |
| `MutexNew` | None | — | Allocates a `Mutex<T>` protecting its payload. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `MutexLock` | None | — | Blocking lock acquisition returning `Result<MutexGuard<T>, LockError>`. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `MutexTryLock` | None | — | Non-blocking lock attempt returning `WouldBlock` or `Poisoned` on contention/poison. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `MutexIsPoisoned` | None | — | Queries mutex poison flag without acquiring the lock. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `MutexClearPoison` | None | — | Resets mutex poison state for explicit recovery. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `MutexIntoInner` | None | — | Consumes an owned `Mutex<T>` and extracts `T` if unpoisoned. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockNew` | None | — | Allocates an `RwLock<T>` protecting its payload. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockRead` | None | — | Blocking shared reader acquisition returning `Result<RwLockReadGuard<T>, LockError>`. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockTryRead` | None | — | Non-blocking shared reader attempt. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockWrite` | None | — | Blocking exclusive writer acquisition returning `Result<RwLockWriteGuard<T>, LockError>`. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockTryWrite` | None | — | Non-blocking exclusive writer attempt. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockIsPoisoned` | None | — | Queries read-write lock poison flag. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockClearPoison` | None | — | Resets read-write lock poison state for explicit recovery. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `RwLockIntoInner` | None | — | Consumes an owned `RwLock<T>` and extracts `T` if unpoisoned. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `GuardGet` | None | — | Copies a Copy payload out through `MutexGuard<T>`, `RwLockReadGuard<T>`, or `RwLockWriteGuard<T>`. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `GuardSet` | None | — | Overwrites the protected payload through a writable lock guard and drops the prior value. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |
| `GuardReplace` | None | — | Exchanges the protected payload through a writable lock guard and returns the prior value. Outside the registered set; verified in `tests/claims/CL-44/` and `test_sync_and_collections.py`. |

## Panic Kinds and Guard Variants

There are six registered panics below. The harness checks the hit name and source location, pre-panic effects, permitted cleanup, final diagnostic, and exit status 1 individually. The VM's `fail`/debugger panic classification and native check/error-reporting paths also include cases that emit no hit. Variants sharing `E_RUNTIME` or a hit name are read as separate evidence. [Plan and harness](../../review/g2-coverage/measure.py) · [VM](../../compiler/prototype/mir_vm.cpp) · [LLVM codegen](../../compiler/prototype/mir_llvm.cpp) · [Native errors and cleanup](../../compiler/prototype/native_owned.cpp)

| Panic or Guard | Registered Direct Observation | Separate Regressions and Remaining Scope |
|---|---|---|
| `i32` division by zero | `panic.integer-div-zero` · in `div-zero`, division location and diagnostic after two lines of operand output | `test_i32_oracle_grid_in_every_engine` checks multiple numerators and no execution after failure. `f64` division by zero is separate. |
| `i32` overflow | `panic.integer-overflow` · addition in `overflow-add` | Subtraction, multiplication, dividing minimum by `−1`, and negating minimum sharing the same ID are in `test_numeric_comparisons_checked_boundaries_and_recursion` and separate integer-oracle cases. |
| Array indexing | `panic.index` · failing read at index equal to length in `out-of-bounds` | `test_array_bounds_stop_at_the_bracket_for_signed_and_empty_indices` checks negative, minimum, empty-array, and max-length indices; unit `mir_guards` also checks the last valid index. `TakeElement` shares the check ID, and unit `mir_projections` verifies valid `for` moves and drops. General source indexing and internal moves are counted separately. |
| Precondition | `panic.pre` · false precondition in `precondition`, no body output | Passing/failing contract cases in `test_drop_order_contracts_units_and_coordinates` and call-depth limits inside contracts in `test_recursion_depth_boundaries` are separate. |
| Postcondition | `panic.post` · false postcondition after body output in `postcondition` | `test_timeout_cleans_partial_construction_and_skips_cancelled_postconditions` checks that a cancelled call skips postconditions and normal flow. |
| Assertion | `panic.assert` · false assertion and cleanup of two guards in `unwind-assert` | `test_panicking_destructor_finishes_children_and_a_second_panic_stops_cleanup` checks that a first panic during normal drop finishes remaining cleanup, and a second panic during unwind stops further cleanup and ends with the second panic's location and diagnostic. |
| `f64`, conversions, and distance | No registered panic ID. `mir.arithmetic` is an operation-reached hit. | The runtime diagnostic catalog tests `+0` division, non-finite literals, non-finite arithmetic, unit conversions, and distance across all three execution paths. `test_numeric_comparisons_checked_boundaries_and_recursion` also covers `−0` and arithmetic; `test_array_units_conversions_and_protected_elements` and `test_distance_preserves_extreme_magnitudes_and_reports_overflow_before_cleanup` check conversion sites and pre/post-panic effects of distance respectively. |
| Input and binary I/O | No registered panic ID | `test_invalid_utf8_input_panics_at_read_and_unwinds_live_resources` checks truncated/invalid UTF-8 and drop order. Required `mir_input` injects stream states into the VM input stream, and `test_native_input_stream_failure_is_distinct_from_eof` injects them into the generated native entry point's stdin. `badbit`, `failbit` without EOF, and `badbit\|eofbit` are checked against panic at the read site, prior output, and cleanup. `failbit\|eofbit` with no new bytes returns an empty string, a valid final line without a newline is returned as-is, and the subsequent EOF returns an empty string. Out-of-range `TextField` also returns an empty string. State injection has a different scope from real OS file/device errors, `LiveIo` errors, and allocation failures. |
| Call depth and task errors | No registered panic ID | `test_recursion_depth_boundaries` checks the 256 limit for normal, async, task, job, and contract calls and the 288 limit for destructor paths. Non-positive channel capacity, negative sleep/deadline, deadlock, empty job collection, and uncollected job limits are in separate runtime-diagnostic and engine tests. On deadlock, the earliest channel wait takes precedence; otherwise another wait location is selected. |
| Host resources and internal failures | No registered panic ID | `Scheduler::fail_host` marks pool queue/capture limits and worker-priority mismatches as host limits before emitting `E_RUNTIME` via `fail`. The per-scope uncollected result limit calls `fail` without the host mark. Worker startup failure marks a host limit, while external OOM or signals may terminate the process. Entering `Unreachable` in malformed MIR yields an internal error in the VM and an `unreachable` path in native IR. These host/internal failures and comparison boundaries are decided in formal review. |

[Differential engine tests](../../tests/g2/test_engines.py) · [Parity table](../../tests/g2/test_engine_parity.py) · [Runtime diagnostic catalog](../../tests/prototype/test_diagnostics_catalog.py) · [Required MIR unit tests](../../tests/unit/frontend.cpp) · [Text reading](../../compiler/prototype/scalar_io.cpp) · [Binary I/O runtime](../../compiler/prototype/native_live_io.cpp)

## Scheduler Operations and Outcome Variants

The VM and native share the scheduler through the stackful task API. `Scheduler::emit` records a hit when a point ID is present and writes separately to the event stream. Both engines' logs and the pre-registered expected order must match to pass; defects in the shared scheduler are not exposed by comparing engines against each other alone. [Stackful task path](../../compiler/prototype/task_runtime.cpp) · [Native task wrapper](../../compiler/prototype/native_tasks.cpp) · [Scheduler](../../compiler/prototype/scheduler.cpp) · [Registered result comparison](../../review/g2-coverage/measure.py)

| Registered Point | Direct Hit and Registered Expected Outcome | Separate Regressions or Unregistered Variants |
|---|---|---|
| `task.spawn` | Child creation site and subsequent send/receive order in the two channel runs | Multiple children and nested scopes are in `nested-scope-join-order` of the parity table. CPU job submission uses a separate ID. |
| `task.scope-join` | Immediate join after child completion in the two channel cases | Atomic wait/normal wakeup and re-joining an expired scope on timeout are observed as auxiliary ordering in registered cases. Because `ScopeClose` can also emit a join site, a join hit alone cannot judge the close outcome. |
| `task.send` | Immediate send in the two channel runs: buffering ahead of receive, and handing directly to a sleeping receiver | Blocked sends on a full channel and FIFO resumption of waiting senders follow `test_channel_backpressure_fifo_and_nested_await_preserve_owners`. |
| `task.receive` | Immediate receive and receive after being woken by a send, both yielding `7` | FIFO across multiple waiting receivers and multi-channel outcomes are checked in the parity table and separate regressions. `cancelled-waiters-leave-the-channel` in the parity table verifies that a cancelled receiver does not consume a later-arriving value. |
| `task.await-ready` · `task.await-suspend` | First poll of send, receive, and join in the two channel cases; receive splits into ready and suspend | Hits record poll state. Normal, cancel, and global-abort wakeups and subsequent resumptions are distinguished by events and effects. The floor counts distinct registered schedules per point. The earlier `096c95b` rehearsal did not set per-poll-state floors for send-wait, join-wait, job-collect, or sleep. |
| `task.timer` | Registers the 3-tick deadline and 5-tick sleep in `timeout-cancel`, checking clock ticks 3 and 5 and normal wakeup of the remaining sleep | Marks registration of both deadlines and sleeps under the same hit name. Already-elapsed sleep/deadline, succeeded and cleared deadlines, and same-tick ties are in `clock-monotonic-and-expired-scope`, `deadline-equal-to-now`, and `wake-before-deadline-and-tie` of the parity table. |
| `task.cancel` | 3-tick deadline expiry in `timeout-cancel`, cancel wakeups of join and sleep, child cleanup and cancel exit, parent re-join | Cancel hits are scope events; there are no individual `JumpCancelled` or `CancelReturn` hits. Separate tests check already-expired deadlines, nested/sibling isolation, removal of cancelled senders/receivers from wait queues, and first/second panics during cancel cleanup. Global abort on child panic is a separate path. |
| `task.seqcst-store` · `task.seqcst-load` | Store-first and load-first on one cell, source locations, ordering, and read values `1` and `0` | Creation and `time::now` have no direct registered points. Effects across multiple cells separated by a channel are in the parity table, and atomic handles during cancellation and cleanup are checked in `test_clock_and_atomic_handles_survive_cancelled_cleanup`. |

`wake`, `finish`, and `clock tick` are observed via the event stream. Cancel wakeups (`reason=cancel`) differ from global-abort wakeups (`reason=abort`), and work that has not yet started may be discarded without running on abort. [Engine tests and parity table](../../tests/g2/test_engines.py) · [Independent expected outcomes](../../tests/g2/test_engine_parity.py)

CPU job points `task.spawn-job`, `task.job-start`, and `task.collect` have no registered IDs. Submission inside a scope, logical start, oldest-result collection, empty collection, uncollected-result limits, and uncollected panics are in separate regressions. Apart from the virtual schedule, parallel execution, claiming, and resource limits of the native worker pool are tested in native-only tests. The scope that achieves identical effects on the virtual clock is kept distinct from the scope that measures actual worker counts, contention, and performance. [CPU job regression tests](../../tests/g2/test_engines.py)

## Reviewing Formal Floors

- The operation table and the two tables above list the variants visible in the current code and their evidence. `read_line` state injection was verified on both execution paths. Separate regressions exist for `f64`, input errors, double panics, cancel wakeups, and job submit/start/collect, while formal case registration and observation-point assignment remain. Environments that trigger real OS input errors are reviewed separately. An operation is not excluded from the formal comparison scope merely because it lacks an observation ID or lives in a separate test.
- Technical work connects each comparison candidate to its actual source and instrumentation site, independent expected effects and results, and the engine/schedule coverage and missing variants of existing tests. Because the current harness treats unregistered hits as errors, collection and verdict logic must also be checked when updating the registration plan. Minimum observation counts per variant follow the [G2 floor rules](g2-coverage.md#conditions-for-moving-to-formal-testing). Host boundaries and individual exclusions are decided by `kcenon` after checking separate pre-review and reproduction evidence against the [semantic comparison scope](../04-dual-execution.md#46-guaranteeing-semantic-equivalence), recording rationale, pre-review findings, and verdict for each exclusion. `kcenon` freezes the test suite before P2 starts.
- The [drift test](../../tests/g2/test_coverage.py) checks enum names against the operation table and observation IDs between the plan and the operation table bidirectionally. Judgments on variants and expected outcomes are recorded separately. [Freeze rules](g2-coverage.md#conditions-for-moving-to-formal-testing) · [G0 review record](g0-review.md)
