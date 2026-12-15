# Salus implementation review, 2026-12-15

**English** | [한국어](quality-d41e7d1.ko.md)

The review started at [`1372c2a`](https://github.com/kcenon/salus-lang/commit/1372c2a460a5f019a1e83504da611e4cbd88a691) on `develop`. The last change to compiler behavior landed in [`2b11b69`](https://github.com/kcenon/salus-lang/commit/2b11b6998651033bc95b90187b039dbf03363260). The last full measurement below used [`d41e7d1`](https://github.com/kcenon/salus-lang/commit/d41e7d12716d520e7320fcd8b58762640a990cb6), which updated a compatibility test and comments. The subsequent ACK harness change is covered separately below. Each measurement identifies its revision. The [December 6 analysis](../repository-analysis.md) and its partial run remain historical records.

## Decision and scope

**G1 still requires an owner decision.** The [project status](../../docs/guide/status.md) records owner approval of the P1a exit and a pass at G0. Of the [78 claims](../../spec/claims.md), 23 have evidence within a stated scope and 55 are design only. All 12 registered anomalies are closed. New reproductions below show why a closed register alone cannot establish correctness. External participant studies and clinical or regulatory review are still outstanding.

**Recalculate the remaining work before using the December 7 estimate.** Of the 32 issues in the [43-week draft](../../docs/prereg/g1-decision-package.md), 31 had closed and only [#105](https://github.com/kcenon/salus-lang/issues/105) remained open. Conversely, 45 of 71 open repository issues had an explicit closure reference in a PR already merged into `develop`. The [snapshot](g1-issues-2026-12-15.json) pairs each reference with its merge commit. Each was on the first-parent history at `1372c2a`. These counts identify work to reconcile with acceptance evidence. They do not estimate effort or change a gate.

The C++20 checker supplies both AST execution and MIR lowering. The MIR interpreter and LLVM native builds share that lowering. All three can therefore agree on an incorrect result. The review used independent expected values, deliberate failures, source mutations and fresh builds alongside comparisons across engines. The A01 messages, imaging fixtures and qualification examples are synthetic.

## Findings and executed plan

The first priority was silent data loss and false passes. The next was reproducible measurement. Each row names the observed problem, the change and how to check it.

| Priority | Finding | Change and check | Pull requests |
|---|---|---|---|
| 1 | A call such as `h.arr[0] = bump(&mut h)` lost a second update made inside `bump`. | Reject overlapping writes through direct and forwarded borrows, including reborrows. Check disjoint fields, shared reads, iteration snapshots and repeated closure calls. | [399][399], [405][405] |
| 1 | A returned `&T` inferred into a `var` let all three engines change the caller's immutable field from 1 to 77. Pattern bindings also produced different results across engines. | Require a plain local `let` for reference bindings. Keep the original borrow live through receivers, arguments, indexes and comparisons. Reject moves through returned references. Verify scalar reads, last use and disjoint updates. See the [guide](../../docs/guide/language.md#using-a-returned-structure-reference). | [412][412] |
| 1 | The units CLI accepted blank units and relabeled `2 mg` as `2 g` without conversion. | Require explicit units. Limit `--allow-alias` to the three documented pairs `ml=mL`, `mmHg=mm[Hg]` and `mcg=ug`. Other or duplicate definitions now exit 2. Invalid data exits 1. Test display precision, spacing and aliases independently. See the [CLI guide](../../docs/guide/tools.md). | [411][411] |
| 1 | A nonzero input such as `-1e-50` entered a nonnegative `f32` range as zero. | Reject nonzero input rounded to zero. Check exact midpoints, signed zero, representable subnormals, overflow and restoration of the caller's rounding mode. | [399][399], [400][400] |
| 1 | Deep AST evaluation exhausted the host stack in an instrumented build. Runtime instrumentation also broke native linking. | Continue through the coroutine evaluator after 128 synchronous expressions. Retain the 256-call limit and 32-frame cleanup reserve. Exercise the boundary with compiler-only instrumentation. | [402][402] |
| 1 | Full verification missed 21 suites, some jobs ran a different compiler or Python, and Node skips went uncounted. | Test discovery and selective execution, pin tool paths, check dependencies early and run all eight editor suites. Include all 19 missing MIR diagnostic paths and test SQLite restart outside contract predicates. | [398][398], [400][400], [403][403], [405][405] |
| 1 | A placeholder binary passed the kit. Failed commands and a failed build report could still yield success. | Rebuild a host release in a fresh cache, match bytes and digests, exercise both outcomes of the sample's decision and reject debug builds. Preserve exit statuses and reject stale, incomplete or inconsistent full reports at the gate. | [401][401], [404][404], [408][408] |
| 2 | Every indexed write copied the full array. A consistently wrong benchmark answer could also pass. | Reuse expanded, uniquely owned storage in the same slot. Keep copies for aliases and invalidate cached capture size. Check answers, job counters, samples and source identities. | [399][399], [407][407] |
| 2 | ACK deadlines were missed intermittently. A stored summary alone could hide missing measurements. | Check each timed request, record receiver phases and isolate the build from timing. Compare the same workers offline and on the network, verifying the transfer manifest. | [404][404], [406][406], [409][409] |
| 2 | Full M1 discovery required Salus despite the documented independence claim. | Run the portable subset before building Salus. Check corpus expectations, both pressure conversion directions and the minimum test counts in isolation. | [410][410] |
| 2 | An optional single-source debug comparison ran no sessions in the absence of earlier CLIs. Three old versions failed nine interrupted comparisons. | Independently construct plaintext for quit, step and quit, EOF, and completion. Compare all bytes. Completion is unchanged. Since `eca9b21`, interrupted records carry 37 extra bytes for the end position. | [413][413] |
| 2 | A first-request deadline miss recurred after moving measurement off the build runner. A failed case lost the durations of earlier valid ACKs. | Keep diagnostic durations across restarts, trace lock acquisition and commit entry, isolate the journal when the guest has a separate disk, and keep the original failure. Require ordered traces for successful CI runs. | [414][414] |

All 17 changes went through squash merges into `develop`. Their final PR checks recorded 289 successes and 15 release or manifest jobs skipped by their trigger conditions. The count covers these 17 PRs only.

## What the checks establish

[c81d634](quality-c81d634.json), [2b11b69](quality-2b11b69.json) and [d41e7d1](quality-d41e7d1.json) started from clean checkouts on macOS arm64. All three passed all 150 stages including the build, all 55 review cases and the live quality gate using each checkout's own full report. The reports have no omitted stages or sanitizer findings. The separate human review field remains pending. The earlier green run preceded the discovery of the unit entry and reference bugs.

- The first two runs used nine historical compilers and the last used 15. All three used the locked native dependencies, live local adapters, pinned reference inputs, Rust and Node. Conflicting test executable overrides pointed to a failing sentinel that was never called. The editor suites passed 261 cases with two platform-specific skips. On Debian arm64, Node 22.24 passed 262 cases including non-UTF-8 filenames. Node 20.20 also exercised both the string limit and the smaller Buffer limit that Node 22 skipped. Node 20 is outside the supported editor baseline.
- The five files excluded from full discovery ran separately. All three gateway model tests, 23 semantics tests and 38 DICOM tests passed. The semantics comparison matched all 23 cases. DCMTK 3.6.9 peers from [the pinned revision](https://github.com/kcenon/dcmtk-docker/commit/3ff75935d622039c0317ffb44fdd7df96c10cfbd) exchanged synthetic test data with all three engines on Linux arm64. This covers C-ECHO, C-STORE, C-FIND, C-MOVE and C-GET on an isolated loopback. In a separate macOS run the Python peer emitted four socket cleanup warnings. A focused rerun of two tests traced three warnings to `pynetdicom` 3.0.4 shutting down a disconnected socket. There were zero open network descriptors before and after the rerun. This leaves a cleanup warning to investigate.
- All 162 acceptance scenarios passed. They cover 33 of 35 clauses for 13 controls. HZ-P0-04 describes an i32 scope boundary. HZ-P0-12 still lacks checked and rounded conversion APIs. HZ-P0-14 through 23 have no acceptance scenarios in this suite. The units CLI checks do not establish usability or the proposed product API.
- **The broader compiler example check still exits 1.** All 257 examples passed design syntax checks. The compiler accepted 215 and matched 15 expected errors, including all 50 guide examples (41 and nine). There were 18 blocked examples, two diagnostic mismatches and seven deferred examples. The 20 reported errors match `1372c2a` in location, code and message. The [async example](../../docs/02-syntax.md#210-async-and-structured-concurrency) fails on `.into_iter()` before its borrow check. The [protected data example](../../docs/03-safety.md#37-phi-and-secret-values) mixes a declaration with statements, stopping before the intended diagnostic.

The [27 remaining examples](example-gaps-d41e7d1.json) retain their file locations, expected diagnostics and observed codes. Of the 18 blocked examples, five each concern language syntax, networking and imaging. The remaining three concern supervision, calling a closure and an import alias in the gateway. For each, supply the missing prerequisite or a runnable counterpart before changing the expected diagnostic. The seven roadmap items cover C++ imports, 3D rendering and Class C examples.

The [full verification timings](timings-d41e7d1.json) are in seconds. The host was shared and workloads differed. The two CLI passes and the claims harness are good candidates for measuring test cost. These durations cannot establish a change in compiler speed.

| Revision | Total | CLI | Sanitized CLI | Claims harness |
|---|---:|---:|---:|---:|
| c81d634 | 2378.1 | 340.8 | 462.0 | 192.3 |
| 2b11b69 | 2482.0 | 367.7 | 471.5 | 187.9 |
| d41e7d1 | 2335.3 | 346.8 | 461.0 | 199.9 |

To check the report, use the named revision in a separate clean checkout. Supply the locked adapters and reference inputs, Rust, Clang, supported Python and editor dependencies as in the [verification guide](../../docs/prereg/toolchain-quality.md). Run `tools/verify.py --full --json` and give that JSON file to `tools/quality.py --gate --verify-json`. Check the run status and unavailable stages even when a command exits zero. Run `tools/coverage.py` once with the default selection and once with `--with-cli`. Benchmarks use `python3 -IB tools/bench.py --runs 12`. The [ACK procedure](../../docs/prereg/m2-a01-equivalence.md#checking-the-loopback-measurements) specifies timing and the failure record.

## Coverage and test sensitivity

These are compiler source measurements from Apple Clang 21 on macOS arm64. The default run covers eight suites. The second run adds `tests/prototype/test_cli.py`. Each measurement began on a clean tree with no exclusions or skipped tests in those suites. Counts describe the size of the sample.

| Revision and raw counts | Lines | Branches |
|---|---:|---:|
| [c81d634, default](coverage-c81d634-default.json) | 27,355/43,836 (62.40%) | 17,921/34,817 (51.47%) |
| [c81d634, with CLI](coverage-c81d634-with-cli.json) | 33,576/43,836 (76.59%) | 23,835/34,817 (68.46%) |
| [2b11b69, default](coverage-2b11b69-default.json) | 27,601/43,896 (62.88%) | 18,084/34,863 (51.87%) |
| [2b11b69, with CLI](coverage-2b11b69-with-cli.json) | 33,814/43,896 (77.03%) | 23,986/34,863 (68.80%) |
| [d41e7d1, default](coverage-d41e7d1-default.json) | 27,601/43,896 (62.88%) | 18,083/34,863 (51.87%) |
| [d41e7d1, with CLI](coverage-d41e7d1-with-cli.json) | 33,814/43,896 (77.03%) | 23,986/34,863 (68.80%) |

The denominator spans 75 files. The reports give reasons for 31 more files outside these totals, including runtime-only code and headers without executable regions. The [December 6 run](coverage-eb01755-with-cli.json) covered a smaller codebase with 29,455 lines and 23,923 branches. Both tests and implementation changed. The live quality snapshots above still label previously collected coverage, skip reasons and mutation results as stale. Use the dated measurements here for the selected builds.

At `2b11b69`, adding the CLI left `cli_lsp.cpp` untouched and covered 138 of 826 lines in `cli_sbom.cpp`. The same run covered 90.38% of lines and 82.91% of branches in `ownership.cpp`, 91.76% and 73.65% in `scalar_io.cpp`, and 95.24% and 76.00% in `native_arrays.cpp`. Coverage only establishes which parts ran. It does not show whether a test would detect a wrong result.

The last default run passed 185 tests. The CLI brought that to 879. One branch in `native_build.cpp` differed between the last two default measurements. The with-CLI totals matched. Do not infer an implementation change from a single branch.

A [supplemental measurement](supplemental-d41e7d1.json) combined 62 more tests in 12 suites with the same instrumented compiler. It reached 37,529 lines (85.50%) and 26,004 branches (74.59%). The language server contributed 1,187 newly reached lines. The SBOM suite and other tests brought `cli_sbom.cpp` to 615 lines. Merging the 33 original profiles and then all 81 and checking `llvm-cov report` against the exported counts reproduced all 75 file totals. Keep the supplemental result separate from the two registered configurations.

### What the ownership tests catch

The [first comparison](ownership-c81d634.json) selected 21 sites in `ownership.cpp` touched by [399][399] out of 572 candidates. With unit tests, claims and the 63 CLI cases selected for move or borrow diagnostics, detection rose from 5 to 18 on the same 21 edits. All five earlier detections were retained. The starting tree was identical to `33b2a11`. The later run was at `c81d634`.

The [follow-up](ownership-4e09d56.json) used the exact tree of `2b11b69`. It repeated the 21 edits on the same statements and added the nine sites changed in [412][412]. Unit tests caught 18 of the original edits and all nine additions. **27 of the 30 selected edits were detected.** The source had 579 candidates. Selection by changed lines limits what this says about the rest of the checker.

The three surviving statement deletions also survived a run with the full CLI suite (baseline count 693) at both checkpoints. For an extra comparison, four builds checked the same 690 combinations of fields, reborrows, forwarding and closure captures. All four gave identical exit codes, output and diagnostics. The unmodified checker accepted 130, reported `E_BORROW` for 549 and `E_TYPE` for 11. A separate set of 24 programs also gave the same results on all four builds. Ten ran with matching AST and MIR outputs and 14 were rejected as expected.

- [Line 381](../../compiler/prototype/ownership.cpp#L381) resets the reference identifier. The binding at line 452 assigns a fresh identifier before the stored borrow is used.
- [Line 382](../../compiler/prototype/ownership.cpp#L382) combines access modes. A difference needs a shared borrow to become exclusive. The preceding type checks rejected this combination in the cases inspected.
- [Line 817](../../compiler/prototype/ownership.cpp#L817) records mutation during forwarding. In the inspected paths, capturing a mutable reference was already rejected and explicitly borrowing an owned capture for mutation already recorded that access.

No equivalence exclusions were made. Investigating these survivors exposed the caller mutation in [412][412]. At `c81d634`, a separate probe bound `var q = view(&p)` and borrowed `&mut q.left`. Deleting the old access-mode assignment at line 381 allowed a subsequent read of `p.left.id`. The original checker rejected that read. At `2b11b69` all four builds instead rejected the earlier `var` declaration, so the old probe no longer distinguishes that mutation.

## Performance on the measured builds

The [array test](../../tests/bench/array_write.sal) takes a snapshot of 4,096 zeroes, updates 8,192 elements and prints `total=8192,initial=0`. It exercises the first copy and subsequent writes to an unshared buffer. A shared value still needs a private copy. The [macOS pairs](paired-d41e7d1-darwin-arm64.json) and [Linux pairs](paired-2b11b69-linux-arm64.json) include build and source hashes and all samples.

Each pair uses the same input from the later revision and the same [timer](../../tools/bench.py). Both builds use the default optimized make target. Each command ran once to warm up. Twelve pairs then ran in alternating order, starting with `1372c2a`. Each measurement includes process launch. Native programs were built before timing. Every exit code and output was checked. The table compares medians in milliseconds. The ratio is the baseline median divided by the later median, calculated before rounding.

| Host | Revision | Engine | Before | After | Ratio | Faster pairs |
|---|---|---|---:|---:|---:|---:|
| macOS arm64 | d41e7d1 | AST | 415.47 | 8.46 | 49.12x | 12/12 |
| macOS arm64 | d41e7d1 | MIR | 193.64 | 5.08 | 38.09x | 12/12 |
| macOS arm64 | d41e7d1 | native | 49.15 | 3.43 | 14.35x | 12/12 |
| Linux arm64 | 2b11b69 | AST | 375.88 | 6.98 | 53.85x | 12/12 |
| Linux arm64 | 2b11b69 | MIR | 116.38 | 2.00 | 58.05x | 12/12 |
| Linux arm64 | 2b11b69 | native | 50.92 | 0.88 | 57.96x | 12/12 |

All 72 array pairs improved. The other short controls (unit addition, integer arithmetic, calls, integer range parsing and AST recursion) had ratios from 0.932 to 1.073 on macOS and 0.956 to 1.040 on Linux. The Linux run used a three-vCPU arm64 VM on a shared machine. These are workload-specific observations.

**Native integer range parsing slowed slightly on this Mac.** The short case moved from 4.92 to 5.28 ms. With [longer loops](long-d41e7d1-darwin-arm64.json), 500,000 iterations parsing `72` and `301` into a bounded `u16` took 75.04 and 76.85 ms. In [three further builds per revision](range-d41e7d1-darwin-arm64.json), 60 pairs with balanced random order gave 73.56 and 74.20 ms (+0.87%). The later build was faster in 10 pairs. A control with two identical later binaries gave 74.17 and 74.35 ms. Neither separating the float code, using `from_chars`, nor precomputing overflow cutoffs improved this case in local experiments. The cause remains open. A separate 24-pair `f32` control with 250,000 iterations moved from 68.06 to 62.89 ms.

The [macOS](bench-d41e7d1-darwin-arm64.json) and [Linux](bench-2b11b69-linux-arm64.json) benchmarks also verify the four-job result, dispatch count and resource counters. The table compares each worker count with one worker on the same host. With 12 samples the nearest-rank p95 equals the maximum.

| Host | Workers | Median ms | p95 ms | Ratio to one worker |
|---|---:|---:|---:|---:|
| macOS arm64 | 1 | 255.29 | 266.72 | 1.00x |
| macOS arm64 | 2 | 133.64 | 134.19 | 1.91x |
| macOS arm64 | 4 | 72.50 | 76.03 | 3.52x |
| Linux arm64 | 1 | 391.91 | 937.04 | 1.00x |
| Linux arm64 | 2 | 277.83 | 532.78 | 1.41x |

For the 500-function module, median check and LLVM emission times were 5.47 and 10.06 ms on macOS, 4.60 and 8.59 ms on Linux. In a separate [24-pair macOS comparison](checks-d41e7d1-darwin-arm64.json) the corresponding medians moved from 5.30 to 5.31 ms and from 9.86 to 9.86 ms. Each compiler rejected the invalid fixture. Every emitted module had all 502 expected definitions.

### Rebuilding the same behavior

On macOS arm64, source trees at `2b11b69` and `d41e7d1` in different directories produced identical compiler and runtime archive bytes with Apple Clang 21 and the flags below. Repeat with `b` in place of `a` in the second directory. The resulting release executables printed the expected array result and both had SHA-256 `adcb8d3b480cfaeeef5a78481bc887be0204b2c9c84a54a13dcc8a995940ec65`. The default debug outputs differed. This checks a particular host toolchain and configuration.

```sh
export SOURCE_DATE_EPOCH=1700000000 SALUS_REPRODUCIBLE=1 ZERO_AR_DATE=1
make -C compiler/prototype BUILD_DIR=build-repro-a CXX=clang++ CXXFLAGS=-O2 -j2 all
compiler/prototype/build-repro-a/salus build --release -o array-release tests/bench/array_write.sal
./array-release
shasum -a 256 compiler/prototype/build-repro-a/salus compiler/prototype/build-repro-a/libsalus_rt.a array-release
```

## Latency and repeatability

The [Linux x86-64 run](https://github.com/kcenon/salus-lang/actions/runs/49461584595) passed 92 M2 tests. Two cases ran ten times through Rust, AST, MIR and native. A separate calculation on the [20 raw rows](../m2-equivalence/evidence/2b11b69-linux-x86-64/ack-measure.jsonl) matched the [per-group percentiles and counts](../m2-equivalence/evidence/2b11b69-linux-x86-64/ack-summary.json). All 80 trials were equivalent. The 360 validated TCP ACKs had 360 corresponding receiver traces. The longest took 8.837036 ms on Rust, the first request in the first repeat of `training-admission`. Every request retained the 250 ms deadline, including full validation, with fresh disk journals, no warmup and no harness retry.

Two independent checks matched the [manifest](../m2-equivalence/evidence/2b11b69-linux-x86-64/build.sha256) to the nine transferred files. The retained records allow summary and metadata checks. Rebuilding the binaries or authenticating their producer requires additional evidence.

- **Failures still count.** The [single-runner sample](../m2-equivalence/evidence/37a3415-linux-x86-64/ack-summary.json) completed 79/80 trials, retaining 328 ACKs. Rust timed out at 250.441492 ms after the receiver reached journal completion code. The trace cannot isolate the cause. The new workflow reduces competing build traffic. It cannot bound storage or scheduling delays.
- In a separate macOS arm64 experiment during [406][406], initial Rust and native launches missed the deadline at 251.397041 and 251.310292 ms. That series completed 78/80 with 356 recorded ACKs. A new series with the same two worker digests completed 80/80 with 360 ACKs and a maximum of 15.902 ms. The [two raw series](../m2-equivalence/evidence/pr406-darwin-arm64/) have only the two worker digests for provenance. This difference warrants separate first-launch measurements.
- A [second failure](https://github.com/kcenon/salus-lang/actions/runs/49465420045) occurred on a fresh runner at `d41e7d1` with the same two worker hashes as `2b11b69`. The [archive](../m2-equivalence/evidence/d41e7d1-linux-x86-64/) records 79/80 and 356 timings. AST timed out in `frame_wait` at 250.426532 ms on the first training request. Its last event was `mark_attempt` 45.842926 ms after `ordinal`. The guest's cumulative I/O pressure counter (`some`) rose by 1,651.466 ms during this series, compared with 121.650 ms in the preceding one. Neither counter isolates the request or the cause.

[414][414] preserves validated durations in a diagnostic field on a timed failure and checks the phase sequence on success. The new trace marks lock acquisition and the instant before COMMIT, so writing the trace can itself add time inside the transaction. Disk-backed SQLite still uses DELETE and FULL. The runner prefers a separate guest block device where possible. The [PR check](https://github.com/kcenon/salus-lang/actions/runs/49467915144) used a shared ext4 device and passed 96 M2 tests and all 80 trials with 360 ordered traces and a maximum of 28.916394 ms. An independent restart test delayed request three. Only the first two ACK durations survived for diagnosis. There was no successful timing report.

On the [merged revision](https://github.com/kcenon/salus-lang/actions/runs/49470413337) the [Linux run](../m2-equivalence/evidence/929befc-linux-x86-64/) again used shared ext4 and passed 96 M2 tests, nine file digest checks and all 80 trials. The maximum of 360 ACKs was 200.813766 ms on AST, request 1 of `retry-and-rejection` repeat 2. Four intervals from just before a journal COMMIT to the next marker totaled 193.089 ms. These intervals also include trace writes and scheduling time. A passing series gives little assurance about the next run.

The [macOS arm64 series at d41e7d1](../m2-equivalence/evidence/d41e7d1-darwin-arm64/) used a newly copied compiler and newly built workers, then the same files again. The initial series failed (78/80, 356 recorded ACKs). Rust and AST missed the first admission at 252.154833 and 252.187584 ms. Rust spent about 247.7 ms between dispatch and staging. The last AST event was dispatch. A second series on unchanged binaries passed 80/80, with 360 ACKs and a maximum of 14.973292 ms. Both results stand. Across these failures, the retained ACK count covers the timings of fully successful four-engine rows only.

## Independent checks and limits

- Independent calculations exercised 16,093 decimal inputs per path across AST, MIR, native, sanitized and release builds. Direct runtime probes with ASan and UBSan checked 1,000 array edits and 80,000 concurrent copies. Removing cache invalidation in a disposable build broke the capture-size check.
- The extra ASan and UBSan pass on `2b11b69` ran 79 tests in 13 suites including unit display, returned references, arrays, CLI contracts and language server requests. All passed. An independent decimal and argument checker also passed 694 cases on both the regular and instrumented compiler.
- A separate set of 110 reference programs gave 55 expected successes, 44 `E_BORROW`, four `E_MOVE` and seven `E_TYPE` results on AST and MIR. Another independent comparison covered four debug sessions on six compiler versions. With no historical CLI supplied, changing the expected line number for the first stop failed just that subtest.
- Separate tests exercised reborrows and disjoint fields, and rejected a substituted compiler, incomplete reports and changed build records. The sample kit checks one MIR decision linked to two requirements. A fresh same-host release comparison costs another build. Signing, custom linking and cross-target builds can change the bytes. A match does not establish the historical producer or qualify a product.
- [Track M](../../docs/prereg/g1-decision-package.md) ran without a Salus installation in the portable input tree. The test covered 40 M1 and 17 offline M2 tests, 42 HU cases, 398 UCUM cases, 39 pressure pairs and eight gateway comparisons. Changing the pressure factor or omitting a seed test failed independently. Two Rust reference cases and 16 live reference tests also ran without Salus. Full M1 and cross-engine runs still need the compiler.

## Next decisions and checks

| Priority | Work | Completion evidence |
|---|---|---|
| 1 | Keep the release decision separate from test results. For [G1](../../docs/prereg/g1-decision-package.md), record the UTC data cutoff, actual P0 and P1a effort, available hours and a conservative schedule. Compare alternatives if it exceeds 12 months. | Owner decision on [investment](https://github.com/kcenon/salus-lang/issues/17) and the [product process](https://github.com/kcenon/salus-lang/issues/36). Keep the [Track M handover](https://github.com/kcenon/salus-lang/issues/101) ready if Track L stops. Participant observations remain unmeasured and are outside the revised gate. |
| 1 | Keep the ACK limit and measure initial worker launches separately from repeated runs under representative disk load. | Retain every attempted request and incomplete trial with its phase trace and worker hashes. Treat a missed deadline as a failed run. |
| 2 | Follow up on the surviving mutations, unsupported documentation examples and missing acceptance scenarios. | Add discriminating tests or reviewed equivalence arguments, exercise the annotated diagnostics when their prerequisites exist, and link each executable control to an explicit scenario. |
| 2 | Recheck timings and coverage on comparable builds as the code grows. | Publish raw paired samples with expected answers. Have the owner decide any threshold using [the preregistration](../../docs/prereg/toolchain-quality.md). |

[398]: https://github.com/kcenon/salus-lang/pull/398
[399]: https://github.com/kcenon/salus-lang/pull/399
[400]: https://github.com/kcenon/salus-lang/pull/400
[401]: https://github.com/kcenon/salus-lang/pull/401
[402]: https://github.com/kcenon/salus-lang/pull/402
[403]: https://github.com/kcenon/salus-lang/pull/403
[404]: https://github.com/kcenon/salus-lang/pull/404
[405]: https://github.com/kcenon/salus-lang/pull/405
[406]: https://github.com/kcenon/salus-lang/pull/406
[407]: https://github.com/kcenon/salus-lang/pull/407
[408]: https://github.com/kcenon/salus-lang/pull/408
[409]: https://github.com/kcenon/salus-lang/pull/409
[410]: https://github.com/kcenon/salus-lang/pull/410
[411]: https://github.com/kcenon/salus-lang/pull/411
[412]: https://github.com/kcenon/salus-lang/pull/412
[413]: https://github.com/kcenon/salus-lang/pull/413
[414]: https://github.com/kcenon/salus-lang/pull/414
