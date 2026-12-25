# Concurrency

> **Language**: **English** | [한국어](concurrency.ko.md)

Concurrency in Salus is built around **scoped tasks**. A task cannot outlive the scope that created it, and a scope does not finish until all work started inside it has completed. The prototype makes this execution **deterministic**: given the same source, input, and schedule, it always runs in the exact same order, making order-dependent bugs findable and reproducibly debuggable.

![Structured Concurrency, Virtual Clock & CPU Worker Pool](../images/diagrams/structured-concurrency.svg)

| Goal | Construct |
|---|---|
| Run waiting work (channels, timers) concurrently | `s.spawn(async_fn_call)` |
| Run independent computations across multiple CPUs | `s.spawn_parallel(fn_call, priority)` |
| Exchange values between tasks | `Channel<T>` (e.g., `Channel<i32>`, `Channel<str>`) |
| Protect shared mutable state with poisoning | `Mutex<T>` / `RwLock<T>` (`LockError`) |
| Supervise child tasks with restart budgets | `task::supervise` |
| Cancel work if a deadline passes | `task::timeout_at(tick, …)` |
| Share an integer across tasks | `AtomicI32` |
| Process arriving items one by one | `for await item in producer` |
| Deferred work that owns its values (for server callbacks; rarely useful today) | `async move { … }` |
| Share a single value across multiple owners | `Arc<T>` |

## Tasks and Channels

```salus
module relay;

async fn produce(ch: Channel<i32>, value: i32) {
    ch.send(value).await;               // Waits here if the bounded buffer is full
}

async fn main() {
    let ch = channel::bounded(1);       // Single-slot bounded buffer
    task::scope(async |s| {
        s.spawn(produce(ch, 7));
        let received = ch.recv().await; // Waits until a value arrives
        io::println(received);
    }).await;                           // Waits for all tasks in the scope to complete
}
```

```text
7
```

- Functions that can wait are declared with `async fn`, and suspension points are marked with `.await`. Call sites make it visible where execution may yield to another task.
- Spawn tasks with `s.spawn(…)` inside `task::scope(async |s| { … }).await`.
- Channels support typed values via `Channel<T>` (e.g., `i32`, `f64`, `str`, constructed with `channel::bounded::<T>(capacity)` or `channel::bounded(capacity)`). Sending an incompatible type produces `E_TYPE`.
- If no runnable task remains to wake waiting tasks (deadlock), the runtime reports `E_RUNTIME`.

## Async Iteration

`for await` awaits the producer's `async fn next(&self) -> Option<T>` in turn, runs the loop body for each `Some` item, and ends on `None`.

```salus
module feed;

struct Ticks {
    start: i32;
    limit: i32;

    async fn next(&self) -> Option<i32> {
        let now = time::now();
        let n = now - self.start;
        time::sleep_until(now + 1).await;       // Waits until the next item is ready
        if n == self.limit { None } else { Some(n) }
    }
}

async fn main() {
    var total: i32 = 0;
    for await n in (Ticks { start: time::now(), limit: 3 }) {
        total += n;
        io::println(n);
    }
    io::println(f"total {total} at tick {time::now()}");
}
```

```text
0
1
2
total 3 at tick 4
```

- The producer expression is evaluated once and dropped when iteration ends. Wrap a struct literal in parentheses when writing it directly, as in the example above.
- The loop waits for the next item only after the current item's body finishes; items are not processed concurrently.
- If an item is a `Result`, handle it inside the body with `?` or a pattern. `break`, `continue`, and `return` are also supported.
- You can destructure items directly with tuple patterns such as `(item, n)`.

## Owned Futures

**This feature has few practical uses today.** Owned futures are designed for server architectures where a server invokes a handler per message and executes the returned future later. If that future borrowed outer values, those references would dangle once the handler returned, so the future must own its values. The MLLP server example in the design uses this pattern ([05 §5.2](../05-network-hl7.md#52-hl7-v2)). However, callback-registering server APIs (`std.net`, `med.hl7`) do not exist yet, and `s.spawn(…)` does not accept owned futures. Right now, all you can do is store a future in a local variable and await it in the same function, which produces the same result as calling and immediately awaiting an `async fn`. To run work concurrently, use [Tasks and Channels](#tasks-and-channels) above.

`let pending = async move { time::sleep_until(3).await; value };` captures only the outer bindings used by its body. Owned values are moved when the block is created, and copyable values are copied at that point. The body starts running when `pending.await` executes. A future can be awaited only once. Discarding an unstarted future with `let _ = pending;` only drops its captures. Inside the body, `return` and `?` return from that future.

Each `async move` block has a unique inferred type. You can store it in a local, pass it to a type-inferred closure, or return it from a synchronous `move` closure. Borrowed references cannot be captured. `s.spawn(…)` continues to take a direct async function call. [Ownership, cancellation, and source comparison](../prereg/p1a-doc-typecheck.md#owned-async-move-futures)

## Shared Ownership Handles

`Arc::new(value)` moves a value into a shared box. `handle.clone()` creates a separate owning handle pointing to the same box. `let moved = handle` moves a single handle, and the payload is destroyed once when the last handle is dropped. The type argument of `Arc<T>` preserves the value's nominal type.

You can call `&self` methods of the payload through a handle. Async shared methods are awaited immediately at the call site, and temporary handles stay alive until the await completes. Direct field access on the payload, by-value receivers, `&mut self`, and borrows escaping a method are out of scope. A synchronous `move` closure can own an `Arc` handle and call `clone()` on each invocation to create a new handle. An `async move` block owns the handles it uses.

```salus
module shared;

struct Config {
    name: str;
    ~Config() { trace::audit("drop-config"); }

    fn label(&self) -> str { self.name }
}

async fn main() {
    let first = Arc::new(Config { name: "ward-a" });
    let second = first.clone();
    io::println(first.label());
    let pending = async move {
        time::sleep_until(2).await;
        second.label()
    };
    io::println("created");
    io::println(pending.await);
    io::println("done");
}
```

```text
ward-a
created
ward-a
done
audit:drop-config
```

`second` is moved into the `async move` block, and `first` is dropped when `main` returns. Once both handles are gone, `Config`'s destructor runs once.

Task submission accepts `Arc<T>` handles when `T` satisfies both `Send` and `Sync` (for example, `Arc<Mutex<T>>`). `Send` move-only values (including move-only structs, `Vec`, locks, `Cell<T>`, and non-`Arc` structs containing `Arc`) fail with `E_MOVE`, and non-owned / copyable non-`Send` types (such as direct raw pointers, pointer-bearing channels or arrays, `Arc<T>` whose payload lacks `Send` or `Sync`, and `&str`) are rejected at compile time with `E_TYPE` across `s.spawn`, `s.spawn_parallel`, and `task::supervise`. Values that are both non-`Arc` move-only and non-`Send` (such as lock guards — `MutexGuard`, `RwLockReadGuard`, `RwLockWriteGuard` — as well as `Cell<*const T>` or move-only structs containing raw pointers or other non-`Send` fields) hit the `Send` check first on `s.spawn_parallel` (`E_TYPE`), whereas `s.spawn` and `task::supervise` check move-only ownership first (`E_MOVE`). [Ownership, thread boundaries, and source comparison](../prereg/p1a-doc-typecheck.md#shared-ownership-with-arc)

## CPU Jobs

Pure computations that do not wait on channels or timers are submitted as CPU jobs. In native executables, they run concurrently on real worker threads.

```salus
module tiles;

fn tile_total(tile: [i32; 4]) -> i32 {
    var total: i32 = 0;
    for value in tile {
        total += value;
    }
    total
}

async fn main() {
    task::scope(async |s| {
        s.spawn_parallel(tile_total([1, 2, 3, 4]), task::Priority::Low);
        s.spawn_parallel(tile_total([10, 20, 30, 40]), task::Priority::High);
        let first = s.join_next().await;    // Result of the earliest-submitted job
        let second = s.join_next().await;
        io::println(f"{first}, {second}");
    }).await;
}
```

```text
10, 100
```

- Priorities are `task::Priority::Low`, `Normal`, and `High` (default `Normal`). Priority affects **start order**.
- `s.join_next().await` returns results in **submission order**, not completion order, so output is invariant to the number of workers.
- Job functions cannot perform external effects such as I/O; doing so triggers `E_TYPE` at the submission site.
- At most **`256`** uncollected CPU jobs per scope and queued jobs in the native worker pool (`kJobLimit`) may be pending at once; overflowing this queue limit fails closed rather than allocating unbounded work.

Built executables let you choose the worker count at runtime:

```sh
salus build -o tiles tiles.sal
./tiles                       # Automatically starts up to 4 workers on first job
./tiles --job-workers 0       # Runs sequentially without worker threads (reference)
./tiles --job-workers 8       # Fixed-size worker pool (1..64)
./tiles --job-stats           # Prints per-worker processed counts to stderr
```

Splitting jobs too finely makes execution slower than running sequentially. In Apple M1 measurements, aggregating a 4096×1024 image in 256-row chunks with 4 workers was about 2.7× faster than sequential execution, whereas splitting a 512×256 image into 128 jobs of 4 rows each was slower. See [`examples/windowed_jobs.sal`](../../examples/windowed_jobs.sal) for bounding unjoined jobs on streams of unknown length, and [CPU Job Review Log](../prereg/thread-pool-jobs.md) for measurement conditions.

## Virtual Clock and Timeouts

Time in the prototype is a **virtual tick**, not a wall clock. The clock advances to the next deadline only when all runnable tasks are waiting. Timeout tests therefore finish immediately without sleeping and always produce the same result.

```salus
module deadline;

struct Guard {
    ~Guard() { trace::audit("drop-child"); }    // Destructor still runs even on cancellation
}

async fn delayed() {
    let guard = Guard {};
    time::sleep_until(5).await;                 // Sleeps until tick 5
    io::println("late");
}

async fn main() {
    let completed = task::timeout_at(3, async |s| {
        s.spawn(delayed());
    }).await;                                   // Cancels child task when deadline expires at tick 3
    if !completed {
        io::println("timeout");
    }
}
```

```text
audit:drop-child
timeout
```

`task::timeout_at(tick, …)` returns `true` if the scope completes before the deadline, or `false` if the deadline expires and cancels the tasks inside. Values held by cancelled tasks still run their destructors. In the example above, `late` is never printed.

## Shared Values and Execution Order

`AtomicI32` is an integer read and written by multiple tasks. Each individual load or store is atomic, but another task can interleave **between a load and a store**.

```salus
module counter;

fn increment(cell: AtomicI32) {
    let previous = cell.load();
    cell.store(previous + 1);       // Another task may interleave between read and write
}

async fn update(cell: AtomicI32) {
    increment(cell);
}

async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| {
        s.spawn(update(cell));
        s.spawn(update(cell));
    }).await;
    let count = cell.load();
    assert(count == 2);
    count
}
```

Under the default schedule, this program returns 2 with no issue (`salus run --trace-result` prints `result i32:2`). However, there is an interleaving where both tasks read 0 before either writes, and in that schedule the assertion fails.

### Exploring All Possible Schedules

`--explore-schedules` runs the program repeatedly across different task scheduling choices. The repository includes the same example:

```sh
salus run --engine mir --explore-schedules examples/lost_update.sal
```

When a failing schedule is found, the command exits with code 1 and prints a JSON report on stdout containing the reproducing schedule path (`failure.schedulePath`).

| Report `status` | Exit code | Meaning |
|---|---|---|
| `complete` | 0 | All possible schedules for this input were explored with no failures |
| `panic` | 1 | A failing schedule was found; `failure` gives the location and reproduction path |
| `limited` | 3 | Exploration hit a limit before finishing. Increase with `--max-schedules N` (default 256) and `--schedule-depth N` (default 8) |

### Reproducing a Found Schedule

Pass the reported path to `--schedule-path` to replay only that exact schedule. You can also stop inside the debugger under the same schedule:

```sh
path='v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2'
salus run --engine mir --schedule-path "$path" examples/lost_update.sal     # Reproduces the exact failure
salus debug --schedule-path "$path" examples/lost_update.sal                # Inspects in debugger: panic on, c, locals
```

A schedule path identifies the same execution only when the source and input are unchanged. Add `--fingerprint` during exploration and pass `--expect-replay digest` during reproduction to reject mismatched sources or inputs before running. In VS Code, the **Explore Task Schedules** command does the same thing and opens the selected result directly in the debugger. [Extension Guide](../../editors/vscode/README.md#finding-schedule-dependent-task-errors)

Several predefined schedules can be selected by name: `--schedule receiver-first` (default), `sender-first`, `deadline-first`, `store-first`, and `load-first`. Passing `--trace-tasks` prints task creation, suspension, and resumption to stderr.

## Current Limitations

- Channels are generic (`Channel<T>`, e.g., `i32`, `f64`, `str`).
- `Arc<T>` handles may be transferred into tasks (`s.spawn`, `s.spawn_parallel`, and `task::supervise`) when `T` satisfies both `Send` and `Sync` (such as `Arc<Mutex<T>>`); `Send` move-only parameters (including non-`Arc` aggregates containing `Arc`) fail with `E_MOVE` across all three, non-owned / copyable non-`Send` or non-`Sync` types (direct raw pointers, pointer-bearing channels/arrays, `Arc` with non-`Send`/`Sync` payloads, and `&str`) fail with `E_TYPE` across all three, and values that are both non-`Arc` move-only and non-`Send` (lock guards as well as `Cell<*const T>` and move-only structs containing raw pointers or non-`Send` fields) report `E_TYPE` on `s.spawn_parallel` and `E_MOVE` on `s.spawn` and `task::supervise`.
- Calling an async function without awaiting it is `E_TYPE`. Either `.await` it directly or `spawn` it in a scope. To discard it intentionally, write `let _ = f(…);`, in which case the function body does not execute. Binding an owned future to a name without awaiting it is also `E_TYPE`.
- Deterministic simulation time uses virtual ticks; prototype async socket polling via `LiveIo` / scheduler (`salus.net` / `tls` / `http`) exists alongside virtual timers, whereas high-level async runtime abstractions (async file streams and P3 clinical network stacks) remain pending.
- References (`&`) cannot be passed to tasks. Pass owned values or shared handles such as channels and `AtomicI32`.
- Pending CPU jobs are bounded at **`256`** (`kJobLimit`) uncollected jobs per scope and queued pool entries.
- Mutual exclusion and read-write locking use `Mutex<T>` and `RwLock<T>` (typically shared across tasks via `Arc<Mutex<T>>` / `Arc<RwLock<T>>`); locking returns `Result<Guard, LockError>`, poisoning `Mutex<T>` on any holder panic and `RwLock<T>` when a write-guard holder unwinds with a panic across all three engines (`CL-44`; a read-guard panic leaves `RwLock<T>` unpoisoned).
- `task::supervise` monitors spawned child tasks with explicit restart budgets across AST, MIR, and native engines, while rejecting non-`Send` / non-`Arc` move-only arguments at compile time (`E_MOVE` / `E_TYPE`).
- Schedule exploration covers scheduling choice points of cooperative tasks, not every real-time interleaving of native worker threads. CPU jobs avoid worker-count-dependent results by forbidding external effects and returning results in submission order.

For detailed run examples and trace output, see the channel, CPU job, virtual clock, and atomic sections in [Usage](../usage.md#verifying-channel-receive-order).
