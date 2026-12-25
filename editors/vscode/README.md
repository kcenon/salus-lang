# Salus for VS Code

> **Language**: **English** | [한국어](README.ko.md)

Opening a `.sal` file activates the **Salus** language mode. It highlights functions, types, unit-annotated numbers, string interpolation, and nested block comments. Line and block comment toggling, bracket auto-closing, and auto-indentation are supported.

In a new `.sal` file, type `sal-main` and accept the completion to insert a runnable example. `sal-fn` inserts a function with parameters and a return type. You can check the active language mode in the status bar.

### Quick Navigation

- [Installation](#installation) · [Running and Building](#running-and-building-in-the-editor) · [Test Explorer](#running-in-test-explorer) · [Breakpoint Debugging & Replay](#inspecting-values-at-breakpoints)
- [Definitions & Types](#navigating-definitions-and-types) · [Formatting](#formatting-salus-documents) · [Live Diagnostics](#checking-errors-while-editing) · [Building VSIX from Source](#building-the-package-from-source)

## Installation

VSIX packages are not tracked in Git. In a fresh clone, build one yourself with `npm ci` and `npm run package`; the filename uses the numeric core version from `package.json` (currently `0.2.0` pre-release aligned with root [`VERSION`](../../VERSION) `0.2.0-alpha.4`, superseding earlier `0.33.0`–`0.39.0` prototype extension numbering). [Building the Package from Source](#building-the-package-from-source) In VS Code, run **Extensions: Install from VSIX...** and select the VSIX matching your OS and CPU. On Apple Silicon Macs, you can also install from the terminal as shown below. The package bundles the Salus interpreter, compiler, and native runtime. [Installing from a VSIX in VS Code](https://code.visualstudio.com/docs/configure/extensions/extension-marketplace#_install-from-a-vsix)

```sh
code --install-extension editors/vscode/salus-darwin-arm64-0.2.0.vsix
```

On Linux x86-64, install `editors/vscode/salus-linux-x64-0.2.0.vsix`. You will see `salus-lang.salus@0.2.0` in the installed extensions list. `.sal` files open in **Salus** mode and `.salproj` files open in **Salus Project** mode.

## Running and Building in the Editor

| Open File | Action | Result |
|---|---|---|
| `.sal` | **Run Current File** | Runs `main` in that source file. |
| `.salproj` | **Run Project** or **F5** | Reads the project and runs `entry` or starts debugging from that entry source. Relative paths are resolved against the project file's directory. |
| `.salproj` | **Verify Project** | Checks declared requirements and verification functions and prints test results in the terminal. Native comparison requires `clang++`. |

Open `examples/traceability.salproj` and click **▶ Run Project** to print `true` from the declared entry file. **Verify Project** checks requirement/hazard-control traceability links and runs tests across all three executors. **F5** starts the debugger on the entry source. Duplicate or invalid directives in `.salproj` appear with line and column numbers in **Problems**. Keep team-shared programs and verification scopes in the project file, and personal debug options in `launch.json`. On the CLI, pass the same file to `salus verify examples/traceability.salproj`.

Opening `examples/cpu_jobs.sal` and clicking **▶ Run Current File** prints `tiles 10, 100, adjusted 115`. The example dispatches the later-submitted `High` job first, while results remain in submission order (`10`, `100`). Tile sums are computed with `for value in tile`. Use `sal-for` for array iteration and `sal-for-range` for `for i in 0..end`; use `..=` for an inclusive upper bound. Inside a scope body, type `sal-job` to fill in the compute function, arguments, and job priority. Changing the final identifier of `task::Priority::High` to `Urgent` reports `E_NAME` in **Problems**.

When you choose **Build and Run Native**, CPU jobs automatically share up to 4 workers. Set `salus.native.jobWorkers` to `2` and enable `salus.native.jobStats`, then re-run to inspect the assigned worker count and actual peak concurrency via `job-pool workers=2` and `peak-active` in the terminal. A worker setting of `-1` uses the default allocation, and `0` runs sequentially as a reference execution.

To assign priority tiers per worker, add `"salus.native.workerPriorities": [["High", "Normal"], ["Low", "Normal"]]` to your settings JSON. When `salus.native.jobWorkers` is `-1`, two workers are started to match the list length: the first prefers `High`, the second prefers `Low`, and both handle `Normal` as a fallback. With `jobStats` enabled, `job-claim` in the terminal shows each job's worker number and actual claim order.

1. Create `hello.sal` in a trusted folder and insert the `sal-main` snippet, or open `examples/prototype.sal` directly from the repository.
2. Click **▶ Run Current File** in the top-right editor toolbar (or **Run → Run Without Debugging**, **Ctrl+F5**). Your edits are saved and the output appears in the integrated terminal. For programs reading stdin, type input in the same terminal and press Enter. The default engine is the AST interpreter; set `salus.run.engine` to `mir` for the MIR interpreter or `native` for a compiled executable.
3. To run the same file once with a different engine, open the editor **… → Select Run Mode and Run** menu and pick **AST Interpreter**, **MIR Interpreter**, or **Build and Run Native**. Subsequent **▶** runs continue using your default setting.
4. Clicking **Build Native** writes the executable under `.salus-build/` in the source directory (even in single-file windows). For `hello.sal`, the output is `.salus-build/hello`. To build and run in one step, use the editor **…** menu or **Salus: Build and Run Native** in the Command Palette; the new binary launches only after a successful build.

To compare engines, open `examples/logic.sal`, click **▶ Run Current File**, and then choose **… → Select Run Mode and Run → Build and Run Native**. Both terminals print `false`, `true`, `false` on separate lines; on the first call, the group count is 0 so the right-hand division is short-circuited.

To test a single function interactively, run **Salus: Open Interactive Interpreter (REPL)**. It saves the current `.sal` file and loads its module. In `examples/prototype.sal`, entering `total(250[mg], 750[mg])` prints `1 g`. Bind values with `let`, and inspect with `:type expr` and `:own name`. Opening the REPL from another language file or an empty window starts an empty session. Use `:help` to list commands and `:quit` to exit.

Linting, both interpreters, and the MIR debugger run from binaries bundled in the VSIX. Native builds require `clang++` supporting LLVM 16 or later on the extension host's `PATH` (provided by Xcode Command Line Tools on macOS). To use a different Clang, set `salus.native.clangPath` to its executable path. In remote workspaces, install the extension matching the remote host's OS and CPU. Compiler error locations appear in **Problems**, while linker output and exit codes appear in the **Terminal**.

### Writing Pattern Branches

Type `sal-match` in a `.sal` file and accept the completion to insert a match expression handling two booleans; press Tab to jump between the scrutinee and the two results. Running **▶ Run Current File** on `examples/match.sal` prints `empty`, `paused`, `ready`. Deleting the final `_ => "waiting",` line immediately flags `E_MATCH` with missing value `5` in **Problems** even before saving.

Set a breakpoint on `1..=4 | 8 => "ready",` and press **F5** to stop on the third call. Verify in **Variables** that `count` is `8` and `paused` is `false`. Breakpoint conditions also support pattern expressions over local variables, such as `match count { 8 => true, _ => false }`.

### Writing and Debugging Enums

Use the `sal-enum` snippet to start an enum declaration. In `examples/enum.sal`, expanding `Job` in **Outline** shows its three variants, and expanding `Held` shows its `count` and `retry` fields. Pressing **F12** on `Queued` in a constructor or pattern jumps to that variant's declaration.

Set a breakpoint on `Job::Queued(count)` at line 13 and press **F5**. On the second call, **Variables** shows `count` as `3`. Deleting the final `Job::Held` arm reports `E_MATCH` with `missing Job::Held` in **Problems**.

### Extracting Values with Patterns and Checking Failure Paths

In `examples/pattern_bindings.sal`, placing the cursor on `count` at line 13 and pressing **F12** jumps to the binding on line 10. Setting a conditional breakpoint on line 13 with condition `count == 2` and pressing **F5** lets you inspect the value in **Variables**. Removing `return` on line 11 triggers `E_MATCH` in **Problems** before saving, and restoring it clears the diagnostic.

For new statements, type `sal-if-let` or `sal-let-else` and press **Tab** to fill in the pattern and value. Running the example with **▶ Run Current File** prints `idle`, `ready 2`, `empty`, `review`.

Breakpoint conditions also accept pattern expressions that read only scalar local variables, such as `if let 1..=3 = count { true } else { false }`. If a branch calls an output function, the debugger rejects the condition and explains which expressions are allowed.

### Classifying String Codes

Open `examples/string_patterns.sal` and click **▶ Run Current File**. Output is `accepted`, `retry`, `hold`, `unknown`, `empty`, `skipped`. You can verify identical output under MIR or native via **… → Select Run Mode and Run**.

Type `sal-match-str` and press **Tab** to fill in the scrutinee and response codes. Removing `_ => "unknown",` in the example triggers `E_MATCH` in **Problems** before saving, and restoring it clears the diagnostic.

### Running and Debugging Loops

Open `examples/loops.sal` and click **▶ Run Current File**. Typing `ACK`, an empty line, `BUSY`, and `STOP` one per line in the terminal prints `accepted`, `retry`, `done`. You can test the same input with MIR or native via **… → Select Run Mode and Run**.

Insert new loops with `sal-while` or `sal-while-let`. Pressing **F12** on `code` at line 25 jumps to that iteration's binding. Setting a breakpoint on the loop condition at line 18 and continuing with **F5** pauses right before reading each new input line.

### Running and Checking Mutable Local Variables

Open `examples/batch_latency.sal` and click **▶ Run Current File** to print the sum of four responses and the count meeting the threshold: `total 600 ms, slow 2`. You can run the same aggregation in MIR or native via **… → Select Run Mode and Run**. Insert new counters with the `sal-var` snippet. See `docs/usage.md` for the CLI command to run the same example.

Pressing **F12** on `slow` in `slow += 1` jumps to the `var slow: i32` declaration. Changing `var` to `let` immediately reports `E_TYPE` at the assignment before saving. Restore `var`, place a breakpoint on the assignment line, and hit it twice with **F5** to watch `slow` change from `0` to `1`.

### Specifying a Project Entry File and Run Mode

1. In a folder workspace, open `examples/prototype.sal` and choose **… → Add to Project Launch Configurations**.
2. Pick **AST Interpreter**, **MIR Interpreter**, or **Build and Run Native**. The extension writes the entry file and run mode to `.vscode/launch.json` in that source's folder. If `launch.json` has unsaved edits, review them together with the new entry before saving.
3. Select the added configuration in **Run and Debug**. Even while editing another file, **Ctrl+F5** runs the configured program and **F5** launches its MIR debugger. If you chose native, **Ctrl+F5** builds and outputs `1 g`, `0 mm`, `accepted`.

You can register multiple run modes for the same file. Picking an identical configuration again keeps a single entry; if an entry with the same name has different settings, the extension warns of the conflict. To write one manually:

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Salus Example",
      "type": "salus",
      "request": "launch",
      "program": "${workspaceFolder}/examples/prototype.sal",
      "runMode": "native"
    }
  ]
}
```

Select **Salus Example** in **Run and Debug** and press **Ctrl+F5** to build and run the example regardless of which file is open. The terminal prints `1 g`, `0 mm`, `accepted`. If the build fails or is canceled, the run step is aborted. Pressing **F5** with the same configuration stops at breakpoints in the MIR debugger. `runMode` accepts `ast`, `mir`, or `native` (defaulting to `salus.run.engine` if omitted). Use `"program": "${file}"` to run whichever file is currently active. [VS Code Launch Configurations](https://code.visualstudio.com/docs/debugtest/debugging-configuration)

## Running in Test Explorer

1. Open `examples/logic.sal` and open **Testing** in the Activity Bar. Click ▶ next to `zero_groups_skip_division` to run that single test, or ▶ next to the file to run both tests. Clicking **Run All Tests** in a folder workspace also discovers `.sal` files that have not been opened yet.
2. The default profile uses the AST interpreter. From a test's context menu, open **Run Test Using Profile** and choose **Compare Interpreters and Native** to cross-check AST, MIR, and native results. Native runs require `clang++` or the linker configured in `salus.native.clangPath`. [VS Code Testing](https://code.visualstudio.com/docs/debugtest/testing)
3. Change `assert(!enough_per_group(5))` in the second test to `assert(enough_per_group(5))` and re-run. Clicking the failure message jumps to the failing assertion line. Restore `!` and re-run to pass.

Write new tests with the `sal-test` snippet. Test-only files can also be opened and run. Test Explorer updates the list as you edit and saves the file when running. In a single-file window without a workspace folder, use editor **… → Test Current File**, which follows `salus.test.engines` (`ast`, `mir`, `native`, `both`). For tests that read input, set `salus.test.inputFile`; every test and every engine reads the same bytes from the beginning.

If a test file is the `entry` or falls within the `checks` scope of a `.salproj` in the workspace folder, the extension resolves that project using the same rules as linting and runs `salus test --project`. Thus files under `checks` subdirectories resolve local imports from the `entry` directory just like `verify`. Only the selected file and tests are executed, and same-named tests in other `checks` files are not mixed in. With older compilers that do not recognize `--project`, the extension retries without the project flag.

### Testing by Requirement

1. Open `examples/traceability.sal` and choose **… → Trace Requirements in Current File**. Under `RC-CAPACITY` in the terminal, you will see the implementation function `accepts_count` and the locations of two tests. Missing links or ID collisions appear in **Problems** and link directly to the declaration.
2. Choose **… → Run Tests by ID**. Selecting `REQ-BATCH-SIZE` runs the one boundary test; selecting `RC-CAPACITY` runs both tests, including the out-of-range check. Execution follows `salus.test.engines` (`both` compares AST, MIR, and native).
3. To browse tests across multiple files, use the **Testing** view. Linked IDs appear beside each function, and typing `@` in the filter box lets you filter by Salus ID tags. To reconcile a whole directory against an external requirements list, run `salus trace --requirements requirements.txt src/` from the CLI, with one requirement ID per line. [VS Code Test Tags](https://code.visualstudio.com/api/extension-guides/testing#test-tags)

### Analyzing Git Change Impact

1. Open a `.sal` file inside a Git repository and select **… → Analyze Git Change Impact**. To include all Salus sources and tests in a folder, right-click that folder in **Explorer** and choose the same command.
2. Enter a single commit or revision range. The default `HEAD` compares the latest commit against its first parent; use `main...HEAD` to compare from the merge base. On `examples/traceability.sal` in this repository, `970f286..b6912f6` reproduces the commit that added the example.
3. Inspect modified functions and linked IDs in **Output → Salus Change Impact**, and check `retest` lines for the file, line, and test name in the target commit (the example produces two `retest` lines). Open and run them in the **Testing** view at that source revision. Because analysis reads committed files, open editors do not need to be saved. Remote workspaces use Git on the remote host. [Git Diff Documentation](https://git-scm.com/docs/git-diff)

## Inspecting Values at Breakpoints

1. Open `examples/prototype.sal` and click the left gutter on line 9 (`let mass = total(...)`) to set a breakpoint. Start debugging with **F5** or **… → Debug Current File** (works in single-file windows too).
2. Press **F11** on line 9 to step into `total`. In **Run and Debug → Variables**, inspect `first = 250 mg` and `second = 750 mg`; select `main` in **Call Stack** to view the call site.
3. Press **Shift+F11** to step out to the caller and see `mass = 1 g` in **Variables**. Use **F10** to step over, **F5** to continue to the next breakpoint, and **Shift+F5** to stop.

The debugger runs on the MIR interpreter. Program output and keyboard input appear in the **Salus Debug** terminal. **Variables** and **Watch** evaluate local variable names; plain strings and `Phi`/`PatientId` values display as `<masked>`. In `launch.json`, set `type` to `salus`, `request` to `launch`, and `program` to `${file}` (set `noDebug` to `true` to run without attaching the MIR debugger). Setting `stopOnEntry` to `true` pauses on the first executable statement. [VS Code Debugging](https://code.visualstudio.com/docs/debugtest/debugging)

### Stopping on Specific Values or Hit Counts

1. Right-click the left gutter on line 4 (`if n > 0`) of `examples/branches.sal` and select **Add Conditional Breakpoint**. Enter `n == 0` under **Expression** and press **F5** to pause on the second call to `sign`, where `n` is `0` in **Variables**.
2. Switch the same breakpoint via **Edit Breakpoint → Hit Count** to `2` and restart to pause on the second visit. `N` or `==N` stops on visit N, `>=N` stops on visit N and every visit thereafter, and `%N` stops every N visits (`1 <= N <= 2,147,483,647`).
3. Comparisons on unit-annotated values follow Salus unit rules. On line 5 of `examples/prototype.sal`, `(first + second) as f64[g] == 1[g]` pauses when the sum equals 1 gram.

Condition expressions may use `bool`, `i32`, and `f64` local variables and literals evaluated right before the current statement, along with parentheses, arithmetic, comparisons, negation, and numeric casts. Starting with the runtime bundled in extension 0.16.0, conditions can combine subexpressions with `&&` and `||` (e.g., `n != 0 && 8 / n >= 2` skips division when `n` is 0). The result type must be `bool`. Strings, protected identifiers, function calls, and unit errors are rejected with a reason shown in the breakpoint tooltip. If evaluation fails at runtime (such as division by zero), the debug console reports it once and re-evaluates on the next visit.

Hit counts are tracked per breakpoint across all tasks in the session. Advancing to another statement on the same line within one call counts once. When both a condition and hit count are set, only visits where the condition evaluates to true are counted. In the CLI, `b 4 hit 1 if n == 0` stops on the first call with `n == 0`. Changing the rule or removing and re-adding the breakpoint resets its hit count. If you configure a custom compiler path, conditional breakpoints require the runtime shipped with extension 0.6.0 or newer. [VS Code Conditional Breakpoints](https://code.visualstudio.com/docs/debugtest/debugging#_conditional-breakpoints)

### Stopping on Lines Where Shared Values Change

1. Set a line breakpoint on line 12 (`task::scope`) of `examples/lost_update.sal` and press **F5**. At this point `cell` has finished initializing.
2. In **Run and Debug → Variables**, right-click `cell` and choose **Break on Value Change**. `cell (AtomicI32)` appears in **Breakpoints**.
3. Press **F5** to pause right after a child task executes `store` on line 5. The stop reason shows `0 → 1`, and the call stack shows `increment` and `update`. Under the default schedule, pressing **F5** once more catches the other task changing it from `1 → 2` on the same line.

The watch follows the selected cell even when copied to another name or passed to another function or task. Reads and writes of the same value continue without stopping. You can disable or remove the watch in **Breakpoints**; in a new session, select the variable again. [VS Code Data Breakpoints](https://code.visualstudio.com/docs/debugtest/debugging#_data-breakpoints)

### Stopping Where a Runtime Panic Occurs

Save the following as `divide.sal`:

```salus
module demo;
fn divide(value: i32, divisor: i32) -> i32 {
    value / divisor // Division by zero here is the panic breakpoint location.
}
fn main() { io::println(divide(7, 0)); }
```

1. On the first run, set a breakpoint on the last line with **F9** and press **F5**. Under **Run and Debug → Breakpoints**, enable **Runtime Panic** (off by default).
2. Press **F5** again to pause at `/` on line 3. Inspect `value = 7` and `divisor = 0` in **Variables**, and select `main` in **Call Stack** to jump to the call site passing `0`.
3. Press **F5** to continue; the program unwinds and prints `[E_RUNTIME] i32 division by zero` with exit code 1 in the debug terminal. On subsequent runs, the enabled panic breakpoint alone catches the same error.

Contract violations, assertion failures, array bounds errors, and deadlocks also pause at the offending operation. If a second panic occurs during unwinding, it pauses in that destructor as well. Strings and protected identifiers at the pause site remain `<masked>` in **Variables**. Custom compiler paths require the runtime shipped with extension 0.7.0 or newer. [VS Code Breakpoints](https://code.visualstudio.com/docs/debugtest/debugging#_breakpoints)

### Debugging Multi-File Programs

Programs importing local modules (such as `import ward.left;`) debug with the same **F5** workflow. You can follow along in `review/g2-coverage/linked` in this repository.

1. Set conditional breakpoint `n == 3` on line 5 (`if n > 0 { n + n } else { 0 }`) in both `ward/left.sal` and `ward/right.sal`. Both lines share the same line/column and local variable name.
2. Open `app.sal` and press **F5** or **… → Debug Current File**. You can also start from an open `.salproj` or its Explorer context menu, even when the project's `entry` lives in a subdirectory rather than alongside the manifest.
3. The left module passes through because `n` is `2`, and execution pauses only on line 5 of `ward/right.sal`. **Call Stack** shows `ward.right::twice` and `main` in their respective files, and **Variables** shows `n = 3`. **F11**, **Shift+F11**, and **F10** step across modules under the same rules.

Breakpoints are verified and hit-counted independently per file. Breakpoints set before launch are verified once the runtime reports the linked file list; breakpoints in files not imported by the program remain marked **Not executed in this debug session**. Runtime panic breakpoints, data breakpoints, and launch configurations with `schedulePath`/`scheduleFingerprint` all pause at locations inside imported modules. Strings and protected identifiers remain `<masked>`.

Linked files are distinguished by the paths reported by the runtime. Breakpoints placed on a reported source path bind to that source. Breakpoints placed on another path (such as a symlink target) bind to a source only if the real path resolved when first receiving that path matches the source path, or if it resolved to a unique source at debug start and is not another source's path. Thus, even if you delete a symlink or repoint it to another already-loaded module before or after debugging, breakpoints on the symlink path stop only in the module loaded via that path, and breakpoints on the other module file stop only in that module. Each file has a single breakpoint list, so updating or clearing breakpoints via any path referring to that file updates the same list and preserves hit counts for unchanged breakpoints. Ambiguous paths are never substituted with another file and remain marked **Not executed in this debug session**. There is no artificial file-size limit, so libraries over 64 MiB can be debugged; only files exceeding Node's actual limits (maximum Buffer byte length or maximum UTF-16 string length) are rejected at startup with the reason. String length is measured after UTF-8 decoding, so multi-byte text such as Korean is accepted even if its byte size exceeds that character limit.

Debugging is pinned to the set of files read at launch. If you edit or delete a module while paused, frames in the call stack open the running snapshot marked **(at debug start)**. Because breakpoints cannot be placed in snapshot editors, place them in the saved source files. In regular F5 sessions, after editing and saving the entry source or imported modules, apply them together as one revision with **Apply Modified Function Bodies** ([below](#hot-reloading-function-bodies-while-debugging)); frames still running older revisions open their original text marked **(at debug start)** or **(Revision N)**. **Explore Task Schedules** results also open and save in the same debugger starting from this release ([below](#debugging-and-saving-multi-file-exploration-results)). Saved v2 recordings can be [replayed in the debugger](#recording-and-replaying-real-executions), and the debug session itself can be [recorded](#recording-and-replaying-real-executions) via `recordFile`. Explored schedules can also be debugged by putting the path and fingerprint into a launch configuration or running `salus debug --schedule-path PATH --expect-replay FINGERPRINT` on the CLI. [CLI Example](../../docs/usage.md#stepping-through-a-multi-file-program-with-the-debugger)

If an older extension is paired with this runtime, the runtime exits before starting the program with `E_MODULE_UNSUPPORTED` in the debug terminal rather than misreporting imported-file locations against the entry file. This extension continues to support single-file debugging with older runtimes.

### Finding Schedule-Dependent Task Errors

1. Open `examples/lost_update.sal`. Two tasks each add 1 to the same cell; under the default schedule, `assert(count == 2)` passes.
2. Choose **… → Explore Task Schedules**. The runtime executes the MIR program under different schedules and lists observed return values and panic locations. The picker title shows the actual run count and termination reason.
3. Selecting a **Runtime Panic** entry relaunches the debugger on that exact schedule. At `assert(count == 2)`, local variable `count` is `1` because both tasks read `0` and stored `1`. Selecting a return-value entry pauses on the first statement under a schedule producing that result.

Setting `salus.explore.depth` controls the number of branch points per run (default `8`), and `salus.explore.maxSchedules` sets the maximum runs (default `256`). If the title notes that a limit was reached, unexplored schedules remain. You can cancel exploration from the progress notification. For programs requiring input, set `salus.explore.inputFile`; every explored run reads the same file from the start (default input is empty).

### Saving and Reopening Exploration Results

1. While exploration results are open, choose **Save Reproduction Configuration from This List…** to pick a panic or return value to keep (or run **… → Save Schedule Reproduction Configuration** directly). The extension saves the file path, task choice path, outcome kind, and source/input fingerprint in your current VS Code profile. If an input file was used, keep that file at its original path.
2. Later, open the same source and choose **… → Replay Saved Schedule**. You can debug the saved path even after reopening the window or changing exploration limits. Remove obsolete entries via **Delete Saved Entry…** in the same list.
3. To repeat the same schedule with **F5** in a folder workspace, choose **… → Add to Project Launch Configurations** and select the saved panic or return value, then pick it in **Run and Debug**. The launch configuration stores the source and input paths, schedule, and fingerprint. **Ctrl+F5** follows `salus.run.engine` or the configuration's `runMode`. In single-file windows, use **Replay Saved Schedule**.

### Debugging and Saving Multi-File Exploration Results

The same three commands work for programs importing local modules. They are also available when a `.salproj` file is open, targeting the project's `entry` (even if not beside the manifest) with its directory as the module root.

1. Open the entry file or `.salproj` and select **… → Explore Task Schedules**. The title includes the linked file count (e.g., `4 files`).
2. Selecting a return-value entry starts the MIR debugger with the explored path, input, and fingerprint, pausing on the first statement and finishing with the selected outcome on continue (including results found before hitting an exploration limit).
3. Selecting a panic entry (labeled with the failing module filename, e.g. `Runtime Panic · left.sal line 3`) pauses on that exact line in the failing module file. Per-module breakpoints, conditions, hit counts, data breakpoints, and protected-value masking work just like regular F5 debugging; schedule-pinned sessions reject function-body hot-reloading.
4. **Save Reproduction Configuration from This List…** or **… → Save Schedule Reproduction Configuration** saves the same witness without launching, and can be reopened or deleted from **Replay Saved Schedule** and **Run and Debug**. Saved names include the panicking module filename and line so same-line panics in different modules remain distinct. In a single-file window with a `.salproj` active, saved entries for its `entry` also appear in F5 dynamic configurations.
5. To view a result without the debugger, choose **Replay with MIR Without Debugger…** at the bottom of the list, which runs `salus run --engine mir --schedule-path … --expect-replay …` in a task terminal without creating a debug session or saved entry.

If even a single byte of the input file or any imported module (including transitive imports) changes after saving, the runtime rejects replay with exit code 2 before the first pause or output and does not fall back to a normal run.

The extension requests exploration with `--debug-sources 1 --fingerprint`. Only when an older runtime that does not know the negotiation rejects it as a syntax error (exit code 2, empty stdout, `salus: unknown, incomplete or repeated option '--debug-sources'` plus usage) does the extension retry with `--fingerprint`. Because that linked report has `"debugger":false`, the extension falls back to non-debug MIR execution without offering debug or save items. If an even older runtime rejects `--fingerprint` in the same way, single-file programs debug without a fingerprint as before and saving prompts to upgrade. Timeouts, cancellation, signals, partial output, oversized reports, source/input errors, or results whose failing file is absent from the report's file list are reported immediately without retrying. Older extensions paired with this runtime continue to work because the default report format is unchanged.

Since 0.9.0, the runtime computes the fingerprint from the exact source and input bytes actually read during exploration. Changing even whitespace, newlines, or input file contents aborts replay with exit code 2, and the terminal indicates whether the source or input changed. Re-explore and save a new witness to inspect modified programs. Native builds verify the source at build time and the input at run time.

To share a schedule in `launch.json` with your team, include both the schedule path and fingerprint. The fingerprint below matches `examples/lost_update.sal` with empty input. For other files, obtain `fingerprint` from `salus run --engine mir --explore-schedules --fingerprint FILE`. If an input file is needed, pass `--input FILE` during exploration and set `scheduleInput` in the launch configuration (relative paths resolve against the workspace folder, or the source directory in single-file windows).

```json
{
  "type": "salus",
  "request": "launch",
  "name": "Reproduce Missed Reload",
  "program": "${workspaceFolder}/examples/lost_update.sal",
  "schedulePath": "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2",
  "scheduleFingerprint": "v1.f20bfd31bba51f42ef7dba60cf26c49be87e655e1e1e00405c703e92dcfbfc2d.1f322594f6ec01278576b707dd33d41284c1bc31b235d64a122f1310360ea4c9",
  "stopOnPanic": true
}
```

### Hot-Reloading Function Bodies While Debugging

In a regular **F5** session, edit a function body in a `.sal` file and run **Salus: Apply Modified Function Bodies** from the Command Palette. The command saves and checks the original source. If paused at a breakpoint, it applies immediately; if running, it applies at the next statement or panic (provide input if the program is waiting on stdin).

Already-active calls keep their original bodies and local variables; new calls use the updated code. Opening a frame labeled **Revision 1** in the call stack displays the source as of that revision. Breakpoints in the original file are re-validated against executable lines and conditions in the new revision, and hit counts reset.

- To apply automatically on every save, enable **Salus › Debug: Reload On Save** in settings (off by default).
- For programs importing local modules (launched via entry source or `.salproj`), the entry source and all actually read module files are applied together as a single revision. The command does not save other open documents—it bundles already-saved bytes and warns if any participating document has unsaved changes. **Reload On Save** triggers only when saving the entry source or a loaded module file, sending no requests for unrelated files. Same-named functions, types, and destructors across modules are distinguished by defining file. Older-revision frames in the call stack open their revision text marked **(at debug start)** or **(Revision N)** and stay intact even if files are later edited or deleted; breakpoints cannot be placed in those snapshot editors, while breakpoints in the original files are re-validated per file against the new revision. Check errors report the failing file name and UTF-16 line/column in the new bytes (e.g. `[E_SYNTAX] right.sal line 4, col 21`), appending the logical module name when multiple files share a basename (e.g. `common.sal (west.common) line 3, col 15`). If an imported module path is a symlink, the extension re-resolves its current target when applying or checking unchanged bytes; Reload On Save reacts only to saves of the current target (or the symlink path itself while the link is deleted or dangling), never to a previous target. Restart the session if the set or read order of imported modules changes. Recorded sessions (`recordFile`) apply reloads the same way and record each reload point ([below](#recording-and-replaying-real-executions)). Replay sessions and schedule-pinned sessions are frozen to their launch file set and reject reloads. This extension also rejects reloads with an explanation on older Salus binaries (prompting to update Salus in recorded sessions), while older extensions continue debugging against a fixed snapshot and rejecting recorded-session reloads.
- Fix check errors in the edited file and apply again. If a participating file is replaced by a special file such as a FIFO, neither the extension nor Salus blocks; both report it as if deleted (**Cannot read the source file being debugged** for the entry source, or `E_MODULE_NOT_FOUND` at the import site for an imported module). Restart the session if module declarations, function signatures/contracts, or struct fields change. If a modified async function has pending calls, wait for them to finish before re-applying.
- To record a debug session, add `"recordFile": "${workspaceFolder}/trial.salrec"` (using a new filename) to the launch configuration. `salus replay trial.salrec --info` displays the task, source revision, line, and column of each reload—and for multi-file programs, the paused file index and changed file indices. Modified or early-stopped sessions are excluded from plain deterministic replay. See [below](#recording-and-replaying-real-executions) for multi-file recording details.

### Recording and Replaying Real Executions

1. Open a `.sal` file in a trusted VS Code window, run **… → Salus: Save Execution Recording**, and choose a new `.salrec` filename.
2. Choosing **Terminal Input** or **Use Input File** encrypts and stores the length and hash of consumed input. Choosing **Embed Synthetic Test Input** also encrypts and embeds the consumed input itself. Program output and panics appear in the task terminal.
3. With the same source open, run **… → Salus: Replay Execution Recording** and choose the recording (and the original input file if required). From the first statement, press **F5** to continue to breakpoints, **F10** to step over, or inspect **Variables**.

Programs importing local modules (e.g. `import dose.rate;`) use the same two commands. Running **Save Execution Recording** with a `.sal` entry source or `.salproj` open records the project's `entry`. **Replay Execution Recording** opens these v2 recordings in the debugger, stopping on the first statement and on runtime panics. Because the debugger exposes all reloaded module files, breakpoints inside imported modules hit normally and display their source, call stack, and variables. Replay follows the recorded task schedule and virtual clock; program input comes from the embedded input or chosen input file, and typing into the debug terminal is not forwarded to the program.

- The extension first queries `salus replay R.salrec --info --debug-sources 1 --summary` and opens the debugger if `"debugger":true`. This summary omits the reload-point list in favor of its count and stays under 356 bytes (multi-revision recordings carrying per-reload execution sequence numbers append `"sourcesFrom"`, stopped sessions append `"end"`, and recordings with input boundaries add `"inputBoundaries"`). Only when a previous runtime that does not recognize `--summary` replies with a syntax error (exit code 2, empty stdout, `salus: invalid or repeated replay option`) does the extension retry with `--info --debug-sources 1` (and `--info` on even older runtimes), falling back to non-debug terminal replay when `"debugger":false`. Because older runtimes can produce very large responses (up to ~184 MiB) when many reloads occurred, the extension streams and parses the response incrementally without buffering it whole. Authentication failures, wrong keys, read/format errors, and timeouts (10 s per query) are reported immediately as **Cannot open recording** without retrying.
- Older extensions paired with this runtime receive `"debugger":false` from `--info` and continue replaying completed v2 recordings without reloads in non-debug mode. Completed single-source recordings (`"version":1`) without reloads or early stops open in the debugger across all combinations, including older runtimes (from v0.13 recording introduction until before hot-reload) whose `ready` message does not include revision-1 hashes (limited to released `ready` formats). With runtimes that report hashes, revision-1 source text is retained so the recorded source stays visible even if disk files change during replay.
- Exit codes come from the runtime: `0` when execution finishes matching the recording, `1` when a recorded panic is reproduced at the same file and location. Because `0` can also occur when the command channel closes and stops without full verification, the extension never announces a verified match from exit code alone. If remaining schedule events, consumed input, or outcomes diverge after execution starts, **Debug Console** reports **Could not verify execution recording replay** with exit code 2, and the runtime's diagnostic appears in the debug terminal. If an imported module was modified or deleted, or the key mismatches, the program does not start and the debug terminal logs diagnostics such as `replay source has changed` or `recording authentication failed`.
- Stopping or disconnecting halts the program without verifying the remainder of the recording; the recording file is untouched and replays from the start when reopened. Because replay is a read-only snapshot, **Apply Modified Function Bodies** is rejected.
- Running the same configuration via **Run → Run Without Debugging** (**Ctrl+F5**) replays in a task terminal as before. [CLI Debugger Replay](../../docs/usage.md#replaying-a-saved-v2-recording-in-the-debugger)

An **F5 debug session** for a program importing local modules can also be recorded using `recordFile`. Passing a `.salproj` as `program` debugs its `entry` and bundles all module files read at debug start into a v2 recording. Breakpoints, stepping, and variable inspection in imported modules work identically to unrecorded sessions, and only program input typed into the debug terminal is recorded.

- A session that runs to completion without applying function-body reloads (including ending in a panic) produces a completed recording identical to a non-debug recording: **Replay Execution Recording** opens it in the debugger, and older extensions/runtimes replay it as a v2 recording. A session with applied reloads can be replayed only if per-revision sources were saved via `keepSources` ([below](#replaying-a-session-with-hot-reloaded-function-bodies-revision-by-revision)).
- If you **Stop** or disconnect before completion, the extension closes only the command channel without killing the runtime. The runtime writes a stopped recording containing the schedule and consumed input observed so far—including while waiting for terminal input, capturing only bytes already read from submitted lines—along with the stop location (pause, before program start, or blocked read), and exits with `0`. Selecting this recording in **Replay Execution Recording** replays up to that stop location ([below](#replaying-a-stopped-session-recording-up-to-where-it-stopped)). Stopped recordings with reloads prompt for the per-revision source store first, just like multi-revision recordings below. Stopped recordings created by older Salus releases (including single-file ones) lack stop-location metadata and are rejected with a message explaining they cannot be replayed.
- If the target file already exists, launch fails without starting the program. If a file appears at that path during the session, the runtime leaves it untouched, exits with code 2, and **Debug Console** reports **Failed to save execution recording**. Because no extra notification is shown on success, verify with `salus replay FILE --info`.
- **Apply Modified Function Bodies** and **Reload On Save** work in recorded sessions just as in unrecorded F5 sessions. Each applied revision records the pause location and hashes of all files in that revision (without embedding source text); unchanged bytes or failed applies do not alter the recording. Both completed and stopped multi-revision sessions open in the debugger via **Replay Execution Recording** if per-revision sources were saved with `keepSources` (below). Recordings written by older CLIs (lacking per-pause sequence numbers) are rejected without prompting for input or opening a session; extensions installed before 0.33.0 have a 161-byte summary limit and reject longer summaries as **Cannot open recording**. Older Salus binaries do not support reloads in recorded sessions, so this extension prompts you to update Salus instead of sending the request, while older extensions reject reloads and refuse those recordings as **Cannot open recording**. Launching the same configuration with **Run Without Debugging** (**Ctrl+F5**) performs a plain non-debug recording (`salus run --record`). [CLI Debug Session Recording](../../docs/usage.md#recording-a-debug-session-for-a-multi-file-program)

For frequently opened recordings, add an entry to `configurations` in `.vscode/launch.json`. **F5** opens the MIR debugger and **Ctrl+F5** replays with the recorded interpreter (`runMode` of `ast` or `mir` selects the Ctrl+F5 engine).

```json
{
  "type": "salus",
  "request": "launch",
  "name": "Replay Timeout Recording",
  "program": "${workspaceFolder}/examples/timeout.sal",
  "replayFile": "${workspaceFolder}/timeout.salrec",
  "stopOnEntry": true,
  "stopOnPanic": true
}
```

If input was not embedded and the program read any bytes, specify the input file in `replayInput`. The editor's **Save Execution Recording** records on AST or MIR.

Recordings created by executables built with `salus build` via `--record` (`"engine":"native"` in `--info`) also open via **Replay Execution Recording**. Single-source recordings open in the MIR debugger pausing on the first statement and panics just like other v1 recordings; linked-program recordings follow the negotiated query result just like other v2 recordings (`"debugger":true` from `--info --debug-sources 1 [--summary]` opens the debugger, while `"debugger":false` from unnegotiated `--info` replays in a task terminal). Native recordings reporting contradictory metadata (`replayable`, `interrupted`, `reloads`/`reloadCount`) or unknown engines in v2 recordings are rejected as **Cannot open recording**. Runtimes predating native recording reject them with `invalid or unsupported recording`; older extensions open native v1 in the debugger as v1 and treat native v2 as unsupported. There is not yet an editor menu to record a compiled binary—run `./program --record R.salrec [--input FILE] [--embed-input]` in the terminal. [Recording Built Executables](../../docs/usage.md#execution-recording-for-built-executables) When `salus.run.engine` is `native`, **Save Execution Recording** runs on MIR and displays the engine in the terminal title. Remote windows use the remote host's key (`$XDG_STATE_HOME/salus/record.key` or `~/.local/state/salus/record.key`) and files. On the CLI, open with `salus replay timeout.salrec --debug`.

#### Replaying a Session with Hot-Reloaded Function Bodies Revision by Revision

Adding `keepSources` to a recording launch configuration saves per-revision source files (`salus debug --keep-sources DIR`) for both single-file and multi-file programs (0.36.0). All revision-1 files are written at session start, and changed files are written by SHA-256 filename on each reload. Relative paths resolve against the workspace folder, and specifying `keepSources` without `recordFile` is a launch configuration error. Unsupported combinations such as **Run Without Debugging** (**Ctrl+F5**, `salus run --record`) leave Salus's usage error in the terminal without creating a recording (exit code 2, e.g. `salus: unknown, incomplete or repeated option '--keep-sources'`). Older Salus binaries that do not support single-file source stores reject with `salus: --keep-sources requires a program that imports local modules` and save nothing.

```json
{
  "type": "salus",
  "request": "launch",
  "name": "Record While Saving Revisions",
  "program": "${workspaceFolder}/twins.salproj",
  "recordFile": "${workspaceFolder}/revised.salrec",
  "keepSources": "${workspaceFolder}/kept"
}
```

Selecting a completed recording with applied reloads in **Replay Execution Recording** opens a folder picker for the source store (`kept` above) and then launches the debugger pausing on the first statement and panics (canceling starts nothing; external-input recordings prompt for the input file next). In a launch configuration, pair `replayFile` with `"sourcesFrom": "${workspaceFolder}/kept"`. The debugger re-applies each revision at the recorded pause (`salus replay R.salrec --sources-from DIR --debug --editor`), logs a notice in **Debug Console** for each revision (including pre-start revisions), and re-binds breakpoints to that revision. Output and exit codes match terminal replay.

- Each call-stack frame opens the source text of the revision in which that frame started. If the on-disk bytes at the time of the stack-trace response match that revision's bytes, the real file opens; otherwise (different size, special file such as a FIFO, or unreadable—treated as different without blocking) a read-only view opens (e.g. `left.sal (Recorded Revision 1)`). This check is evaluated at response time, so editing the real file afterward updates the editor until the next stack-trace request re-evaluates disk bytes. Breakpoints cannot be placed in read-only revision views. If neither the original path nor the store holds that revision's bytes (e.g. deleted from the store mid-replay), debugging aborts rather than showing the wrong revision.
- The adapter reads original paths and store files non-blockingly (checking regular-file type and size first, skipping reads on size mismatch). For regular debugging and non-store replay, if `program` is a FIFO or device file, the adapter aborts before launching Salus without opening it (even for unreadable FIFOs); directories, missing paths, unreadable regular files, and symlink loops are forwarded to Salus as before. `sourcesFrom` replay (0.36.0) skips this check and passes the path directly to Salus. When `program` is a `.salproj`, its `entry` is resolved via `salus project` without opening the document. Salus's working directory falls back to the nearest accessible parent directory if the entry directory is missing or inaccessible. **Replay Execution Recording** and `program: "${file}"` also avoid opening non-regular or unreadable files as editor documents, never opening FIFOs or device files.
- Known boundary: frame source selection inspects on-disk bytes and ignores unsaved editor buffers, matching regular debugging and prior replay releases. Because Salus reads non-blockingly and obtains the entry source from the store, replay succeeds even when the original path is a FIFO, directory, missing, or unreadable, opening the recorded revision view for those frames.
- Single-file replay (0.36.0) retains revision-1 source matching the hash reported in `ready` regardless of whether a store is used; if the disk file changes during replay, frames open the retained snapshot read-only (`app.sal (at debug start)` or `(Recorded Revision 1)` with a store). Console notices sanitize newlines in filenames to spaces so they stay on one line.
- Replay is read-only, so **Apply Modified Function Bodies** and **Reload On Save** are rejected. Missing store files, modified files, wrong keys, or unrebuildable revisions fail before launch with diagnostics such as `replay source for revision 1, file 1 is neither at its path nor in the --sources-from directory` in the debug terminal.
- Single-file multi-revision recordings open the same way: revision 1 and recorded revisions use the disk file when its hash matches or the store otherwise, opening read-only views like `app.sal (Recorded Revision 2)`. The adapter negotiates `revisions 1` (without a source list) upon seeing `"replayReload":1` in `ready`. Unnegotiated 0.35.0 adapters refuse to start, and the runtime also rejects unnegotiated clients before producing output or starting tasks (external input is already read during pre-`ready` validation).
- Older Salus binaries that do not support this replay fail before opening the debugger, and extension 0.33.0 rejects the recording as a hot-reloaded or early-stopped session. Launching the same configuration via **Run Without Debugging** (**Ctrl+F5**) runs `salus replay R.salrec --sources-from DIR` in a task terminal. [CLI Multi-Revision Replay](../../docs/usage.md#storing-per-revision-sources-and-replaying-multi-revision-recordings) · [Editor Replay Protocol](../../docs/usage.md#replaying-multi-revision-recordings-in-the-editor)

#### Replaying a Stopped Session Recording Up to Where It Stopped

If you **Stop** an F5 recording session (`recordFile`) before completion (single-file or multi-file), select that recording in **Replay Execution Recording** to replay up to where the session stopped. You are prompted for the input file if external input was read, and for the source store folder first if reloads were applied (canceling starts nothing). The debugger pauses on the first statement, with breakpoints and stepping working normally. Upon reaching the recorded stop location, it pauses regardless of breakpoints, showing **PAUSED ON End of Recording** (or **End of Recording · Runtime Panic** with exception details, or **End of Recording · Waiting for Input**) in the call stack and logging the stop location in **Debug Console**.

- At that stop location you can inspect **Variables**, **Call Stack**, and revision sources. **Continue** (**F5**) and **Step** (**F10**, **F11**, **Shift+F11**) do not advance because execution beyond the stop point is not in the recording; they notify that the recorded session ended here and remain paused until you **Stop** (**Shift+F5**). Output matches what the recorded session produced up to that point, with nothing further. To continue into live execution from there, enable `resumeAfterEnd` below.
- Recordings stopped before the first statement open whether or not input was embedded (`--embed-input`), log in **Debug Console** that the recorded session ended before program start (after any pre-start revisions), and finish without starting the program.
- This replay negotiates `ends 1` upon seeing `"replayEnd":1` in `ready` (without a source list for single-file programs). Older Salus binaries lacking stop-location support reject the recording before launching the debugger. Extension 0.35.0 rejects single-file stopped recordings, and extension 0.34.0 rejects them due to its summary size limit (even with a hand-written launch configuration, the runtime exits with code 0 on continue at the stop point so unrecorded execution is never shown). [CLI Stopped-Session Replay](../../docs/usage.md#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point)

#### Resuming Live Execution from Where a Recording Stopped

To resume a stopped debugging session live from its stop point (0.37.0), add `"resumeAfterEnd": true` to the replay launch configuration. Because **Replay Execution Recording** does not set this property, add it manually in `launch.json`:

```json
{
  "type": "salus",
  "request": "launch",
  "name": "Resume Debug of Stopped Session",
  "program": "${workspaceFolder}/app.sal",
  "replayFile": "${workspaceFolder}/stopped.salrec",
  "replayInput": "${workspaceFolder}/input.txt",
  "resumeAfterEnd": true
}
```

- Up to the end of the recording, replay behaves identically to the above (matching schedule, input, and revisions, failing on any mismatch). When paused at the end of the recording, **Debug Console** notes that continuing or stepping will resume live unrecorded execution (`resumeAfterEnd`).
- Pressing **Continue** or **Step** logs a one-time notice in **Debug Console** that execution is transitioning to live mode (output, input, and schedules are no longer checked against the recording) and executes the request. Subsequent stops, breakpoints, panics, and exit codes behave like regular F5 debugging.
- A recording stopped at a panic unwinds that panic with its diagnostic and exit code 1; one stopped while waiting for input lets that read consume subsequent input; one stopped before program start logs that it is starting live execution from the beginning per `resumeAfterEnd` and runs from the start.
- Program input after resuming comes from remaining bytes in `replayInput` after those consumed by the recording. Recordings with embedded input (`--embed-input`) or no input immediately see EOF.
- With the extension and Salus built from current source, **Apply Modified Function Bodies** and `salus.debug.reloadOnSave` are available once paused in resumed live execution: active frames retain their revision text and new calls use the new body. During replay up to the stop point—and on older Salus binaries—debugging stays on the recorded revisions. To also save a new recording while resuming, add `resumeRecordFile` and `resumeKeepSources` below.
- The adapter negotiates `resumes 1` after `ends 1` and resumes only if Salus marks the end-of-recording event with `"resumable":true`. On older Salus binaries, continue/step is rejected as unsupported; extension 0.36.0 ignores `resumeAfterEnd` and refuses to continue as before. [CLI Resuming](../../docs/usage.md#resuming-real-execution-from-the-end-of-an-interrupted-recording)

#### Recording a Resumed Session to a New File

To stop and resume a resumed session again (0.38.0), add `"resumeRecordFile"` (workspace-relative paths allowed) to the same replay launch configuration. It uses a distinct name because `recordFile` is reserved for non-replay recording sessions and cannot be combined with replay settings.

```json
{
  "type": "salus",
  "request": "launch",
  "name": "Continue Recording Stopped Session",
  "program": "${workspaceFolder}/app.sal",
  "replayFile": "${workspaceFolder}/stopped.salrec",
  "replayInput": "${workspaceFolder}/input.txt",
  "resumeAfterEnd": true,
  "resumeRecordFile": "${workspaceFolder}/again.salrec"
}
```

- Launches the runtime with `salus replay … --debug --editor --record PATH` using the same negotiation and events as resuming. If a file already exists at `PATH`, launch aborts without modifying it.
- Once resumed past the end of the recording, finishing saves the entire execution from program start to the new recording file: running to completion produces a replayable recording, and clicking **Stop** (**Shift+F5**) after resuming produces a stopped recording at the new stop point. Stopping this configuration always closes only the command channel (even before receiving the resume acknowledgment) so Salus decides whether to publish, force-killing only if it does not exit within 2 seconds. You can then pass the new file as `replayFile` to replay and resume again.
- Input handling matches the original recording: embedded-input recordings embed consumed input in the new recording, while external-input recordings store only the fingerprint of consumed bytes from `replayInput`.
- Adding `resumeKeepSources` enables hot-reloading function bodies after resuming: upon resuming, existing revision sources are saved to that store before new revisions are applied (failing to save them logs a diagnostic and does not publish the new recording). To reopen that multi-revision recording, pair the new recording in `replayFile` with this store in `sourcesFrom`. Omitting `resumeKeepSources` keeps running only the inherited revisions (reopen with the original `sourcesFrom`).
- When the session ends, **Debug Console** prints a single-line status. From 0.38.1 onward, status is determined from Salus's exit code (`0` or recorded panic `1` on publish; `2` with reason on stderr on failure), fixing 0.38.0's check that looked only for file existence and could misreport if another process created the path concurrently. The message states whether the resumed session was saved, skipped (because execution ended before resuming), or failed to save.
- If Salus terminates by signal after resume was requested, **Debug Console** warns that save status cannot be confirmed (any file at the destination may belong to another process).
- The runtime accompanying current source builds (`0.2.0`, superseding prototype `0.39.0`) also records sessions that observed EOF before the recording end and then read additional input after resuming, reproducing each read boundary in the new recording. [Walkthrough Example](../../docs/usage.md#sessions-where-input-grew-after-observing-eof)
- Specifying `resumeRecordFile` without `resumeAfterEnd: true` or without `replayFile` is a configuration error. **Run Without Debugging** (**Ctrl+F5**) fails with a Salus usage error. Older Salus binaries reject the argument as a usage error, and extension 0.37.0 ignores `resumeRecordFile` and resumes without saving. [CLI Resumed Recording](../../docs/usage.md#saving-a-resumed-session-as-a-new-recording)

#### Authenticating a Per-Revision Source Store

Adding `"authenticateSources": true` alongside `keepSources` (or `resumeKeepSources`) creates a source store authenticated with your recording key in a new or empty directory; existing authenticated stores automatically keep authenticating new entries without this flag. **Replay Execution Recording** prompts for the store folder for recordings bound to an authenticated store even when no reloads occurred; hand-written replay configurations specify `sourcesFrom`. To also require authentication when replaying older recordings, add `"requireSourceAuth": true`. Source files inside an authenticated store remain stored in plaintext. [CLI Usage](../../docs/usage.md#authenticating-source-stores-with-the-recording-key)

### Pruning a Per-Revision Source Store

Available in packages built from repository source ([Building the Package from Source](#building-the-package-from-source)). In a trusted workspace, run **Salus: Prune Source Store** from the Command Palette (no Salus file needs to be open). Select the source store folder, then select all `.salrec` recordings to retain (use **Select More Recordings from Another Folder…** if recordings span multiple folders), and choose **Preview**. The extension uses the compiler settings of the workspace folder containing the store (or the active editor's / sole workspace folder if the store is outside the workspace).

To inspect and prune only authenticated stores, enable `salus.sources.requireAuthentication` in workspace settings. If any selected recording carries a store ID, that authenticated store is required regardless of the setting, and if preview verified authentication, the final prune requires it as well.

The **Salus Source Store Prune** output channel lists per-recording required source counts, missing hashes, deletion candidates (`unneeded`), and skipped items (`ignored`) without modifying the store. After reviewing the report, choose **Continue Prune…** and confirm **Delete Sources**; Salus re-verifies the store and deletes sources not needed by the selected recordings. Current Salus refuses to prune immediately (without waiting) if another session is actively recording to or pruning the same store; wait for that session to finish and re-select recordings to keep. Finish any older Salus or external tool writing to the store first. Deleted sources do not go to the Trash.

Results are logged to the same output channel. If pruning fails partway, inspect `removed`, `failed`, and any leftover temporary name under `isolated`. Requires a Salus binary supporting the `sources` command and the key of the user who created the recordings. [CLI and Report Format](../../docs/usage.md#cleaning-up-the-source-store)

## Navigating Definitions and Types

Open `examples/prototype.sal` in a trusted window and place the cursor on the `total` call in `main`. Press **F12** to go to its declaration, **Shift+F12** to find references, and hover over `mass` to see its inferred type `f64[g]`. **Outline** displays functions, structs, fields, and destructors.

The language server analyzes the live edit buffer, handling unsaved changes, shadowed names in inner blocks, contract result bindings, and task scopes. Going to definition on `mg` in struct shorthand `Dose { mg }` offers both the local variable and the struct field. Hover shows declarations and types without executing the program.

For saved Salus documents, local `import`s resolve from the same module root used by linting (the project's `entry` directory for files that are `entry` or in `checks` of a `.salproj`). The current document uses its live buffer while imported modules use their last saved disk contents. Hovers on public function results, structs, and enums show checked types, and saving an imported module updates subsequent navigation requests. If modules cannot be linked or imported declarations halt type checking, the server falls back to analyzing the current buffer alone. Untitled documents and older Salus binaries without named stdin still provide buffer-local navigation.

Pressing **F12** on directly imported public function calls, public struct/enum names in type annotations, struct literal type names, or accessible struct fields jumps to the declaration in the imported module (including through aliases like `import ward.rate as dosing;`). Cross-module Go to Definition on variant expressions or patterns like `rate::Mode::Ready` is out of scope. Re-exported items jump to the directly imported module's public name, where pressing **F12** again follows the next declaration (or jumps straight to the original declaration if that module is also directly imported). Navigation skips jumping if the target editor buffer differs from the saved copy used during checking. In `native` `salus.lsp.mode` (`salus lsp`), Find References covers both the current document and workspace imports; in `legacy` JS server mode, Outline and Find References cover declarations and uses in the current document.

Other LSP editors can run `salus lsp --stdio` directly (built-in native server; supports references, inlay hints, semantic tokens, and rename), or run the legacy JS server `node PATH/src/language-server.cjs --stdio` setting initialization option `compilerPath` to Salus or placing `salus` on `PATH`. Both servers use UTF-16 positions for open documents. [Language Server Protocol 3.17](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/)

## Formatting Salus Documents

Open a `.sal` file in a trusted window and run **Format Document** from the Command Palette (default shortcut **⇧⌥F** on macOS). Indentation respects the status bar's tabs/spaces setting. Formatting normalizes whitespace around function/struct bodies, statements, and operators while preserving comments, string interpolation, and unit annotations. If there are syntax errors, check **Problems** first. [VS Code Formatting](https://code.visualstudio.com/docs/editing/codebasics#_formatting)

To format Salus files automatically on save, add the following to `.vscode/settings.json`:

```json
{
  "[salus]": {
    "editor.defaultFormatter": "salus-lang.salus",
    "editor.formatOnSave": true
  }
}
```

Schedule reproduction configurations fingerprint exact source bytes; after saving formatting changes, re-explore and save a new schedule to debug the formatted source.

## Checking Errors While Editing

On the first `E_SYNTAX` of a function or struct missing a module declaration, trigger **Quick Fix → Add module declaration** (**Ctrl+.** on Windows/Linux, **⌘.** on macOS). When `demo` is selected in the inserted declaration, type your desired name such as `clinic.dosing`. The compiler verifies that the single declaration line makes the file syntactically valid before offering the fix. Set `salus.lint.requireMain` to `false` when checking library-only files.

1. Open `tests/prototype/cases/unit.sal` in a trusted workspace. `+` in `mass + elapsed` on line 5 is underlined; hovering or opening **View → Problems** shows `E_UNIT` explaining that mass and time cannot be added.
2. Change `+` to `/` and wait briefly—the diagnostic clears before saving. Undo to restore the example.
3. Run **Salus: Check Current File** from the Command Palette to re-check immediately (files are also checked on open and save).

Extension 0.27.0 sends unsaved document text to `check --max-errors 50`. When parsing can recover at another statement or subsequent declaration, each error appears in **Problems**. Once syntactically valid, static checks (names, types, units, ownership) run and report the first error per function or destructor body; fix errors in shared types or signatures first to continue body checking.

To see multi-error recovery, edit `main` in `examples/fibonacci.sal` to `let small = ;` and `let largest = ;`. Both lines 30 and 31 are underlined; restoring only `fib(10)` leaves the diagnostic on line 31. Restore both and run native via **… → Select Run Mode and Run** to print `fib(46) = 1836311903`.

Design examples using syntax not yet implemented in the prototype may show `E_SYNTAX`. Runtime checks such as integer overflow are verified with `salus run`.

Linting for saved files uses the file's saved path with unsaved edits as the entry source, resolving local imports like `import dose.rate;` from `dose/rate.sal` relative to that file's directory (or the project's `entry` directory for files that are `entry` or in `checks` of a `.salproj`, checking non-`entry` files without requiring `main`). Errors in imported modules appear at their line and column in that module file, and a summary with a link to the original location appears on the direct import name (or the first local import for transitive imports) in the entry file. Import locations are matched only in header declarations using the compiler's rules, ignoring matching text in comments, strings, or later declarations while handling inline comments like `import /* comment */ lib.util;`. Errors in a module imported by multiple files are shown once and cleared when the last importing file closes. If a module file has unsaved edits, disk-based diagnostics for it are hidden until saved, at which point open importing files re-check automatically; external edits apply on the next edit or **Check Current File**. Untitled documents have no path and report `E_MODULE_UNSUPPORTED` on local import lines. Test Explorer shows failures from imported modules on the test location with the originating file location in the message. The debugger debugs all files of programs with local imports ([Debugging Multi-File Programs](#debugging-multi-file-programs)), and v2 execution recordings open in the debugger showing all module files (or replay in a task terminal on older runtimes). **Explore Task Schedules** (for runtimes without multi-file debug negotiation) re-runs the selected path in a MIR task terminal with the same source/input fingerprint, labeling panic entries with the failing filename. [Module Rules and Limits](../../docs/usage.md#splitting-code-across-multiple-files-into-modules) Older custom compilers supporting only stdin checks fall back to the legacy check command.

### Tool Settings

| VS Code Setting | Behavior |
|---|---|
| `salus.run.engine` | Selects the default engine (`ast`, `mir`, `native`) for **Run Current File** and **Run Without Debugging**. |
| `salus.native.clangPath` | Specifies `clang++` for native linking. When empty, searches `SALUS_CLANGXX` then `PATH`. |
| `salus.compilerPath` | Specifies the executable for checking, running, debugging, and building (absolute path, workspace-relative path, or command name on `PATH`). |
| `salus.lint.compilerPath` | Legacy setting used as a fallback when `salus.compilerPath` is empty. |
| `salus.lint.enabled` | Defaults to `true`. Disabling stops automatic linting on edit; run and build commands remain available. |
| `salus.lint.maxErrors` | Maximum diagnostics requested per check. Defaults to `50`; set to `1` to show only the first error. |
| `salus.lint.requireMain` | Defaults to `true`. Set to `false` in library workspaces without an entry point; type, unit, and ownership checks still run on function bodies. |
| `salus.lsp.mode` | Selects language server backend (`native` runs built-in `salus lsp` stdio server; `legacy` uses the JS fallback server). |
| `salus.clinicalLint.enabled` | Runs `salus lint --json` on save and publishes clinical warning diagnostics (`W_MED_*`) with Quick Fixes. |
| `salus.safetyDecorations.enabled` | Highlights `unsafe { ... }` blocks and `#[allow(plaintext)]` attributes in the editor gutter and overview ruler. |
| `salus.codeLens.enabled` | Displays CodeLens actions above `#[test]`, `#[req]`, and `#[risk_control]` declarations. |
| `salus.trace.evidenceFiles` | Optional verification evidence JSON/report file paths forwarded to `salus trace --evidence`. |
| `salus.build.profile` | Native build profile (`debug` by default; `release` passes `--release` and strips debug recording instrumentation). |
| `salus.build.safetyClass` | Optional IEC 62304 safety class (`""`, `A`, `B`, or `C`) passed via `--safety-class`. |
| `salus.build.backend` | Optional runtime backend (`""`, `standalone`, or `kcenon`) passed via `--backend`. |
| `salus.build.verifyReproducible` | Passes `--verify-reproducible` during native builds when generating build reports. |
| `salus.build.strictReport` | Passes `--strict-report` during native builds so report verification failures fail the build. |
| `salus.build.reportFormat` | Build report output format (`""`, `json`, `markdown`, `html`, `both`, or `all`). |
| `salus.build.reportDir` | Build report output directory passed via `--report`. |

When no path is configured, the extension searches `compiler/prototype/build/salus` in the document's workspace folder, then the bundled binary, then `salus` on `PATH`. When developing the prototype, rebuild the workspace binary with `make -C compiler/prototype` from the repository root. In Restricted Mode, syntax highlighting and snippets remain available; trusting the workspace enables linting, running, and building. [VS Code Workspace Trust](https://code.visualstudio.com/docs/editing/workspaces/workspace-trust)

## Safety, Traceability, LSP, and Build Tasks

Recent releases bundle project manifest tooling, clinical static governance, native LSP semantic intelligence, and declarative task automation:

- **`.salproj` Language Support & Offline Reports**: Opening a `.salproj` manifest provides syntax highlighting, directive/path completions (`entry`, `checks`, `requirements`, `runtime_backend`, `kcenon_adapters`, `report`, `report_format`), snippets (`salproj-basic`, `salproj-full`), and clickable `Cmd+Click`/`F12` navigation. **Salus: Build Project & Report** (using `salus.build.profile`, default `debug`) and **Salus: Verify Project & Open Report** generate offline JSON/Markdown/HTML reports and open sanitized script-free HTML views via **Salus: Open Offline Report**.
- **Test IDs & Clinical Snippets**: Annotate tests with `#[test("UT-*")]` and run subsets via **Salus: Run Test by Test ID (UT-\*)**. Clinical/safety snippets in `snippets/salus.json` include `sal-req`, `sal-rc`, `sal-test-id`, `sal-unsafe`, `sal-allow-plaintext`, and `sal-safety-class`.
- **Clinical Safety Linter & Safety Views**: Saving `.sal` or `.salproj` files runs `salus lint --json` to flag `W_MED_*` warnings (with QuickFix support to add a clinical reason to `#[allow(plaintext)]`). The **Salus Safety** Activity Bar view displays the **Traceability Matrix** and **Static Safety Audit**, paired with gutter/ruler decorations on `unsafe` blocks and `#[allow(plaintext)]` attributes, CodeLens test/requirement actions, and commands to generate SBOMs (`salus sbom`), binary provenance (`salus provenance`), verify binaries (`salus verify-binary`), and seal/unseal clinical diagnostic bundles (`salus seal` / `salus unseal`).
- **Native LSP & DX Commands**: In `native` LSP mode (`salus lsp`), editors receive inferred type inlay hints, semantic token modifiers (`phi`, `unit` for unit-typed numeric annotations such as `f64[...]`/`f32[...]`/`i32[...]`/`i64[...]`, `unsafe`), and trace-ID completion inside `#[req("...")]` and `#[verifies("...")]`. Developer commands add **New Salus Project...** (`salus new`), **Run Package Manager (`salus pkg`)...**, **Preview Generated Markdown Docs** (`salus doc`), and **Check / Format Clinical Unit** (`salus units`).
- **Declarative `salus` Task Provider & Build Profiles**: Discovered `.salproj` manifests expose ready-to-run build, verify, lint, audit, and SBOM tasks in **Terminal → Run Task...**. Custom `.vscode/tasks.json` entries with `"type": "salus"` support `build`, `verify`, `test`, `trace`, `lint`, `audit`, `sbom`, `provenance`, and `verify-binary`:

```json
{
  "version": "2.0.0",
  "tasks": [
    {
      "label": "Release Audit & Report Build",
      "type": "salus",
      "command": "build",
      "target": "app.salproj",
      "profile": "release",
      "safetyClass": "C",
      "reportDir": "dist/report",
      "reportFormat": "all",
      "verifyReproducible": true,
      "strictReport": true
    }
  ]
}
```

## Building the Package from Source

From the repository root with Node.js 22+, npm, and the prototype build tools:

```sh
cd editors/vscode
npm ci
npm test
npm run package
```

The package script rebuilds the prototype on the current host and produces `salus-<platform>-<version>.vsix`. The command below runs end-to-end tests in a temporary profile covering formatting, code navigation, linting, Test Explorer, both interpreters, REPL, native build, hot reload, data breakpoints, requirement tracing in a real terminal, ID-filtered tests, persisted project launch configurations across window reloads, and encrypted recording replay at breakpoints. [Platform-Specific VSIX](https://code.visualstudio.com/api/working-with-extensions/publishing-extension#platformspecific-extensions)

```sh
npm run test:editor -- "/Applications/Visual Studio Code.app/Contents/MacOS/Code"
```
