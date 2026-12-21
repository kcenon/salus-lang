# Job-Only Native Parallelism

> **Language**: **English** | [한국어](thread-pool-jobs.ko.md)

**The adoption recommendation is conditional adoption.** For independent CPU computation, `thread_system`'s pool, worker, and job structure is a good fit. Salus users decide how to partition inputs and combine results; the runtime handles thread creation, worker reuse, queue bounds, and shutdown. The first candidate for an external library is native CPU jobs taking owned data. Currently, Salus AST, MIR, and native can run cooperative tasks via `s.spawn` and submit prioritized CPU jobs via `s.spawn_parallel`. P1b's sequential reference execution and P2's native worker pool share the same job priority and result rules. The Salus runtime uses a pool implemented with the C++ standard library. Below are measurements of the Salus executable along with separate experiments on the upstream C++ pool. [Salus concurrency design](../02-syntax.md#210-async-and-structured-concurrency) · [Reviewed thread_system commit](https://github.com/kcenon/thread_system/tree/0f284b585356edbe58f958da297cf68a8e40067b)

## What the User Writes

When gathering statistics across image tiles, individual tiles do not need to wait on one another. The user only writes a function taking one tile batch and returning partial statistics, plus the merge order. Below is the tile-statistics flow targeted for the product; the runnable prototype example uses integer sums as partial statistics.

```text
Job fn       summarize(owned tile batch) -> (input index, partial stats)
Inside scope Submit `s.spawn_parallel(summarize(batch))` per batch
Scope exit   Collect all results and merge in input index order
Store        Persist final merged statistics once
```

In this setup, jobs do not need to lock a shared accumulator or coordinate execution order. Batch sizes can have library defaults backed by per-workload measurements. Merging or storing that waits on results is placed after the preceding computation completes. The runnable C++ example's `batch` function likewise submits lambdas and collects results in submission order. [Benchmark source](../../review/thread-pool/measure.cpp)

| Component | Behavior Verified Upstream | Role in Salus |
|---|---|---|
| Job (`job`) | `submit` wraps a callable as a job and returns a `future` for the result. | Represents one self-contained unit of computation owning its input and its result. |
| Worker (`thread_worker`) | Pulls a job from the queue, runs `do_work()`, and takes the next job. | Runs jobs only while occupying a core; waiting on other jobs returns to the scope's scheduler. |
| Pool and queue (`thread_pool`, `job_queue`) | Multiple workers share a queue. The default queue is unbounded; a bounded queue rejects submissions when full. | The runtime sets worker count and pending job/byte limits and reports completions and failures to the scope. |

If inter-job dependencies grow more complex, the upstream DAG scheduler can be evaluated. For the first experiment, multiple independent jobs with a single merge suffice. [Job submission](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/core/thread_pool_impl.h#L33-L56) · [Worker execution](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_worker.cpp#L568-L605) · [Bounded queue](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/core/job_queue.cpp#L103-L133) · [DAG dependencies](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/dag/dag_scheduler.h#L120-L142)

## Reference Policy for Job Priorities

Priority attaches to **each submitted job**. Using the same function and pool, tiles from an interactive request can be submitted with `s.spawn_parallel(tile_total(tile), task::Priority::High)`, while background aggregation tiles use `task::Priority::Low`; omitting priority defaults to `Normal`. Cooperative tasks registered via `s.spawn` run according to the events they await (channels, timers, etc.). [Salus example combining both](../../examples/cpu_jobs.sal)

Whenever the next CPU job starts, the pending job with the highest effective priority is chosen, breaking ties by earliest submission. Running jobs are not preempted. Every time 8 other CPU jobs start while a job waits, its effective priority rises by one level: `Normal` competes on par with `High` after 8 starts, and `Low` after 16. Because earlier-submitted jobs that reached the same tier also run in turn, this count does not bound start time or latency. Given identical job start counts, record and replay make identical decisions. Upstream `thread_system`'s typed queues provide an optional **elapsed-time aging** setting. [Salus scheduler](../../compiler/prototype/scheduler.cpp) · [Upstream wait-time aging config](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/impl/typed_pool/priority_aging_config.h#L79-L109)

Results are stored per scope. `s.join_next().await` consumes `i32` results in submission order. Jobs accepted into a scope whose results have not yet been consumed still count toward the 256-job cap even after finishing execution. The 22-job regression test verifies same-tier FIFO, wait aging, and submission-order collection across all three engines. [Engine regression tests](../../tests/g2/test_engines.py) · [CLI usage and trace output](../usage.md#checking-cpu-job-priorities-and-results)

## Per-Worker Preferred Tiers and Fallback

`thread_system`'s `typed_thread_worker` takes at construction **the job tiers this worker pulls in preference order**. For example, a `{RealTime, Batch, Background}` worker checks `RealTime` first whenever pulling a job; if empty, it checks the next queue and runs the first job it can dequeue from its list. If all are empty, the worker waits. Running jobs run to completion. The default list includes all three tiers, and tiers can be reordered or excluded (e.g., `{Batch, RealTime}`). Since multiple workers can query the same queues concurrently, each worker applies this rule when dequeuing. [Worker constructor](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/impl/typed_pool/typed_thread_worker.h#L66-L91) · [Worker wait and execution](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/typed_thread_worker.cpp#L52-L85) · [Queue order scan](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/aging_typed_job_queue.cpp#L470-L516)

Into the live pool of pinned upstream commit `0f284b5`, two jobs of each of the three tiers were enqueued in mixed order before starting workers, with default wait-time aging disabled. The ordering below also reflects FIFO within each tier. [Reproducible C++ test](../../review/thread-pool/worker_preferences.cpp)

| Worker Tier List | Actual Processing Order | Remaining Jobs |
|---|---|---|
| `RealTime → Batch → Background` | 2 RealTime → 2 Batch → 2 Background | None |
| `Batch → RealTime` | 2 Batch → 2 RealTime | 2 Background |
| Add a `Background`-only worker to the pool above | Added worker processes 2 Background | None |

**New secondary-tier arrivals to an already idle worker were also measured.** Right after a `{RealTime, Batch}` worker observed both queues empty, one Batch job was submitted via `enqueue` on the running pool. Under default settings, in all three runs it did not complete within the 500ms observation window and was only processed during `stop(false)`. Calling `set_wake_interval(std::chrono::milliseconds{5})` after worker construction and before start caused all three runs to complete before shutdown was requested (5ms is the queue re-check interval). At this commit, the typed pool forwards submissions to the queue, while the worker's default wait uses its own condition variable. [Pool enqueue](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/typed_thread_pool.cpp#L92-L103) · [Worker wait mechanism](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/core/thread_base.cpp#L141-L178) · [Idle-state reproduction test](../../review/thread-pool/worker_preferences.cpp)

### Per-Worker Assignment in Salus

Salus also supports specifying per-worker tier lists for native execution. A worker scans its list from the front and uses FIFO within the first tier that has a job available. For example, giving one worker `Low,Normal,High` and submitting two short jobs per tier computes 2 Low, 2 Normal, and 2 High in that order. Pairing a `High`-only worker with a `Low,Normal` worker runs each job on a worker that permits its tier. Any tier covered by no worker is diagnosed at the submission site. Enqueuing a new job notifies waiting workers. [CLI usage](../usage.md#selecting-job-priority-classes-per-worker) · [Worker queue tests](../../tests/g2/cpu_job_pool.cpp)

Worker assignment order is independent of the reference schedule by which the program observes results and panics. For example, if one `Low,High` worker has two long-running Low jobs and one High job waiting, the initial dispatch order is Low, Low, High, whereas logically High is first and the worker needed for it could be tied up in an infinite loop or deep recursion. Speculatively started pure computations check every 4,096 cancellation checkpoints whether that job is in the queue and all workers eligible for it are busy. If so, the worker parks the computation and picks the next job by the same tier selection rule; parked computations are re-run from their original inputs by the same worker while keeping their initial dispatch ordinal. Jobs that may run user destructors are submitted only on their own turn in the reference schedule. [Reference scheduler](../../compiler/prototype/scheduler.cpp) · [Dispatch, panic, and replay comparison tests](../../tests/g2/test_engines.py)

## Overload and Lifetime Verification

Each scope retains at most 256 uncollected results after submission. The native pool permits at most 256 uncleaned jobs and 64 MiB of total captures across all scopes. When 256 jobs are pending in an outer scope, an additional submission in an inner scope fails; collecting one outer result allows the inner scope to submit a new job and receive its own result. Distinct result values are used across scopes to detect cross-scope mixing as well. [Scope and capture-limit tests](../../tests/g2/test_engines.py)

The streaming example allows at most 8 uncollected jobs in flight at once. Submission and collection across 519 input lines were compared across AST, MIR, native reference execution, and two native pool configurations. On Apple M1, processing 257 lines of 272 KiB each on two workers totaled 71,581,696 bytes of input content, with `--job-stats` recording a peak concurrent capture of 2,228,920 bytes; the first result arrived on the eighth line while input was still open. [Streaming example](../../examples/windowed_jobs.sal) · [Reproduction commands](../usage.md#processing-large-inputs-with-a-bounded-number-of-jobs)

A test ensured that the first High job panics only after all four workers have entered their callbacks, while the other three jobs exit at cancellation checkpoints used by native code. Both default and typed pools verify that the scope reports the first panic's location and message and drops all four jobs' inputs. [Scheduler + pool integration tests](../../tests/g2/cpu_job_pool.cpp)

In pool-shutdown contention tests, after occupying three workers, two producers' submissions and `cancel_pending()` start on the same signal. In the default FIFO pool all three workers are occupied; in the typed pool a fourth worker handles Normal. The typed pool verifies that a batch submitting Normal and High together is either accepted in full or rejected in full. Already-running jobs deliver their value or original exception; discarded pending jobs deliver `broken_promise` to their `future`; and submissions after pool close are rejected at the call site. Drop counts for each input and entry counts for each callback are tracked separately. Cancellation is also injected right before a worker parks a computation and right after re-queuing it to verify that a cancelled computation never restarts. [Submit/cancel contention tests](../../tests/g2/cpu_job_pool.cpp)

On 2026-11-20 on macOS ARM64, this C++ pool test passed 24/24 times in a standard build and 12/12 times under ThreadSanitizer. Linked against the Linux x86-64 release runtime, it passed 6/6 times under QEMU.

## Interface with the Salus Runtime

1. **Scopes and ownership.** Existing `s.spawn` runs on the deterministic cooperative scheduler and is designed to borrow outer values. The MIR and native prototypes preserve a host stack per started task. Moving this model directly onto a fixed-size pool would deadlock when parents occupy workers while waiting on children. Initial parallel jobs are therefore restricted to synchronous computations with owned `Send` inputs and return values, while scope waiting, channels, and I/O remain on the existing scheduler. [Stackful runtime](../../compiler/prototype/task_runtime.cpp) · [Scope join](../../compiler/prototype/scheduler.cpp)
2. **Saturation and errors.** Immediately after starting the pool, verify actual queue capacity. Cap job count and input bytes at the submission window. On saturation, either park the submitter in the scheduler or return an explicit saturation result. Because upstream `submit` reports submission failure via a `future` holding an exception, the adapter must translate it into a Salus error, and panics during execution must link back to the original job and source location. [Submission failure path](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/core/thread_pool_impl.h#L38-L56)
3. **Cancellation and shutdown.** Cancelling a scope closes new submissions and cancels pending jobs; running jobs exit at cooperative cancellation points or finish computing. The scope returns only after confirming every accepted job has exited and released its owned values. Upstream `stop()` waits for running jobs to finish but does not drain queued jobs, so that single call cannot implement Salus scope shutdown. [Upstream shutdown example](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/README.md#L173-L186)
4. **Execution order and replay.** The sequential reference executor and native pool share the same job functions and merge rules. Completion order of pure computations is unconstrained; externally visible results and writes are applied in the scope's defined order. Completions racing with cancellation or panics are recorded by job ID and scope delivery order for replay. Performance metrics need not contain patient data payloads. [Record/replay design](../04-dual-execution.md#445-record-and-replay)

## Salus Native Job Measurements

The native binary starts a fixed worker pool on the first CPU job. The scheduler dispatches the current job in turn and assigns next-priority independent computations to idle workers. Even if a worker returns early, its value or panic is applied at its turn in the reference schedule. For example, on a path where a job panics before the parent's next print, both 1-worker and 4-worker runs exit before that print. [Scheduler](../../compiler/prototype/scheduler.cpp) · [Fixed worker pool](../../compiler/prototype/cpu_job_pool.cpp)

The compiler also inspects synchronous functions called by a job. Functions handling move-only values are dispatched on their original turn because a second panic during drop can abort the process. Cancellation checks are inserted into loops and call-making function entry points of speculatively runnable jobs and their helpers. If an earlier job panics and makes later work unneeded, the scope can still drop captures and exit even if a later job is in an infinite loop. [LLVM codegen](../../compiler/prototype/mir_llvm.cpp) · [Panic/cancel parity tests](../../tests/g2/test_engines.py)

Inputs are synthetic images of two sizes, generating pixel values from row coordinates and counting pixels at or above a threshold. On 2026-11-20 on an 8-physical-core Apple M1 (macOS 27.2.1, Apple Clang 21.0.0), the same Salus binary was used. After warming up each configuration once, two experiments of 11 rotated runs each were performed. Wall time includes process startup, pool startup, job submission/merge, and shutdown. Every run's output was checked against an independent Python computation: 50,918 for 512×256 and 1,632,440 for 4096×1024. [Salus source](../../review/thread-pool/tile_jobs.sal) · [Measurement script](../../review/thread-pool/measure_salus.py) · [Two measurement tables](../../review/thread-pool/observed-salus-macos-arm64.csv)

The times and capture bytes below were measured on the manual-counter version; the compiler, example, and CSV from that run reside together at commit `beba0a6`. The example in `f667df8`, which introduced ranges, passes row ranges and width as job arguments. Across 18 configurations including direct computation and job execution, pixel counts matched between both versions and per-tier job counts matched expectations. To re-run the earlier measurement procedure verbatim, use the commands below on a `beba0a6` checkout.

| Image | Rows/Job | Mode | Total p50 (ms) | Total p95 (ms) |
|---|---:|---|---:|---:|
| 512×256 | All | Sequential direct call | 4.283 | 4.516 |
| 512×256 | 32 | 4 workers · 16 jobs | 3.641 | 3.940 |
| 512×256 | 4 | 4 workers · 128 jobs | 5.287 | 5.760 |
| 4096×1024 | All | Sequential direct call | 33.639 | 34.198 |
| 4096×1024 | 256 | 1 worker · 16 jobs | 36.301 | 37.155 |
| 4096×1024 | 256 | 2 workers · 16 jobs | 20.526 | 20.803 |
| 4096×1024 | 256 | 4 workers · 16 jobs | 12.594 | 13.258 |
| 4096×1024 | 32 | 4 workers · 128 jobs | 13.521 | 13.926 |

On the large image with 256 rows per job, 4-worker median throughput was **2.67×** sequential (**2.70×** in the independent repeat). On the small image, splitting into 4 rows per job incurred more submission/merge overhead than the parallel speedup. In the first large-image 16-job run measured separately from total time, peak concurrent computations were 4, queued jobs 16, and peak input capture total 1,920 bytes. Submission-to-worker-entry p95 was 2.28 ms (`High`), 4.45 ms (`Normal`), and 7.85 ms (`Low`), with 5, 5, and 6 samples per tier respectively. Because table p95 and p99 use nearest-rank, both equal the maximum across 11 runs.

```sh
make -C compiler/prototype
python3 -IB review/thread-pool/measure_salus.py --repeat 11
python3 -IB tests/g2/test_engines.py -k native_cpu_pool
```

Concurrency verification required all four callbacks to enter before the first could return, and the same four threads met that condition across the next four jobs. Normal results, original source locations of panics, saturation, cancellation of undispatched jobs, and capture cleanup were also verified. Under Apple ThreadSanitizer, both this test and a 256-job run with shared strings and nested arrays passed five times each. The Linux x86-64 compiler and runtime were built on Debian 12 with GCC 12 and Clang 16, confirming 0/1/2/4-worker results, priority traces, and four-thread simultaneous entry under QEMU user mode. Throughput and latency on physical Linux x86-64 hardware are a separate measurement item. [Concurrent entry and queue saturation tests](../../tests/g2/cpu_job_pool.cpp) · [Language vs. native execution parity](../../tests/g2/test_engines.py)

## Upstream C++ Pool Measurements

Measured on 2026-11-20 on Apple M1 (8 physical cores), macOS 27.2.1, Apple Clang 21.0.0, CMake 3.31.10 Release build. On 16,384 synthetic rows, each row ran 128 iterations of the same 64-bit integer mixing function. The sequential baseline calls the same function directly; the parallel path pre-starts the pool and times from job submission through final result merge. After warming up all five configurations once, each was measured 21 times in rotated order. Below, p50 and p95 are **total batch elapsed time** from the first run. [Raw data from 2 independent runs](../../review/thread-pool/observed-macos-arm64.csv)

| Execution Mode | Rows per Job | Jobs Submitted | p50 (ms) | p95 (ms) |
|---|---:|---:|---:|---:|
| Sequential direct call | 16,384 | 0 | 2.117 | 2.150 |
| 1 worker | 1 | 16,384 | 9.881 | 10.049 |
| 1 worker | 128 | 128 | 2.354 | 2.426 |
| 4 workers | 1 | 16,384 | 13.024 | 14.108 |
| 4 workers | 128 | 128 | 0.642 | 0.734 |

Submitting 128 rows per job to 4 workers yielded **3.30×** median throughput over sequential; submitting 1 row per job on the same 4 workers expanded batch time to **6.15×** sequential. With 1 worker, both batch sizes were slower than sequential. Repeating in a fresh process gave 2.116 ms sequential and 0.641 ms for 4 workers / 128 rows. Every run verified its computed sum directly against the precomputed sequential expectation. The CSV `checksum` is the cumulative sum of 22 sequential expectations (including warm-up) to confirm identical inputs across runs. 128 rows is specific to this synthetic workload; optimal batch size and performance for the Salus runtime or real codecs must be re-measured on those workloads.

**A queue behavior requiring attention before integration was also found.** At the reviewed commit, the builder path `with_workers(1).with_queue(capacity 1)` left the active queue queried right after `start()` unbounded: both the builder and the pool's worker registration set the same queue twice, and when a worker stopped its previous queue, the pool created a fresh default queue on start. The benchmark passed the bounded queue to the pool constructor and registered each worker once; on that path, with one worker occupied and one job queued, the third submission was immediately rejected while the first two completed. [Builder registration](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool_builder.cpp#L98-L130) · [Pool worker registration](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool.cpp#L412-L437) · [Worker queue swap](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_worker.cpp#L114-L151) · [Queue selection on pool start](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool.cpp#L212-L234)

### How to Reproduce

Run from the Salus repository root with a C++20 compiler, CMake, and Git. This experiment pinned `thread_system` and `common_system` to the commits below and used system simdutf 9.3.3, with work stealing at its default off setting. The program prints the builder path's active queue capacity to stderr and measurements plus checksum as CSV to stdout, exiting with code 1 if queue-saturation checks or result comparisons fail. [Experiment build definition](../../review/thread-pool/CMakeLists.txt) · [common_system source](https://github.com/kcenon/common_system/tree/9edf2e5b91461353c296821e33fff1df4a2395e2)

```sh
work=$(mktemp -d)
git clone https://github.com/kcenon/thread_system.git "$work/thread_system"
git -C "$work/thread_system" checkout --detach 0f284b585356edbe58f958da297cf68a8e40067b
git clone https://github.com/kcenon/common_system.git "$work/common_system"
git -C "$work/common_system" checkout --detach 9edf2e5b91461353c296821e33fff1df4a2395e2
cmake -S review/thread-pool -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DTHREAD_SYSTEM_SOURCE_DIR="$work/thread_system" \
  -DCOMMON_SYSTEM_INCLUDE_DIR="$work/common_system/include"
cmake --build "$work/build" --target salus_job_review salus_worker_preferences --parallel 4
"$work/build/salus_worker_preferences"
"$work/build/salus_job_review"
```

## JPEG-LS Frame Decoding Comparison

Frame batch sizes were tested using the codec for DICOM's JPEG-LS Lossless transfer syntax. The first input is `t16e0.jls` from the JPEG-LS conformance corpus, with ground truth given by the companion 256×256 single-component 12-bit PGM (65,536 pixels). Additional frames were generated by permuting pixel positions and intensities and compressing losslessly. Sets of 9 and 65 frames were batched by 1 or 8 frames per job so as to include a partial trailing batch. [Public source and ground truth](https://github.com/team-charls/charls/tree/14b654dff1efed4d04e278ff3e99f0a486cf20cc/test/conformance) · [DICOM PS3.5 A.4.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_A.4.3.html)

All configurations run the same CharLS 2.4.5 decode function and collect counts of pixels with brightness ≥ 2048 in submission order. Compared modes are direct call, Salus reference execution, default Salus pool, ordered (typed) Salus pool, and upstream typed pool. The Salus paths call the C++ runtime entry points used by native `spawn_parallel` and `join_next`, with the codec and upstream pool linked into the review binary. This experiment compares frame-codec and worker-dispatch cost prior to handling DICOM files or patient metadata. [Codec and Salus execution paths](../../review/thread-pool/jpeg_ls_review.cpp) · [Upstream typed pool adapter](../../review/thread-pool/jpeg_ls_upstream.cpp)

Job tiers cycle through Low, Normal, High. A 1-worker config uses `Low → Normal → High`; 2-worker uses `High → Normal` and `Low → Normal`; 4-worker adds `Normal → High` and `Normal → Low`. For the upstream pool, all jobs are enqueued first in the same tier order before starting workers, and the pool shuts down after receiving all results. Arrivals to an idle pool are handled separately in the [secondary-tier arrival test](#per-worker-preferred-tiers-and-fallback) above.

Before timing, **every decoded pixel** is verified across all 44 configurations. Truncated headers, valid near-lossless JPEG-LS images, and flipping the least-significant bit of ground truth must surface as distinct errors. Timing includes pool creation/shutdown, submission and collection, decoding, and bright-pixel counting; input reading/compression and full-pixel comparison occur outside the timed window. Per-batch results are checked on every run and configuration order rotates by one slot. `peak_active` and per-tier `start_p95_ms` in the CSV come from the separate pixel-verification run; start latency runs from batch dispatch request to each job's first callback entry, with columns left blank if no job of that tier exists. [Separate PGM histogram and CSV checker](../../review/thread-pool/check_jpeg_ls.py)

On 2026-11-20 on an 8-physical-core Apple M1 (macOS 27.2.1, Apple Clang 21.0.0, simdutf 9.3.3), two fresh processes ran sequentially, warming up each configuration once and measuring 22 times. 9 frames totaled 540,596 compressed bytes and 152,165 bright pixels; 65 frames totaled 3,917,775 bytes and 1,755,843 bright pixels. The table shows first-run batch times (ms), with p95 being the 21st of 22 sorted values. [First measurement CSV](../../review/thread-pool/observed-jpeg-ls-macos-arm64.csv) · [Independent repeat CSV](../../review/thread-pool/observed-jpeg-ls-macos-arm64-repeat.csv)

| Frames | Frames/Job | Jobs | Sequential p50 | Default Salus 4-Worker p50 | Typed Salus 4-Worker p50 / p95 | Upstream Typed 4-Worker p50 / p95 |
|---:|---:|---:|---:|---:|---:|---:|
| 9 | 1 | 9 | 9.318 | 3.525 | 3.535 / 3.949 | 3.358 / 3.936 |
| 9 | 8 | 2 | 9.250 | 8.422 | 8.404 / 8.487 | 8.335 / 8.388 |
| 65 | 1 | 65 | 67.658 | 19.502 | 19.323 / 19.439 | 19.019 / 19.134 |
| 65 | 8 | 9 | 67.611 | 26.453 | 19.278 / 26.390 | 19.001 / 19.076 |

Batching 9 frames into 8 and 1 leaves only two concurrent jobs; splitting into 1 frame per job engaged all four typed workers and cut median time from 8.404 ms to 3.535 ms. At 65 frames / 1 frame per job, the typed Salus pool achieved 3.50× sequential median throughput (3.56× in the independent repeat), while the upstream typed pool's median was 1.57% and 1.27% shorter respectively. For 65 frames batched by 8, typed Salus p95 exceeded 26 ms in both runs (second-run p95: 26.435 ms typed Salus, 26.362 ms upstream).

**The prototype's default pool is retained.** The main speedup on the same codec came from distributing frames in parallel. Deciding whether to embed the upstream adapter in the product runtime requires physical Linux x86-64 timing distributions plus cancellation, panic, and replay equivalence when wired into the Salus scheduler. On macOS, standard, ASan/UBSan, and ThreadSanitizer builds each passed all 44 configurations and error-propagation checks. An x86-64 ELF built on Debian 13 with GCC 14.2 and linked against the Salus 0.30.0 Linux runtime passed the same checks under QEMU. Initial candidate CharLS 2.4.2 was excluded due to a UBSan diagnostic, and the table was measured on 2.4.5. [Final codec version](https://github.com/team-charls/charls/releases/tag/2.4.5)

Use the `work` folder and build directory created by the CMake setup commands in the previous section, building the Salus runtime and review binary with the target platform's C++20 compiler.

```sh
make -C compiler/prototype
git clone --branch 2.4.5 --depth 1 https://github.com/team-charls/charls.git "$work/charls"
git -C "$work/charls" rev-parse HEAD    # 14b654dff1efed4d04e278ff3e99f0a486cf20cc
cmake -S review/thread-pool -B "$work/build" -DCHARLS_SOURCE_DIR="$work/charls"
cmake --build "$work/build" --target salus_jpegls_review --parallel 4
corpus="$work/charls/test/conformance"
"$work/build/salus_jpegls_review" "$corpus" --check
"$work/build/salus_jpegls_review" "$corpus" 22 > "$work/jpeg-ls.csv"
python3 -IB review/thread-pool/check_jpeg_ls.py "$corpus" "$work/jpeg-ls.csv"
```

## Next Experiments for Product Adoption

| Stage | Decision Criteria |
|---|---|
| P1b reference execution | Executed with synchronous jobs returning integers. Verified priority-reordered batches, submission-order collection, deadline termination/panics/drops, and record/replay. Ownership transfer of move-only structs is follow-up scope. [Engine parity tests](../../tests/g2/test_engines.py) · [Static check and replay tests](../../tests/prototype/test_cli.py) |
| P2 native experiment | Compared pixel aggregation and real JPEG-LS decoding across sequential, reference, and 1/2/4 workers. Recorded timings and concurrency across frame counts, job sizes, and typed dispatch on Apple M1. Re-measure the same inputs on physical Linux x86-64. |
| Overload and lifetime | Tests empty/full queues, concurrent submit with shutdown, cancellation of parked jobs, and panics when all four workers are busy across both default and typed pools. Streaming and nested-scope tests confirm submission capacity reuse after normal collection. [Reproduced scenarios and results](#overload-and-lifetime-verification) |
| External dependency choice | After real-codec comparison, the prototype keeps its own pool. Wiring the upstream pool into the product will be judged on identical scheduler semantics, target-platform latency, and maintenance burden. If linked directly, reflect the BSD-3-Clause notice and exact `common_system`/simdutf versions in the SBOM. [Upstream license](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/LICENSE) |

## Reproducing the Same Computation in a Project

The minimal project declaration `entry "cpu_jobs.sal";` placed in `examples/` points to the existing tile example. Job tiers live in `spawn_parallel` calls in `.sal`, while worker preferred/fallback tiers are configured via `--job-worker-order` on the native binary or `salus.native.workerPriorities` in VS Code. AST and MIR verify reference ordering, while actual parallel throughput is measured in native. [Worker configuration and expected output](../usage.md#checking-cpu-job-priorities-and-results)
