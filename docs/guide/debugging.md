# Debugging and Execution Recording

> **Language**: **English** | [한국어](debugging.ko.md)

There are three tools for finding bugs: the **debugger** for stepping through a live run, **schedule exploration** ([Concurrency](concurrency.md#exploring-all-possible-schedules)) for finding order-dependent bugs, and **execution recording** for replaying a run that already happened. Both the debugger and replay run on the MIR interpreter.

![Dual-Execution Pipeline & Differential Equivalence](../images/diagrams/dual-execution-pipeline.svg)

## Debugger

```sh
salus debug examples/prototype.sal
```

Debugger commands are read from stdin and debugger output goes to stderr. Program output remains on stdout.

```text
(salus) b 9
breakpoint on line 9
(salus) c
[breakpoint] main at examples/prototype.sal:9:5 (task 1, frame 1)
(salus) s
[step] total at examples/prototype.sal:5:5 (task 1, frame 2)
(salus) locals
  first: f64[mg] = 250 mg
  second: f64[mg] = 750 mg
(salus) bt
#0 total at examples/prototype.sal:5:5 (frame 2)
#1 main at examples/prototype.sal:9:5 (frame 1)
(salus) q
```

| Command | Action |
|---|---|
| `c` | Continue to the next breakpoint or program end. Starts the program on the first call |
| `s` / `n` / `o` | Step in / next statement / step out to caller |
| `b line` | Set a breakpoint on that line. Run `b` alone to list breakpoints |
| `b line hit N` · `hit >=N` · `hit %N` | Stop on the Nth hit, from the Nth hit onward, or every Nth hit |
| `b line if expr` | Stop only when `expr` is true. Can be combined with hit counts |
| `d line` | Delete a breakpoint |
| `locals` / `bt` | Local variables in the current frame / call stack |
| `panic on` | Stop on panic before unwinding (before destructors run) |
| `watch name` | Stop in the modifying task when a visible `AtomicI32` changes |
| `sources` | List file IDs in a multi-file program. Set breakpoints in other modules with `b file_id:line` |
| `reload` | Hot-swap saved function bodies during execution |
| `q` | Quit |

- Stop and step messages include the active task and frame (`(task 1, frame 1)`) for inspecting concurrent execution; there is no separate CLI `threads` command.

- Strings and protected values are masked as `<masked>` in variable views so patient information is not exposed in the debugger UI (including nested string fields; `--show-strings` reveals non-PHI strings while keeping `Phi<T>` masked).
- Scalar types (`i64`, `u32`, `f32`), ranges, structs, enums, `Option`, `Result`, tuples, fixed arrays, `Vec`, and `Arc` display structurally in `locals`; only zero-field nominal markers/guards, closures, opaque runtime resources, and opaque synchronization primitives such as `AtomicI32` display as `<opaque>`.
- Conditional breakpoint example: `b 4 hit 1 if n == 0` stops on the first visit where the condition is true.
- To inspect values at the moment of a panic, enter `panic on` first and then `c`.

### Hot-Reloading Function Bodies During Execution

While paused at a breakpoint, you can edit and save a function's **body** and enter `reload`. Subsequent calls to that function will run the new body, while calls already in progress finish with the original body. If you change a function signature, struct layout, or imports, restart the session. [Detailed rules](../usage.md#hot-reloading-function-bodies-while-debugging)

### In VS Code

Press **F5** to start and click next to line numbers to set breakpoints. Right-click a breakpoint to add a condition or hit count. Variables, the call stack, and the task list appear in the **Run and Debug** view. Saving a file applies body hot-reload automatically when `salus.debug.reloadOnSave` is enabled (disabled by default; manual **Apply Modified Function Bodies** is also available). [Extension Guide](../../editors/vscode/README.md#inspecting-values-at-breakpoints)

## Recording and Replay

If you record a run once, you can replay the exact same run later and open it in the debugger — useful for reproducing a one-off failure at your desk.

```sh
salus run --record timeout.salrec examples/timeout.sal      # Records execution trace
salus replay timeout.salrec --info                          # Prints recording summary without running
salus replay timeout.salrec                                 # Replays the exact run
salus replay timeout.salrec --debug                         # Replays inside the MIR debugger
```

```text
{"version":1,"engine":"ast","input":"empty","events":3}
```

Before running, replay verifies that the source and input match the recording; during execution, it checks that task scheduling and virtual clock ticks match; at the end, it verifies that the return value or panic location matches.

| Replay exit code | Meaning |
|---|---|
| 0 | Normal exit matching the recording |
| 1 | Reproduced the recorded panic |
| 2 | Key, source, or input mismatch, or replay diverged from the recording |

### Programs with Input

By default, a recording stores only the **length and hash** of the input the program read. Supply the same input again when replaying.

| Case | Record | Replay |
|---|---|---|
| Reads no input | `run --record R.salrec app.sal` | `replay R.salrec` |
| Reads an input file | `run --record R.salrec --input in.txt app.sal` | `replay R.salrec --input in.txt` |
| Embed input in the recording | `run --record R.salrec --embed-input --input in.txt app.sal` | `replay R.salrec` |

`--embed-input` stores the raw input text inside the recording. Use it only with synthetic data; it is not intended for storing real patient data.

### Recording from Built Executables

Executables created with non-`--release` `salus build` (for programs without `live_io` binary I/O) can record themselves without the compiler or source files; `--release` binaries intentionally strip execution recording (`[CL-01]`) and exit with code 2 if `--record` or `--embed-input` is passed:

```sh
salus build -o shift examples/cleanup_panic.sal
printf 'bed 1\n' > in.txt
./shift --record shift.salrec --input in.txt
salus replay shift.salrec --input in.txt        # Replays on the dev machine with the MIR interpreter
salus replay shift.salrec --input in.txt --debug
```

A native run can be inspected afterward in the interpreter and debugger. Runs that end in a panic record the file, line, and column, so replay stops at the exact same location.

### Protecting Recording Files

- Each `.salrec` file is authenticated and encrypted with a fresh nonce (XChaCha20-Poly1305).
- The key is created on the first recording at `$XDG_STATE_HOME/salus/record.key` (or `~/.local/state/salus/record.key`). **Replay requires the same key.** To replay on another machine, transfer the key as well.
- Recordings and keys are created with owner-only read/write permissions.
- Per-run limits are 16 MiB of consumed input and 1,000,000 events.

### Advanced Usage

Recording a debug session itself (`debug --record`), replaying a hot-reloaded session across revisions (`--keep-sources`, `--sources-from`), resuming an interrupted session in place (`resume`), and managing the source store (`salus sources`) are covered step by step in [Usage: Execution Recording](../usage.md#recording-execution-and-reopening-at-breakpoints).

## Which Tool to Use

| Symptom | Try first |
|---|---|
| A value is not what you expected | `b line` and `locals` in `salus debug` |
| Fails only on specific input | Conditional breakpoint `b line if expr`, or add a `#[test]` for that input |
| A panic occurs | `panic on` then `c`, then inspect `bt` and `locals` |
| Fails intermittently (task order) | `run --explore-schedules` → `debug --schedule-path` |
| Interpreter and native build disagree | `E_TEST_DIFF` via `salus test --engines=both` |
| Want to re-examine a failure that already happened | Record with `--record`, then `replay --debug` |
