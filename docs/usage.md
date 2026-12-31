# Salus Prototype Usage

> **Language**: **English** | [한국어](usage.ko.md)

The prototype checks and executes a `.sal` source file or the entry file specified by a `.salproj` project file. Building requires a C++20 compiler (`clang++` or `g++`) and GNU Make 3.81 or later. Run the commands below from the repository root containing `README.md` and `compiler/`. [Build configuration](../compiler/prototype/Makefile)

This document details commands, options, and verification procedures by task. If you are learning the language for the first time or want a concise overview, start with the [User Guide](guide/README.md) or [Examples Index](../examples/README.md).

### Quick Navigation

- **Verification & Quality**: [Verify Everything at Once](#verify-everything-at-once) · [Local Checks Before Pushing](#local-checks-before-pushing) · [Hazard Controls](#verifying-a-single-hazard-control) · [Coverage](#measuring-toolchain-source-coverage) · [Mutation Testing](#running-mutation-testing-on-toolchain-sources) · [Quality Metrics](#collecting-toolchain-quality-metrics)
- **Core CLI Workflows**: [Building & Running Examples](#building-and-running-examples) · [Unit Tests](#running-salus-unit-tests) · [Traceability](#checking-requirements-and-test-traceability) · [Git Change Impact](#analyzing-change-impact-between-commits) · [Formatting](#formatting-source-files) · [REPL](#testing-functions-in-the-interactive-interpreter-repl)
- **Debugging, Concurrency & Replay**: [MIR Breakpoint Debugger](#inspecting-mir-execution-at-breakpoints) · [CPU Job Priorities](#checking-cpu-job-priorities-and-results) · [Schedule Exploration](#exploring-task-schedules-and-reproducing-failures) · [Hot Reload](#hot-reloading-function-bodies-while-debugging) · [Execution Recording & Replay](#recording-execution-and-reopening-at-breakpoints)

## Verify Everything at Once

Running the command below with Python 3.9 or later builds the prototype and displays the actual output and diagnostics for each verification case. On your first verification run, try predicting the numeric results yourself and read what fixes are needed for the three medical diagnostics. [Verification script](../tools/verify.py)

```sh
python3 tools/verify.py
```

| Behavior to verify | Expected result |
|---|---|
| Fibonacci recursion | Selects the base case with `match` and returns two consecutive terms in a struct. AST execution outputs `fib(10) = 55`, `fib(46) = 1836311903`. |
| Integer context | Integer division, decimal float division, and addition whose right-hand operand is `i32` print `-3`, `-3.5`, and `13` in order. |
| Boolean branching | Passes 1 and 0 to the same function. Outputs a `then` line followed by `return=1`, and an `else` line followed by `return=-1`, respectively. |
| Logical operators | Skips division when the group count is 0. Passing 0, 3, and 6 in order prints `false`, `true`, and `false`, one per line. |
| Pattern branching | The queue example prints `empty`, `paused`, `ready`. In a copy with the last pattern removed, `check` and `run` report the missing value `5` at line 4, column 5. |
| Enums | Prints four results across the three variants of `Job`. In a copy with the last `Held` arm removed, reports the missing variant `Job::Held` at line 10, column 5. |
| Pattern binding | Destructures two variants holding the same fields and returns early in the waiting state. Removing `return` in a copy produces `E_MATCH` at line 10, column 68. |
| Function contracts | A `pre` violation stops before the body prints, and a `post` violation stops after `body` prints, both at line 4, column 5. |
| Array reads | Indices 0 and 1 of a length-2 array return `5 mg` and `9 mg`, respectively. The out-of-bounds example stops at line 5, column 11 after printing `before`. |
| Guard release | Both normal exit and assertion failure record audit entries in inner-guard then outer-guard order after printing `body`. The assertion failure example then terminates with an error at line 13, column 9. |
| Channel receive | The same example prints `7` once under both schedules. The parent's first receive completes immediately under sender-first and blocks under receiver-first. |
| CPU job priority | Submitting `Low` then `High` starts `High` first under the default schedule. Results arrive in submission order (10, 100), and adding 5 received from the channel yields 115. |
| Scope timeout | At tick 3, the child's guard records `audit:drop-child`, and then the parent prints `timeout`. These two lines are the only observable effects before the virtual clock reaches tick 5. |
| Atomic store and load | The cell shared by two tasks starts at 0. Running the store first makes `main` return 1; running the load first makes it return 0. In both runs, stdout and the audit log are empty. |
| Static rejection and runtime errors | Assigning `2147483648` to `i32` produces `E_TYPE` in both `check` and `run`. Division by zero and addition overflow pass `check` and stop in `run`. Capturing output and diagnostics on a single stream confirms the order right before panic. |
| Units, coordinate spaces, patient identifiers | Confirms the error locations and `E_UNIT`, `E_SPACE`, `E_PHI` in the originals. Applying the documented fixes to temporary copies outputs `250 mg/s`, `0 mm`, and `accepted`, respectively. |

Full regression verification requires a C++ compiler supporting ASan and UBSan, `clang++`, Git, Cargo, and `rustc` in `PATH`, and Node.js 22 or later. Cargo may download dependencies from the lockfile on the first build. Following the basic verification, `--full` runs `clang++` warning checks on the toolchain C++ sources (`lint`); CLI, CLI contract, diagnostic catalog, example, frontend (golden output and C++ unit), and documentation tests (including actual execution of guide and design-doc examples); M1 (unit oracle, HL7/FHIR/DICOM corpora and dictionaries, HU oracle, seed list), M2, and G2 tests; claim ledger tests and their mutation harness; hazard control acceptance scenarios; G1 rehearsal export boundary; test suite registry checks; CLI, diagnostic catalog, frontend unit, and dual-engine tests on the sanitizer-built Salus compiler; the Rust comparison edition; automated pilot rehearsal; the debugger adapter using real MIR; the VS Code lint and test explorer runners; extension module unit tests; and self-tests for the verification script. In M1, 398 unit conversion and static rejection cases in the prototype are checked against the oracle across MIR and native paths. The `m2-live` and `m2-salus` stages of M2 send single-admission, retransmission, and rejection scenarios to local Rust and all three Salus executors, comparing actual ACKs and persisted results. `m2-network` reproduces storage delays, dropped connections, lost responses, and retransmissions using local TCP connections and a test HTTP server. `m2-restart` forcefully terminates the receiver and restarts it with the same SQLite journal to verify ACK, Patient, and audit state. In G2, 16 cases are run on both the normal build and the native sanitizer build, and a separate lifetime test checks allocation counts after normal return and panic. Every `test_*.py` under `tests/` and `review/` must belong to one of these stages or be listed with a reason in `UNSTAGED_SUITES` in `tools/verify.py`, which the `suite-registry` stage verifies. This check only inspects `test_*.py` files under `tests/` and `review/`; `.sh`, `.cpp`, and `.sal` tests and `.cjs` tests under `editors/vscode/test/` are not covered. Run `tests/dicom/test_dcmtk.sh` separately. The DICOM peer tests (`tests/dicom/test_{echo,store,query_retrieve}.py`) are staged in `--full` and report as unavailable unless `pynetdicom` and `pydicom` are installed from `tests/dicom/requirements.txt`; the unstaged list contains two model tests in review records under `review/`. [Standalone A01 reproduction and observation file capture](prereg/m2-a01-equivalence.md#execution-comparison-between-rust-and-salus) · [Verifying against a HAPI FHIR server](prereg/m2-a01-equivalence.md#reproducing-with-tcp-and-fhir-r4) · [Restart verification commands](prereg/m2-a01-equivalence.md#receiver-restart-and-replay)

`--full` runs each of the eight VS Code `*.test.cjs` files once, including grammar, launch configuration and navigation tests. Run the npm command below from the repository root on first use and after lockfile changes. The verifier checks the test dependencies before building when the editor suites are selected.

```sh
npm --prefix editors/vscode ci --ignore-scripts
python3 tools/verify.py --full
python3 tools/verify.py --json > /tmp/salus-verify.json
```

`--json` can be combined with `--full`. Exit code 0 means the requested automated verification passed, 1 means an expectation mismatch or regression command failure, and 2 means a verification environment error detected by the runner (arguments, tools, build, input, etc.).

By default, `--full` stops with exit code 2 at the first missing tool. When the editor suites are selected, it checks Node.js and the installed test dependencies before building. Declaring Node.js absent skips this check. When Node.js is installed, missing npm dependencies must be installed. When you need to run the remaining stages to completion without installing that tool (for routine checks or a partial quality baseline), declare the tool as missing with `--allow-missing-tool tool=reason`. The declarable tools and the stages that require them are listed below (`STAGE_TOOLS` in `tools/verify.py`).

| Tool | Required stages |
|---|---|
| `cargo` | `rust`, `comparison`, `pilot` |
| `rustc` | `rust`, `m2-live`, `m2-salus`, `m2-network`, `m2-restart`, `comparison`, `pilot` |
| `node` | `editor-lint`, `debug-adapter`, `test-explorer`, `editor-modules` |
| `clang++` (`SALUS_CLANGXX`) | Compiler lint and header checks, suites that build native programs, both sanitizer builds and their consumers. See `CLANG_STAGES`, `REGRESSION_SUITES` and the combined requirements in `STAGE_TOOLS` in `tools/verify.py` for the exact list. |

```sh
python3 -IB tools/verify.py --full --json \
  --allow-missing-tool "cargo=Rust toolchain is not installed on this machine" \
  --allow-missing-tool "rustc=Rust toolchain is not installed on this machine" > /tmp/salus-verify.json
```

- The runner records a declared missing tool and its reason as `unavailable`, then continues. A dependent stage also records its missing prerequisite. `native-runtime` prepares the sanitized archive beside the regular compiler for `native-lifecycle-asan` and `array-assign-and-float-range`. `sanitizer-build` builds the instrumented compiler and its runtime in a separate directory for four `sanitizer-*` suites. The Python regressions and qualification kit use the selected compiler even if the caller sets `SALUS_BIN`.
- Declare each **missing** tool required by a stage. For example, `m2-network` needs `rustc` and `clang++`. When only `rustc` is missing, declare only `rustc`. An undeclared missing tool stops the run.
- If a successful Python suite reports as many or more skips than tests, the summary cannot confirm an executed test. The runner records the stage as `unavailable` with its counts. A smaller number of skips remains visible on the passing stage (`부분 건너뜀` <!-- doccheck-allow: hangul --> summary line and top-level `partial_skip_stages` in JSON).
- If the reason is empty, the tool is not required by any stage, the same tool is declared twice, the tool is actually present on this machine, or the flag is used without a stage-running mode (`--full`, `--fast`, `--changed`, `--ci-profile`), the script builds and runs nothing and exits with a `missing-tools` error in `stages` (exit code 2). This prevents using the option to skip stages in an environment where the tool is installed.
- Under `--full`, `--fast`, or `--changed`, if all executed stages pass and some stages are unavailable, the exit code is 0, `status` is `incomplete` (or `selective` when stages were also skipped by `--fast`/`--changed`), top-level `unavailable_stages` records them, and console output ends with `부분 실행 · 빠진 단계 N개(…)`. <!-- doccheck-allow: hangul --> Under an explicit `--ci-profile` (`safety-pr`, `safety-pr-sanitizers`, `track-m-reference`, `dicom-interop`, `kcenon-live`), any `unavailable` stage fails closed (`status: "failed"`, exit code 1, `CI 프로필 실패`). <!-- doccheck-allow: hangul --> Externally dependent suites (`pynetdicom` interop and live `kcenon` static-link parity) live in `dicom-interop` and `kcenon-live` so `safety-pr` runs on PR runners without dependency-missing `unavailable` stages.
- Runs with unavailable stages are only for routine checks and partial quality baselines. Gate evaluations and stage-exit checklist `--full` passes must have no unavailable stages (`status` must be `passed`). [Defect and change handling](08-roadmap.md#handling-defects-and-changes)

In the report, `cases` contains per-case exit codes and outputs, and `stages` contains executed stages, test counts, or failure reasons. `git_head` is the checkout's base commit, or `null` if Git metadata is unavailable.

`recorded_technical_review` shows the target commit (`reviewed_commit`), date, and record path of the tests already approved by a senior reviewer. If that record cannot be read, the value is `null`. The 2026-11-18 approval applies to the results of `3ed62fa`. A new run's `status` is determined by that run's test results, while human judgment on diagnostic comprehensibility and pilot comparison conditions is marked `human_review: pending`. [Technical verification approval record](prereg/prototype-diagnostics-pilot.md#2026-11-18-prototype-technical-verification-approval)

## Local Checks Before Pushing

Local verification is split into three tiers by cost: cheap checks on every edit, change-scoped checks at commit time, and full verification right before opening a pull request.

```sh
python3 -IB tools/verify.py --fast                  # Per edit: build, verification cases, lint, and fast checks
python3 -IB tools/verify.py --changed               # At commit time: stages covering changed paths only
python3 -IB tools/verify.py --changed --base main   # Override diff base (default: origin/develop, else develop)
python3 -IB tools/verify.py --full                  # Before pull request: all verification stages
```

- `--fast` runs the basic verification (build and verification cases) followed only by the `90` stages (out of `152` full stages) in `FAST_STAGES` in `tools/verify.py`. Currently these are `lint` (`clang++` warning checks on toolchain C++), frontend golden output and C++ unit tests, diagnostic catalog, CLI contract, doccheck and its tests, design syntax, test suite registry check, M1 corpora and dictionaries, M2 comparison, G2 audit and prototype observation, G1 rehearsal export boundary, and four tool tests (`coverage-tool`, `mutate-tool`, `acceptance-tool`, `quality-tool`). Full CLI (`cli`), examples, guide and design-doc example execution, unit oracle, dual-engine parity, claims and acceptance scenarios, sanitizer stages, Rust comparison, M2 live runs, pilot, editor tests, and verification script self-tests are skipped; skipped stage names appear in the `건너뜀 N개 · …` <!-- doccheck-allow: hangul --> output line and in `skipped_stages` in JSON.
- `--changed` selects stages using the union of paths changed in `base...HEAD`, uncommitted changes, and untracked new files. Renamed files are checked under both their old and new paths. Each stage's input paths are listed in `STAGE_INPUTS` in `tools/verify.py`, and only stages matching at least one changed path run. For example, if only Markdown files under `docs/` change, stages that scan repository documentation (`doccheck`, `doc-tests`, `guide-examples`, `compiler-examples`) run while toolchain-only stages (`cli`, sanitizer stages, etc.) are skipped. Because `examples` checks that phrases quoted in `docs/usage.md` match verbatim along with their line and byte counts, it also runs whenever `docs/usage.md` or `README.md` changes.
- When in doubt, selection errs on the side of running more. Nothing is skipped if `tools/verify.py` (which holds the stage definitions and mapping table), `compiler/prototype/Makefile`, the Rust comparison crate's `Cargo.toml`/`Cargo.lock`, or the VS Code extension's `package.json`/`package-lock.json` changed, or if any changed path is not matched by a content-reading stage in the mapping table. Paths that only match broad entries (`Broad`)—such as `tests/` and `review/` in `suite-registry`, which only scans test file names—also trigger a full run; those entries run their stage but do not count as knowing the path. For instance, a new helper under `tests/`, a new directory under `review/`, or a new non-`.sal`/`.md`/`.salproj` file under `examples/` triggers a full run. The reason appears in the `전체 실행 · …` <!-- doccheck-allow: hangul --> output line and in `selection.full_reason` in JSON. Stages whose input paths have not been fully audited (`coverage-tool`, `mutate-tool`, `quality-tool`) always run. `verify-tests` includes a check that the mapping table covers all test file paths, so changes under `tests/`, `review/`, `editors/vscode/`, or `tools/` also run `verify-tests`. If no paths changed, only always-run stages execute, and `경고 · … 바뀐 경로가 없다` <!-- doccheck-allow: hangul --> (human output) and `selection.warning` (JSON) make a misconfigured base branch obvious. The top-level `.vscode/` directory is listed in `.gitignore` so editor config files are not treated as untracked new files.
- Stages skipped by `--fast` or `--changed` are recorded with status `skipped` ("skipped") and a reason, and are not counted as passed. If all executed stages pass, the exit code is 0, `status` is `selective` rather than `passed`, and near the end of human-readable output appears `선택 실행 · 건너뛴 단계 N개`. <!-- doccheck-allow: hangul --> If unavailable stages (`--allow-missing-tool`) are also present, `status` remains `selective` and unavailable stages are recorded separately in `unavailable_stages`. If `--changed` ran all stages under the fallback rules above, no stages are skipped, so `status` is `passed` or `incomplete` just like `--full`, while `mode` is `changed`. `tools/quality.py` uses only results with `mode` set to `full` for stage metrics.
- Stopping on the first failure, handling missing tools (`--allow-missing-tool` also works with `--fast` and `--changed`), and exit codes match `--full`. `--fast`, `--changed`, and `--full` are mutually exclusive, and `--hazard` can only be combined with `--full`. Stages are not run in parallel because some tests enforce execution time limits that are sensitive to system load.
- Each executed stage in JSON includes `seconds` (elapsed time in seconds), and top-level JSON includes `seconds` (total) and `cases_seconds` (verification cases). Unexecuted stages (unavailable or skipped) omit `seconds`. Because these are wall-clock times, they vary with other load on the same machine. Per-stage measurements are in [Toolchain quality metrics](prereg/toolchain-quality.md#per-stage-duration-and-stage-selection).
- The final check right before opening a pull request is `--full`. Passing `--fast` or `--changed` does not substitute for it. Additionally, run `python3 -B tools/doccheck/check.py --syntax`, and if you modified documentation or verification tools, also run `python3 -IB -m unittest discover -s tests/doc -p 'test_*.py'` and `python3 -IB tests/verify/test_verify.py`.

The `lint` stage runs `python3 -B tools/lint.py`. It checks each `compiler/prototype/**/*.cpp` file recursively (`rglob("*.cpp")`) with `clang++ -fsyntax-only`, adding warnings that currently produce zero hits in the source on top of the Makefile's `-Wall -Wextra -Wpedantic` and promoting them to errors (`ENABLED`). Warnings currently emitted by the source are withheld without modifying the source (`WITHHELD`). `python3 -B tools/lint.py --withheld` counts locations per withheld warning. The compiler is `SALUS_CLANGXX` if set, otherwise `clang++`; exit codes are 0 for no warnings, 1 if any enabled warning fires, and 2 for missing compiler or compilation failure. A file with a compilation error counts as 2 even if an enabled warning also fires. If any base warning (`-Wall -Wextra -Wpedantic`) is missing or none of the enabled warnings are recognized by the compiler, it exits with code 2 rather than passing unchecked; otherwise unknown warning flags print `이 컴파일러가 지원하지 않는 경고 N개(검사하지 않음): …` <!-- doccheck-allow: hangul --> and are recorded in `unsupported_warnings`. `tools/lint.py` also runs in Linux CI (`prototype-lint.yml` and `prototype-regression.yml`), alongside `tests/verify/test_verify.py` in `prototype-units`. `clang-tidy` and `cppcheck` were not included because neither tool is installed on this machine (untested check configurations are not added).

## Verifying a Single Hazard Control

Choose the ID of a hazard from the P0 table and run from the repository root. If no ID is specified, the default verification runs all cases and groups results by hazard. [Hazard analysis table and verification IDs](../spec/p0-hazards.md)

```sh
python3 -IB tools/verify.py --hazard HZ-P0-06
python3 -IB tools/verify.py --hazard HZ-P0-08 --json
```

HZ-P0-06 has three cases. When the assertion in the worker function of `panic-cleanup` fails, the `combined` output contains `begin`, `audit:worker`, `audit:caller`, and `E_RUNTIME` at line 10, column 5 in that order. If `after` appears or the release order changes, this control's result becomes `failed`. [Source triggering the panic](../tests/run/p0-panic-cleanup.sal)

In the JSON for HZ-P0-08, `hazard_syntax.passed` is 1 and `cases` contains `nan-min-max`. When all six assertions confirming NaN propagation from either operand and finite-value selection succeed, `status` is `passed`. [NaN execution test inputs and expected values](../tests/run/p0-nan-min-max.sal)

In the full JSON, `hazards` lists each control's supporting claims, test files, executed case IDs, and results. Even if all linked cases pass, if any test file without a directly executed case remains, it is marked `partial` and those paths are placed in `planned_fixtures`. If cases cannot run due to a build failure, the status is `not_run`; if a verification environment problem occurs during execution, it is `error`. Unregistered IDs, broken links, and syntax errors in test sources are reported with exit code 2 under `hazard-links` in `stages`. `--full --hazard ID` runs all cases and regression stages and displays the results for the selected control. Human review status is recorded separately in `human_review`.

## Measuring Toolchain Source Coverage

This is a quality activity for toolchain developers (separate from testing Salus programs). It requires `llvm-profdata` and `llvm-cov` matching the clang version, searched in `PATH`, `xcrun -f`, and macOS Command Line Tools paths in that order; if not found, it exits with code 2 and instructions. You can also supply paths via `LLVM_PROFDATA` and `LLVM_COV`. [Measurement definitions and baseline](prereg/toolchain-quality.md#coverage-measurement)

```sh
python3 -B tools/coverage.py --list-suites
python3 -B tools/coverage.py --json /tmp/coverage.json
python3 -B tools/coverage.py --with-cli --exclude-test "cli:Class.method=reason"
```

It creates an instrumented build in `compiler/prototype/build-coverage`, runs the 9 default suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `declarative-sal-runner`, `examples`, `claims`, `g2-engines`, `g2-parity`), and prints per-suite totals and a per-file line/branch table (about 5 minutes). `--with-cli` adds `tests/prototype/test_cli.py`, taking about 7 additional minutes. If any suite fails, it prints the failing test instead of numbers and exits with code 1. Tests that cannot run due to environment constraints are excluded one by one with `--exclude-test` and a reason, and excluded tests are recorded in the report. Files outside the measurement scope (such as native-runtime-only sources) are listed separately below the table with reasons. If the working directory contains non-repository entries (such as `.gitignore`d directories), their count and names are also shown below the table, because directory-scanning tests can vary with those entries. `--compare prev.json` checks whether numbers match a previous report and exits with code 1 if they differ. This is not a stage of `tools/verify.py`, so `--full` does not run it.

## Running Mutation Testing on Toolchain Sources

Introduces small mutations (such as swapping comparison operators or deleting expression statements) one at a time into toolchain sources and checks whether the test suite registered for that file catches them. Files in the working tree are not modified; mutation, building, and testing happen in a temporary workspace copy. [Operators, scoring, and judgment suites](prereg/toolchain-quality.md#mutation-testing)

```sh
python3 -B tools/mutate.py --file ownership.cpp --list
python3 -B tools/mutate.py --file ownership.cpp --workers 4
python3 -B tools/mutate.py --file ownership.cpp --summary
```

The files with registered judgment suites (`8` total) are `spatial.cpp`, `i32.cpp`, `units.cpp`, `ownership.cpp`, `cli_pkg.cpp`, `engine_checker_calls.cpp`, `mir_lower.cpp`, and `mir_llvm.cpp`. Results are saved per mutant in `review/mutation/<file>.json`, and re-running skips already-judged mutants. `--only ID` runs a single mutant, `--limit N` caps the current run, and `--rerun survived` re-evaluates only surviving mutants after adding tests. Tests that cannot run due to environment constraints are excluded with `--exclude-test suite:Class.method=reason` (same format as the coverage tool), and the reason is saved in the result file; specifying a test name not in the suite stops with exit code 2. `--suites cli --results other.json` is a diagnostic mode that judges with the full specified suite instead of the registered judgment suite, saving only the evaluated mutants as a sample in the result file. Records of killed mutants include the failing test ID. A full run with 4 workers took about 35 minutes per file. Surviving mutants judged equivalent are recorded with reasons in `review/mutation/equivalent.json`. Exit codes are 0 on completion (even if mutants survive), 1 if the judgment suite fails on the unmutated source, 2 for tool/environment issues, 130 on interrupt (SIGINT), and 143 on termination request (SIGTERM). Even on SIGINT or SIGTERM, mutations in the workspace copy are reverted. This is not a stage of `tools/verify.py`.

Because a mutated toolchain is an intentionally broken program, it may crash with SIGSEGV or SIGABRT during testing. On macOS, each crash writes a `.ips` crash report to `~/Library/Logs/DiagnosticReports` and, depending on settings, may pop up a dialog. Mutant judgment depends only on test results and is unaffected by these reports. Although clearing child-process exception ports to suppress reports is a known technique, this tool does not use it and lets reports be generated normally. Disabling the dialog is a per-machine setting left to the user: run `defaults write com.apple.CrashReporter DialogType none` to disable it and `defaults write com.apple.CrashReporter DialogType crashreport` to restore it. This setting only changes the dialog; `.ips` files continue to be written.

## Running Hazard Control Acceptance Scenarios

Splits control statements from the [P0 hazard analysis](../spec/p0-hazards.md) into clauses and runs scenarios in `tests/acceptance/*.feature` across all three executors to verify how the toolchain rejects or handles each clause. This is a toolchain-side test, separate from testing Salus programs. Native execution requires `clang++`. [Supported syntax and step definitions](prereg/toolchain-quality.md#acceptance-scenarios)

```sh
python3 -B tools/acceptance.py
python3 -B tools/acceptance.py --tags "@HZ-P0-07"
python3 -B tools/acceptance.py --list
```

Output shows pass/fail/undefined per scenario, actual per-executor values for failed steps, and clause status per control. Clauses without execution evidence are listed as "no evidence" with a reason, and controls with zero scenarios are listed separately. Any sentence that matches no step definition counts as a failure. Tags may only use `@HZ-P0-NN` IDs present in the hazard table; unknown IDs or claim IDs (`@CL-`) are rejected with exit code 2. `--steps` lists step definitions, `--json file` writes a JSON report, and `--salus path` runs against a different build. Exit codes are 0 on pass, 1 on failure, and 2 on input/environment issues or 0 executed scenarios. The `acceptance` stage of `python3 tools/verify.py --full` runs the same scenarios.

## Collecting Toolchain Quality Metrics

Gathers results of toolchain testing activities (per-suite failures, coverage, mutation score, open anomalies, claim status, doc examples, acceptance scenarios, etc.) into a single table. It does not re-run coverage, mutation, or full regression; instead, it reads result files in `review/quality/` and `review/mutation/` along with a supplied `verify.py` result. [Metric definitions and sources](prereg/toolchain-quality.md#metric-definitions-and-collection-commands)

```sh
python3 -B tools/quality.py
python3 -IB tools/verify.py --full --json > /tmp/verify.json
python3 -B tools/quality.py --verify-json /tmp/verify.json --json /tmp/quality.json
python3 -IB tools/quality.py --gate --verify-json /tmp/verify.json
python3 -B tools/quality.py --compare review/quality/quality-<prev-commit>.json
python3 -B tools/quality.py --verify-json /tmp/verify.json --save-baseline
```

`--gate` checks the test registry, documentation integrity, guide examples and executed acceptance scenarios against a current build. Run `make -C compiler/prototype` first. If you also supply `--verify-json` or `--run-verify`, the gate requires a complete, passing full run for HEAD. A gate failure returns 1 and still writes the requested reports. Invalid input or output paths return 2. Use distinct files for inputs, JSON and Markdown. See the [gate scope](prereg/toolchain-quality.md#quality-gate).

The status column in the table shows "measured" when the source commit is HEAD, "stale" for older result files, and "not measured" when no source exists. If the table format of the anomaly list or claim ledger is malformed, it exits with code 2 rather than counting partially. `--run-verify` runs full regression right now and uses its result (slow), while `--no-commands` skips even the doc-example check, acceptance scenarios, and suite-registry check. `--compare prev.json` displays increases, decreases, and status transitions without issuing a pass/fail verdict. If there are uncommitted changes, they are noted in `dirty` and the table header. `--save-baseline` saves a baseline to `review/quality/quality-<commit>.json` and `.md`, and only accepts it when the working tree is clean, the HEAD verify result has no failures or errors, and its stage list matches `tools/verify.py`'s stage definitions (runs that failed due to environment limits do not count as baselines). If `verify` was run with `--allow-missing-tool` and has unavailable stages, it is accepted as a "partial baseline" provided every unavailable stage has a reason, recorded in `부분 측정: 빠진 단계 N개(…)` <!-- doccheck-allow: hangul --> in the table header and in `partial` and `unavailable_stages` in JSON. Metrics derived from unavailable stages (executor parity, sanitizers, etc.) are marked not measured. `--compare` notes when the two results have different sets of unavailable stages. Baseline round 1 is the partial baseline at `8a85a6e` (`review/quality/quality-8a85a6e.md`). This is not a stage of `tools/verify.py`.

## Building and Running Examples

The **Salus** extension for VS Code bundles the interpreter and compiler in its platform-specific VSIX. Opening `examples/prototype.sal` in a trusted window and clicking **▶ Run Current File** in the top-right prints `1 g`, `0 mm`, `accepted` in the terminal. Use **… → Run with Selected Engine** to pick the AST interpreter, MIR interpreter, or native compiler for the current run. **Native Build** writes the executable to `.salus-build/` next to the source. Errors before saving appear in the **Problems** panel. [Extension installation and executor settings](../editors/vscode/README.md)

In the editor, **Ctrl+F5** starts the program using the AST interpreter, MIR interpreter, or native executable according to `salus.run.engine` in settings. When running the same example repeatedly, pick the engine via **… → Add to Project Launch Configuration**. Selecting that configuration in **Run and Debug** launches the same example even while editing another file. Team-shared entry files and execution modes are saved in `.vscode/launch.json`. [Project launch configuration example](../editors/vscode/README.md#specifying-a-project-entry-file-and-run-mode)

To run the same example from the terminal, build the prototype from the repository root:

```sh
make -C compiler/prototype
compiler/prototype/build/salus --help
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
```

`check` statically checks the entire file. On success, it exits with code 0 and no output. When passing source via standard input (as editors do), use `salus check --stdin NAME`, where `NAME` is the filename shown in diagnostics. If `NAME` includes a directory (such as `dir/app.sal` or an absolute path), stdin is treated as the entry source and local imports are resolved from that directory ([Modules](#splitting-code-across-multiple-files-into-modules)). `run` performs the same checks and then executes `main`. The output of the example above is:

```text
1 g
0 mm
accepted
```

The first line adds 250 mg and 750 mg and converts the sum to grams. The second line transforms an RAS point into the LPS coordinate system and measures the distance between two points at the same location. The last line is a log message containing no protected identifier. [Example source](../examples/prototype.sal)

### Sharing Programs and Verification Materials with `.salproj`

A single file is executed with `salus run hello.sal`. To share the same entry point and verification scope across a team, CI, and VS Code, create a `.salproj` file with any name. Below is an executable example from the repository. [Batch size project](../examples/traceability.salproj) · [Implementation and tests](../examples/traceability.sal)

```salproj
entry "traceability.sal"; // Locates the entry source relative to the project file directory.
requirements "traceability.requirements.txt"; // Cross-checks list IDs against source implementations and tests.
// Omitting `checks` inspects the entry source above for `trace` and `test`.
```

| Directive | Meaning |
|---|---|
| `entry` | The `.sal` file to execute. Required. |
| `checks` | The `.sal` file or directory to inspect for tests and requirement traceability. Defaults to `entry` if omitted. For example, `checks ".";` checks sources under the project directory. |
| `requirements` | A list of requirement IDs, one per line. Risk control IDs and linked hazards are read from `#[risk_control]` attributes in source. |
| `runtime_backend` | Optional native runtime backend: `"standalone"` or `"kcenon"`. |
| `kcenon_adapters` | Optional `kcenon` adapter subset (e.g., `"pool,observability,network,pacs"`) when using `runtime_backend "kcenon";`. |
| `report` | Output directory for build/verify report artifacts (`build-report.{json,md,html}`). |
| `report_format` | Report output format (`"json"`, `"markdown"`, `"html"`, `"both"`, or `"all"`). |

Relative paths are resolved against the directory containing the `.salproj` file. Directives may appear once each in any order; paths containing spaces or non-ASCII characters are enclosed in double quotes. `salus project` outputs the resolved paths as JSON. Run the following commands from the repository root:

```sh
compiler/prototype/build/salus project examples/traceability.salproj
compiler/prototype/build/salus run --engine mir examples/traceability.salproj
compiler/prototype/build/salus verify examples/traceability.salproj
```

The execution output is `true`. `verify` statically checks the entry point, verifies implementation-to-test linkage if `requirements` is specified, and then compares test results across AST, MIR, and native executors. Verification requires at least one `#[test]` and returns the exit code of the failing stage. The example reports `2 IDs, 0 issues` and `2 passed, 0 failed, 0 errors`. Native comparison requires `clang++`. The same project file can also be passed to `check`, `build -o path`, `test`, and `trace`. Each source under `checks` runs as an independent program, while all local imports resolve from `entry`'s directory. [Splitting code across multiple files into modules](#splitting-code-across-multiple-files-into-modules)

Choose the command based on what you want to check in the same project:

| What to check | Arguments after `salus` | Success result |
|---|---|---|
| Whether the declaration syntax itself is valid | `project --check examples/traceability.salproj` | Exit 0 with no output. Target files are opened during subsequent source checks or runs. |
| Whether the entry source passes type checking | `check examples/traceability.salproj` | Exit 0 with no output |
| Target tests and locations | `test --list --json examples/traceability.salproj` | Two functions in `cases` of the JSON output |
| Implementation and verification functions per ID | `trace --json examples/traceability.salproj` | Requirements and risk controls in `rows`, empty `errors` |

Unknown or duplicate directives are reported as `E_PROJECT`. If `run` or `verify` produces `E_PROJECT_IO`, check the project file path. `E_TRACE_IMPLEMENTATION` is emitted when a requirement ID lacks an implementation, and `E_TEST_NONE` when the selected scope has no tests. Repository-wide regression results are generated with `python3 -IB tools/verify.py --full --json`. [Diagnostics and exit codes](../spec/diagnostics.md#project-file-and-verification-diagnostics)

### Splitting Code Across Multiple Files into Modules

When an entry source writes `import dose.rate;`, the prototype reads `dose/rate.sal` from the entry source's directory (the module root). That file must declare `module dose.rate;` and may in turn import other modules from the same root. The repository example consists of one entry source and five modules under `dose/`. `round` (imported by both `rate` and `limit`) and `order` (imported by both the entry source and `limit`) are read only once. [Entry source](../examples/modules/app.sal) · [Project file](../examples/modules/infusion.salproj)

```text
examples/modules/
├── infusion.salproj         entry "app.sal"; checks "."; requirements …
├── app.sal                  module app;        import dose.rate; import dose.limit; import dose.order; import dose.pump;
└── dose/
    ├── rate.sal             module dose.rate;  import dose.round;
    ├── limit.sal            module dose.limit; import dose.round; import dose.rate; import dose.order;
    ├── order.sal            module dose.order; (public structs Order, Label; public enum Verdict)
    ├── pump.sal             module dose.pump;  import dose.rate; (task scope, CPU jobs, channels, deadlines, atomics)
    └── round.sal            module dose.round;
```

```sh
compiler/prototype/build/salus run examples/modules/app.sal
compiler/prototype/build/salus run --engine mir examples/modules/app.sal
compiler/prototype/build/salus build -o /tmp/infusion examples/modules/infusion.salproj && /tmp/infusion
compiler/prototype/build/salus verify examples/modules/infusion.salproj
```

All three execution modes print the same thirteen lines, and stderr receives `audit:sensor 1 stopped` and `audit:sensor 4 stopped` once each when the two sensors in `dose.pump` finish. `verify` matches the implementations split across modules with the tests in the entry source under the same requirement IDs and reports `5 IDs, 0 issues` and `6 passed, 0 failed, 0 errors`.

```text
250 mL over 120 min
125 mL/h
within the pump limit
25
accepted at 125 mL/h
1000 mL/h exceeds 500 mL/h
nothing to infuse
17
true
segments 125, 1000 mL/h
pressure 40, 90 at tick 4
high pressure 1
true
```

Because the example imports whole modules, functions are called with the last segment of the import name as a qualifier, such as `rate::ml_per_hour(...)`. Functions are module-private by default; only `export fn` can be called from other modules. Unqualified calls in this example resolve to each file's own `describe`. Selective name imports are covered below. The entry point is `main` in the entry source; `main` and `#[test]` in imported modules do not take that role. Imports starting with `std` or `med` are built-in library namespaces and are not looked up on disk.

Two local modules with the same last segment are distinguished with aliases such as `import clinic.rate as clinic_rate;` and `import lab.rate as lab_rate;`. Within that file you use `clinic_rate::` and `lab_rate::`, while the file paths (`clinic/rate.sal`, `lab/rate.sal`) and each file's `module` declaration remain unchanged. An aliased import does not also add the original last segment as a qualifier. An alias cannot collide with another import, built-in namespace, or local struct/enum name in the same file. Importing one module under multiple aliases still refers to the same declarations and types. If you rename an alias, restart the debugger session.

`export struct` and `export enum` from other modules use the same qualifier. In the example, `app.sal` constructs an order with `order::Order { volume_ml: 500, minutes: 30 }`, passes it to `limit::judge`, and matches the returned `order::Verdict` with patterns like `order::Verdict::TooFast { rate, maximum }`. Even when two files each import `dose.order`, `order::Verdict` is the single declaration from `dose/order.sal`. Conversely, declarations in different modules are distinct types even if their names and fields match, and mixing them emits `E_TYPE` identifying both defining modules and lines. Types with private fields like `order::Label` are constructed by that module's `order::label(17)`; `app.sal` reads only the public field `order_id` and passes the value to `order::genuine`. Reading a private field, populating it in a struct literal, or using a public function, field, or variant payload that exposes a private type from another module emits `E_MODULE_PRIVATE` at that location. Values received through another module can be handled without importing the type's module, but writing the type name, literal, or variant directly requires importing that module directly. [Syntax rules](02-syntax.md#212-modules-packages-and-visibility)

Diagnostics point to the file, line, and column of the root cause, and any static error exits with code 1 and no program output. For example, calling `limit::maximum()` from `app.sal` produces `E_MODULE_PRIVATE` at the call site, while a type error in `dose/round.sal` produces `E_TYPE` at that location in `dose/round.sal`. A `pre` violation or overflow inside an imported module is also reported with the same module path across all three execution modes. In `test --json`, a failure entry places `line`/`column` on the test function and records the actual failure site in `origin`. [Local module diagnostic catalog](../spec/diagnostics.md#local-module-diagnostics)

`test` and `trace` determine the module root from the given target: for a file, its directory; for a directory, that directory; for a `.salproj`, the directory of `entry`. Tests and traceability attributes are collected only from the target sources, while imported modules are only type-checked. Thus `test examples/modules` finds six tests, whereas passing `dose/rate.sal` (which imports another module) as a standalone file fails with `E_MODULE_NOT_FOUND` looking for `dose/dose/round.sal`. Passing `--project`—such as `check --library --project examples/modules/infusion.salproj examples/modules/dose/rate.sal`—makes `check` use the project `entry`'s directory as the module root.

`test --project FILE.salproj target` takes only the module root from the project without widening the execution scope. `target` must be the project's `entry` or a file/directory within `checks`, and only tests in `target` (matching `--filter`/`--verifies`) are run. For example, `test --project examples/modules/infusion.salproj --filter rounds_half_up examples/modules/dose/round.sal` runs only that one test with `examples/modules` as the module root. In the same way, a single `checks` file that imports other modules (such as `dose/rate.sal`) can be run on its own, and tests with the same name in other `checks` files are not executed. Targets outside the project, combining `--project` with a `.salproj` target, or a non-`.salproj` `--project` argument are rejected before execution with exit code 2. If the project declaration cannot be read, `E_PROJECT_IO` or `E_PROJECT` is recorded in `errors` of the report. Passing `.salproj` directly as the target continues to run all of `checks`.

Unsaved editor buffers are checked with `check --stdin saved-path`. The compiler uses stdin as the entry source without re-reading the entry file from disk, and reads local imports from disk under `saved-path`'s directory (or the `--project` root). Diagnostics in imported modules report that module's path, line, and column. A bare filename without a directory such as `--stdin editor.sal` has no module root, so instead of falling back to the current working directory it rejects local imports at the import line with `E_MODULE_UNSUPPORTED`.

```sh
compiler/prototype/build/salus check --stdin "$PWD/examples/modules/app.sal" < examples/modules/app.sal
compiler/prototype/build/salus check --library --project examples/modules/infusion.salproj \
  --stdin "$PWD/examples/modules/dose/rate.sal" < examples/modules/dose/rate.sal
```

Task operations work inside imported modules under the same rules as in the entry source. `monitor` in `dose/pump.sal` uses `spawn_parallel` inside `task::scope` to compute rates for two segments and collects them in submission order with `join_next`. It then spawns two sensor tasks inside `task::timeout_at(deadline, …)`, receives values via `channel::bounded(2)`, and uses `time::now()` and `AtomicI32`'s `load` and `store`. `monitor(5)` receives both sensors, while `monitor(3)` (called by a test in the entry source) cancels the tick-4 sensor at the deadline. Output stays identical across all five `--schedule` orders, native worker counts (`--job-workers 0`, `--job-workers 2`), and per-worker priority preferences (`--job-worker-order Low,High`), and destructor audits fire once per sensor. Effect rules also carry across modules unchanged. Channel creation (`channel::bounded`), `AtomicI32` creation/`load`/`store`, and `time::now()` execute immediately, so they are allowed in synchronous functions and destructors. For instance, a synchronous `export fn` in an imported module that creates a channel and an atomic variable, stores and loads 7, adds `time::now()` to return 7 at tick 0, and has a local value's destructor read `time::now()` and emit one `trace::audit` entry runs on all three executors. Operations that require waiting—opening `task::scope` or `task::timeout_at`, `s.spawn`/`s.spawn_parallel`, and `.await` (channel send/receive, `time::sleep_until`, `s.join_next()`)—are only allowed inside `async fn` bodies and produce `E_TYPE` in synchronous functions and destructors. Contract expressions and `assert` predicates cannot create channels or read atomics or the clock directly, and calling a function with those effects through another module also produces `E_TYPE`. Functions submitted as CPU jobs must likewise have no output, input, or task effects directly or transitively, so reading the clock through another module produces `E_TYPE` at the submission site.

Zero-capacity channels, negative ticks or deadlines, `join_next` with no jobs to collect, child task and CPU job failures, and deadlocks are reported with the file, line, and column of the module containing the operation. Native executables embed the path table in link order and pass `(file, line, column)` to the task runtime, so even when wait sites in two modules share the same line and column, the scheduler reports the file of the chosen waiter. Because the executable stores build-time paths as string constants, it produces the same diagnostics even after the source files are removed. For example, changing `channel::bounded(2)` in `dose/pump.sal` to `channel::bounded(0)` makes all three execution modes print ten lines followed by:

```text
examples/modules/dose/pump.sal:38:20: [E_RUNTIME] channel capacity must be positive
```

An imported module can contain mutually independent declarations. Even if it contains unused `export struct`/`export enum` declarations or `async fn` helpers, scalar `export fn` items in the same module run across all three execution modes, and all function bodies are type-checked even when unused. An `async fn` from another module can be called as `util::fetch(1).await`. Limitations are reported only at actual unsupported usage sites.

#### Re-exporting Public Names from Local Modules

Writing `export import dose.order.{Order, Verdict as Result};` in the header of `module dose.api;` lets any file with `import dose.api;` use `api::Order` and `api::Result`. Public functions, structs, and enums from `dose/order.sal` are named explicitly, and `as` renames the exported name. A file containing only re-exports can also serve as a library. The same name can be re-exported through multiple hops and retains its original declaration and type identity regardless of import path.

Re-exports provide public names to files that import this module. To use declarations in the current file itself, qualify the module with `import dose.order;` or selectively import names with `import dose.order.{Order, Verdict as LocalVerdict};`. `import dose.order.*;` brings that module's public declarations and explicit re-exports into the current file's scope. Selective imports are not automatically re-exported and do not introduce a default module qualifier. Collisions with local declarations, imported names, or built-in names are rejected during checking. Original module visibility restrictions still apply to private names and fields. Exporting the same public name twice or colliding with a declaration in the same file produces `E_NAME`. If an imported name matches both a public function and a public type, the ambiguity produces `E_NAME`. Wildcard public re-exports (`export import p.*`) and whole-module re-exports are outside the supported scope. If you edit exported names or their targets, restart the debugger.

In VS Code, **Go to Definition** jumps to the re-exported name in a directly imported module. Invoking it again on that name or the original name preceding it follows the chain to the next module. If the defining module is also directly imported, definitions of functions, types, and accessible struct fields open directly in that file.

#### MIR Hit Tracing for Linked Programs

In `run` (or `run --engine mir`), `build`, and `emit-llvm`, `--trace-mir` records the file for each hit in programs with linked local modules (both direct files and `.salproj`). Each stderr line has the form `hit ` followed by a single-line JSON object with fields in the order `point`, `file`, `path`, `line`, `column`. `file` is the link-order index: 0 for the entry source, and 1 upward in depth-first first-seen import order for imported modules. This matches `linked.sources` in the exploration report. `path` is the exact path used by runtime error diagnostics at the same site: a relative path when run via a relative path, or the project-resolved absolute path when run via `.salproj`. Quotes, backslashes, newlines, and other control characters in `path` are JSON-escaped, while colons, spaces, and other UTF-8 characters remain literal inside the string. However, U+0085, U+2028, and U+2029 in `path` are written as `\u0085`, `\u2028`, and `\u2029` so the decoded path matches the original name while tools that treat those characters as line terminators (such as Python's `str.splitlines()`) still read one hit per line. Thus the line itself is not JSON; stripping the leading four characters `hit ` always yields a valid JSON object. Hits end with LF, so split stderr on LF. Human-readable lines such as diagnostics containing the same path keep those three characters as-is. If the filesystem allows non-UTF-8 path bytes, `path` contains the lowercase hex encoding of the bytes and `"pathEncoding":"hex"` is appended (this field appears only in that case).

```sh
compiler/prototype/build/salus run --engine mir --trace-mir review/g2-coverage/linked/app.sal 2>&1 >/dev/null \
  | grep -E 'mir\.arithmetic.*"line":5|mir\.drop'
```

In the example, the entry source and the two modules `ward.left` and `ward.right` all define `twice` on line 5. The three additions have the same point, line, and column and are distinguished only by file index and path. Drop hits point to where the value was created: a value created in `ward/left.sal`, moved into `keep` in `ward/right.sal`, and dropped in `app.sal` still reports `file` 1, line 7, column 44.

```text
hit {"point":"mir.arithmetic","file":0,"path":"review/g2-coverage/linked/app.sal","line":5,"column":18}
hit {"point":"mir.arithmetic","file":1,"path":"review/g2-coverage/linked/ward/left.sal","line":5,"column":18}
hit {"point":"mir.arithmetic","file":3,"path":"review/g2-coverage/linked/ward/right.sal","line":5,"column":18}
hit {"point":"mir.drop.normal","file":1,"path":"review/g2-coverage/linked/ward/left.sal","line":7,"column":44}
```

`unwind.sal` ends in order with the assertion hit on line 9 of `ward/right.sal`, `mir.drop.unwind` for the value created in `ward/left.sal`, `mir.return` in the destructor body (`care/res.sal`), and the panic diagnostic `review/g2-coverage/linked/ward/right.sal:9:58: [E_RUNTIME] assertion failed`. In `tasks.sal`, scheduler-selected deadline, sleep, cancellation, and atomic store events (`task.timer`, `task.cancel`, `task.seqcst-store`) report locations in `care/clock.sal`, while the entry source's atomic load reports `file` 0. The generated native executable uses the same formatter to emit byte-for-byte identical lines and embeds paths as constants, so output remains identical even after moving or deleting the sources. Turning tracing on does not change `--trace-tasks` `task=` lines, audits, `--trace-result`, stdout, or their ordering. As before, native executables built with `--trace-mir` only accept the reference executor (`--job-workers 0`), whereas executables built without tracing keep the default worker count.

When combined with `--schedule-path path --expect-replay fingerprint`, MIR execution and pinned-path builds emit identical hits and reject before emitting any hits if an imported module has changed. `--explore-schedules --trace-mir` writes a single exploration report JSON to stdout and the hits of all attempted runs separately to stderr. Programs with no local modules (or importing only built-in modules like `std.io`) keep the previous byte-exact format `hit mir.arithmetic 3:27`. `--trace-mir` on the AST executor (`--engine ast`) remains a usage error (exit code 2). Separately from the 16 pre-registered single-file cases (`measure.py`), three linked cases are verified by `python3 -IB review/g2-coverage/linked.py`, which compares file, point, line, column, and order across both engines in a temporary directory containing delimiter characters. [Linked example](../review/g2-coverage/linked/app.sal) · [Checker](../review/g2-coverage/linked.py)

The following paths do not yet distinguish files of imported modules, so they reject programs with local imports with `E_MODULE_UNSUPPORTED` rather than running with different results:

| Path | Behavior |
|---|---|
| `repl`, `trace --impact` | Does not load modules. Rejects local module function calls or type/variant paths (`order::Order`) at the usage site, and marks impact analysis reports incomplete (`complete: false`). |
| `inspect` (editor navigation/hover) | Inspects only the file being edited. Files using another module's types (`order::Order`) in signatures or fields show declaration info only, with empty checked type info. Diagnostics are reported by `check --stdin saved-path`, which loads modules. |

For programs with linked local modules, the `run --explore-schedules` report includes `"linked":{"debugger":false,"sources":[…]}` and records the failing file in `failure.file` even when the failure is in the entry source. `sources` is an array of strings in hit `file`-index order. If the filesystem permits non-UTF-8 path bytes, the report stays strict UTF-8 JSON by encoding such paths in lowercase hex (same as hit `pathEncoding`), appending `"hexSources":[1]` (ascending indices of hex-encoded `sources` entries) to `linked` and `"fileEncoding":"hex"` when `failure.file` is hex-encoded. Both fields appear only when needed; reports with valid UTF-8 paths and single-source reports remain unchanged. VS Code's exploration list decodes hex filenames back to their original bytes and displays only non-UTF-8 bytes as escapes like `\xff`. Replaying in MIR or pinning into a native executable with the same path and fingerprint reproduces the same failure at the original file location. CLI `salus debug` also accepts the same path and fingerprint to open that failure in the debugger ([Example](#stepping-through-a-multi-file-program-with-the-debugger)). If any imported module changes, the fingerprint changes and all three commands reject it with `salus: replay source has changed`.

The unnegotiated report's `"debugger":false` is byte-identical to previous versions, preserving compatibility for older editor extensions that replay exploration results without a debugger. Clients that understand source-list protocol version 1 pass `--fingerprint --debug-sources 1` (in either order) and receive `"linked":{"debugger":true,…}` in linked-program reports. Only that boolean changes; run counts, results, fingerprints, `failure`, diagnostics, exit codes (0, 1, 3), and suppression of program output/audits during exploration are unchanged. Single-source reports are byte-identical even with negotiation. `true` promises that `salus debug --schedule-path path --expect-replay fingerprint [--input FILE]` replays the reported path and fingerprint pinned to the exact set of files loaded by the loader, so it is always used with `--fingerprint`. MIR (default engine) and AST exploration produce the same path tokens, combined fingerprint, and report, so either engine's exploration replays in the same MIR debugger. Omitting `--fingerprint` gives `--debug-sources requires --fingerprint`; without exploration gives `--debug-sources requires --explore-schedules`; any protocol other than 1 gives `unsupported --debug-sources protocol (this salus supports 1)`; repeating or omitting the value gives `unknown, incomplete or repeated option '--debug-sources'`—all with exit code 2. `debug`, `build`, and `emit-llvm` do not accept this option. Metadata inspection `replay R.salrec --info --debug-sources 1` is a separate syntax using the same protocol version number. Toolchains prior to this version reject the option before reading sources with `salus: unknown, incomplete or repeated option '--debug-sources'`, usage text, empty stdout, and exit code 2. The VS Code extension attempts this negotiation first and falls back to plain `--fingerprint` exploration only on that rejection. [Opening and saving in the editor](../editors/vscode/README.md#debugging-and-saving-multi-file-exploration-results)

```sh
compiler/prototype/build/salus run --engine mir --schedule-path <path> --expect-replay <id> app.sal
compiler/prototype/build/salus build -o pinned --schedule-path <path> --expect-replay <id> app.sal && ./pinned
compiler/prototype/build/salus debug --schedule-path <path> --expect-replay <id> app.sal
```

### Delegating Salus Function Authoring to AI

Even when asking an AI to write a single function, include an example of the module declaration for the first line of the file. Briefly stating data units, function boundary types, and endpoint inclusivity makes the result easy to review. For example:

> Write `module study;` on the first line and return the complete module. `fn late(samples: [f64[ms]; 5], limit: f64[ms]) -> i32` returns the count of samples greater than or equal to the limit. Iterate over array elements with `for` and omit `main`.

If the AI omits the module declaration, select **Quick Fix → Add module declaration** on the first `E_SYNTAX` in VS Code and type `study` over the selected `demo`. Type and unit errors in the function body will appear in the next lint pass.

Check library-only sources with `check --library`. The first command below checks the types of one actual first draft. The second attaches fixed call harnesses to eight drafts and verifies execution results, unit errors, and job traces. When creating a directly runnable file in VS Code, the `sal-main` snippet inserts both the module header and entry point. [Measurement results and comparison against senior-edited versions](prereg/ai-authoring.md)

```sh
compiler/prototype/build/salus check --library review/ai-authoring/observed/module-line/latency-for-1/draft.sal
python3 -IB review/ai-authoring/replay.py review/ai-authoring/observed/module-line --require-pass
```

## Running Salus Unit Tests

Write what you want to check in parameterless `#[test]` functions. Both synchronous and asynchronous functions are supported. A `void` function passes if it returns normally, and an `i32` function passes if it returns 0. If an assertion or contract panics, that test fails and execution moves on to the next test. Test files may omit `main`, while `run` and `build` still start at `main`. [Example with two tests](../examples/logic.sal)

```sh
compiler/prototype/build/salus test --list examples/logic.sal
compiler/prototype/build/salus test --filter zero_groups_skip_division examples/logic.sal
compiler/prototype/build/salus test --engines=both examples/logic.sal
```

The last command finishes with `2 passed, 0 failed, 0 errors`. `both` runs each test on AST, MIR, and a freshly built native executable, comparing stdout, audit and diagnostic stream bytes, return values, and panic locations. Differing outputs or results report `E_TEST_DIFF`; if the same assertion fails across all three, it reports `E_RUNTIME`. Each test starts with a fresh task schedule and input. Default input is empty; passing `--input FILE` reads the same bytes from the beginning in every run.

Omitting the path recursively checks `.sal` files under the current directory, resolving each file's local imports from that directory. [Module root rules](#splitting-code-across-multiple-files-into-modules) Narrow the scope by specifying a file path or directory, and repeat `--filter name` to select multiple tests. `--list` prints names and locations after static checking. `--json` outputs per-test status and error locations. Exit codes are 0 on pass, 1 on test failure, source error, or no matching tests, and 2 on tool or argument errors. Listing also succeeds on an empty list. [Running in VS Code](../editors/vscode/README.md#running-in-test-explorer)

`salus test` also runs single-file and directory (`<case>.case/main.sal`) declarative fixtures without requiring `#[test]` wrappers: annotate compile-failure checks with `// expect-error: E_CODE[:COL] [in <relpath>:<line>[:<col>]] [substring]` (line-bound when inline after code or file-qualified), or annotate runtime checks with standalone `// stdin: LINE`, `// stdin-file: RELPATH`, `// expect-exit: N`, `// expect-stdout: LINE`, `// expect-stderr: LINE`, `// expect-stderr-contains: SUBSTR`, `// forbid-output: SUBSTR`, `// expect-audit: LINE`, `// expect-panic: [substring]`, and `// engines: ast|mir|native|both|list` comments (`// forbid-output:` may also guard compile diagnostics alongside `expect-error:`). `// engines:` always intersects with the CLI `--engines` selection (default `mir`, so plain `salus test` never requires a C++ driver on `// engines: mir, native` or `// engines: both`); cases excluded by their directive are reported as `unsupported` instead of `E_TEST_NONE` (exiting 1 if no matched cases ran, or 0 if other matched cases passed), and `--json` records the engines that actually ran per case. [Declarative Fixtures & Freeze Policy](../tests/ui/declarative/README.md)

## Checking Requirements and Test Traceability

Attach `#[req("REQ-BATCH-SIZE")]` to functions implementing a requirement. For functions implementing a risk control, record both control and hazard with `#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]`. Attaching both `#[test]` (or `#[test("UT-01")]` to assign a unique unit test ID separately from requirements) and `#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]` to a test function tracks those IDs from the same test. Attribute order is arbitrary. IDs must start with a letter or digit followed by letters, digits, dots, underscores, or hyphens, and are case-sensitive. Duplicate `#[test("ID")]` names emit `E_TRACE_DUPLICATE_TEST_ID`, and colliding a test ID with a requirement or risk-control ID emits `E_TRACE_CONFLICT`. Filter execution or listing to a specific test case with `salus test --test-id UT-01`. [Executable batch size example](../examples/traceability.sal)

```sh
compiler/prototype/build/salus trace examples/traceability.sal
compiler/prototype/build/salus test --list --verifies REQ-BATCH-SIZE examples/traceability.sal
compiler/prototype/build/salus test --engines=both --verifies RC-CAPACITY --json examples/traceability.sal
```

`trace` statically checks the selected sources and displays the implementations and tests linked to each ID with file, line, and column. In the example, `REQ-BATCH-SIZE` has one test (`accepts_endpoints`), while `RC-CAPACITY` also links to `rejects_outside_range`. The third command actually executes the two linked tests across AST, MIR, and native. Each JSON test entry includes `verifies` and `status` (plus `test_id` when assigned, and `<properties>` entries for `test_id`/`verifies` in `--junit` XML), plus diagnostics and locations on failure. When reviewers inspect boundary and abnormal values in the example, they review both the test assertions and execution results.

An external requirements list is a UTF-8 text file with one ID per line; `#` line comments, duplicate lines, and blank lines are allowed. Inline metadata after `#` supports `group=F-01,F-02`, `parent=ID`, and `kind=requirement|external` (where `kind=external` marks non-Salus/CLI requirements verified through external `--evidence` reports rather than in-source `#[req]`). Put required project requirements in the list; sources may also declare additional requirements or risk controls. The command below intentionally omits the second requirement from a temporary list:

```sh
ids=$(mktemp)
printf '%s\n' REQ-BATCH-SIZE REQ-NOT-IMPLEMENTED > "$ids"
compiler/prototype/build/salus trace --requirements "$ids" --json examples/traceability.sal
rm "$ids"
```

`REQ-NOT-IMPLEMENTED` emits `E_TRACE_IMPLEMENTATION` and `E_TRACE_TEST`, and `trace` exits with code 1. `E_TRACE_PUBLIC` flags a public implementation function lacking `#[req]`, and `E_TRACE_CONFLICT` flags conflicting kinds, hazards, parents, or test-ID collisions. Pass one or more repeatable `--evidence FILE.json` reports (with `salusEvidence: 1` and `results[]` entries containing `test_id`, `status`, `verifies[]`, and optional `function`) to `salus trace` or `salus verify` to aggregate external E2E/CI gate checks: unknown IDs emit `E_TRACE_EVIDENCE_UNKNOWN_ID`, malformed JSON emits `E_TRACE_EVIDENCE`, and non-passing results emit `E_TRACE_EVIDENCE_FAILED`. Given a directory, each `.sal` module is checked using that directory as its module root before collecting its IDs; hidden subdirectories, `node_modules`, and symbolic links are skipped. All sources and lists must be checked to determine missing coverage across the whole scope; if any input error occurs, `allInputsChecked` in JSON becomes `false`. Exit codes are 0 when clean, 1 for linkage/source/list/evidence diagnostics, and 2 for invalid options or file access errors.

## Analyzing Change Impact Between Commits

`salus trace --impact` finds functions modified between two Git revisions, the requirements and risk controls affected by those changes, and the tests to re-run at the target commit. Git must be in `PATH` on macOS and Linux. Run the following commands from the repository root:

```sh
compiler/prototype/build/salus trace --impact 970f286..b6912f6 examples/traceability.sal
compiler/prototype/build/salus trace --impact b6912f6 --json examples/traceability.sal
```

Both commands inspect the same pair of commits. Four added functions and two IDs are reported, and the retest list contains `accepts_endpoints` and `rejects_outside_range` once each. If the working copy matches the target commit, you can run both tests with `salus test --engines=both --verifies RC-CAPACITY examples/traceability.sal`. [Example and assertions](../examples/traceability.sal)

| Input | Comparison baseline |
|---|---|
| `REV` | First parent and the specified commit. The root commit compares against an empty tree. |
| `BASE..TIP` | The two specified commits. Omitting either side defaults that side to `HEAD`. |
| `BASE...TIP` | Merge-base and `TIP`. If multiple merge-bases exist, specify the desired baseline with a two-dot range. |

Specifying a file checks that path; specifying a directory checks all committed `.sal` sources beneath it together. To also find `#[verifies]` in another file, choose a folder containing both files. Only regular source files are inspected; hidden subdirectories and `node_modules` are skipped. Uncommitted edits and the staging area are not used in the comparison. [Git commit comparison rules](https://git-scm.com/docs/git-diff)

In JSON, `changes` lists each function's before/after locations, affected `ids`, and the `retest` list triggered by that function. Top-level `ids` shows hazard IDs and test linkage across both revisions. Top-level `retest` is deduplicated by file and function at the target commit. Deleted functions show their previous location, and Git-detected renames/moves show both paths. Renaming a function appears as a deletion and an addition. For Git paths that cannot be represented in UTF-8, `fileEncoding` is `hex` on the location so the original path bytes can be recovered from `file`.

Call relationships include recursion, calls in contract expressions, and destructor calls. Changes only to comments, whitespace, or declaration order do not add a function to the retest list. If a module name, imports, or struct layout changes, functions in that module are conservatively included, with `module` marked on functions whose bodies did not change. Exit code is 0 when analysis finishes. If a source required for analysis fails syntax or type checking, exit code is 1 with diagnostics from that commit. Git, revision, or path errors exit with 2. If `complete` in JSON is `false`, resolve the errors and re-run.

## Checking Declarations and Types While Editing

Open `examples/prototype.sal` in VS Code and press **F12** on `total` called in `main`. Press **Shift+F12** on a function declaration to find references. Hovering over `mass` in `let mass = total(...)` displays the compiler-inferred type `f64[g]`. To browse a file's functions and structs, open **Outline** in the Explorer. [Editor usage](../editors/vscode/README.md#navigating-definitions-and-types)

Modules containing only functions without an entry point are checked with `salus check --library module.sal`. In the editor, setting `salus.lint.requireMain` to `false` in that workspace folder applies the same check. `salus inspect FILE` or `salus inspect --stdin [NAME]` outputs version 1 JSON with declarations, types, and reference locations used by the editor. Even when syntax errors exist, inspection continues from the next recoverable declaration boundary. Use `check` to determine code validity.

`inspect FILE` searches for local modules in that file's directory. Passing a `.salproj` as `FILE` inspects its entry source. `--stdin NAME` with a directory reads the current buffer while searching for imported modules in `NAME`'s directory. Passing `--project FILE.salproj` before `--stdin NAME` searches in the project entry source's directory. Stdin with no name or no directory inspects only the current buffer by default. Imported modules are read from saved regular files; if linking fails, whatever results can be obtained from the current buffer are returned.

Default ranges in `symbols` and `occurrences` of version 1 JSON are ranges within the inspected file or buffer. Usages whose definitions can be found in directly imported modules gain a `definition` field, covering public function calls, public nominal type references, struct literal type names, and accessible struct fields (enum variant paths are excluded). `definition.source` indexes `definitionSources`, and `definition.range` gives the UTF-16 range of the name in that file. `path` in `definitionSources` is relative to the module root. `sha256` and ranges are computed on the saved file with any leading UTF-8 BOM stripped and line endings normalized to LF. The language server compares hashes against open target buffers in the same way, and if a buffer retains a leading BOM as a character, adds 1 to the column of first-line definition ranges.

## Formatting Source Files

Running the commands below from the repository root prints formatted source to stdout. If a file is open in the editor, **Format Document** applies the same formatting. Default CLI indentation is 4 spaces. [VS Code usage](../editors/vscode/README.md#formatting-salus-documents)

```sh
compiler/prototype/build/salus fmt examples/prototype.sal
compiler/prototype/build/salus fmt --check examples/prototype.sal
compiler/prototype/build/salus fmt --indent-width 2 --stdin < examples/guards.sal
```

`--check` exits with code 0 if formatting already matches and 1 with no output if changes are needed. Syntax errors exit with code 1 and report locations on stderr; invalid options or read errors exit with code 2. `--indent-width` accepts 1–16, and `--use-tabs` indents with tabs. Entryless libraries and code still undergoing type checking can be formatted as long as their syntax is complete.

## Testing Functions in the Interactive Interpreter (REPL)

Open `examples/prototype.sal` in VS Code and select **Salus: Open Interactive Interpreter (REPL)** from the Command Palette. It saves the current buffer and opens `salus>` in the integrated terminal. The module is checked and loaded, and typing `main()` runs the entry point. Running the same command with no Salus file open starts an empty session.

From a terminal at the repository root, start the same session as follows:

```sh
compiler/prototype/build/salus repl examples/prototype.sal
```

```text
salus> let mass = total(250[mg], 750[mg])
mass : f64[g]
salus> :type mass
f64[g]
salus> mass
1 g
salus> :own mass
mass : f64[g] (copy)
salus> :quit
```

| Input | Session behavior |
|---|---|
| Expression or `let name = expr` | Evaluates once and keeps the binding. Appending `;` suppresses printing the result. |
| `:type expr` / `:own name` | Checks the type or static ownership state (`copy`, `owned`, `moved`, `partially moved`) without executing code. |
| `:load path` | Checks the `.sal` module and opens a new binding scope. Paths with spaces are entered without quotes. If module checking fails, previous bindings remain usable. |
| `:reset` | Starts fresh with the current module. Destructors from the previous scope run. |
| `:trace on` / `:trace off` | Toggles display of task schedule and virtual clock events. |
| `:{` / `:}` | Writes a single expression across multiple lines between the two markers. Group multiple statements in a Salus block `{ ... }`. |
| `:help` / `:quit` | Lists commands or ends the session. EOF also ends the session. |

The REPL uses the persistent MIR VM (`--engine mir`) by default; pass `--engine ast` to select the frozen AST comparison interpreter. Inputs with type or ownership errors are not executed. If a runtime panic occurs, current bindings are cleaned up and the session accepts the next input in the same module. Any I/O already performed by a function happens only once. Default input for `io::read_line()` is empty; to read from a text file, start with `salus repl --input input.txt module.sal`. The file read position persists across type queries and module reloads.

Evaluated strings and protected values are displayed as `<masked>` (and `Secret<T>` as `<secret>`). Masking also applies to string output and audit events from functions and child tasks, while structs and arrays show only their types. Commands typed directly in the terminal remain visible on screen.

### Hot-Reloading Function Bodies in the Native REPL

On macOS or Linux, small modules can be tested as native code using `clang++` from LLVM 16 or later. You can specify the `clang++` executable via `SALUS_CLANGXX`. On Linux, if the temporary directory is mounted `noexec`, set `TMPDIR` to a directory that allows executable file mappings. Save the following to `arithmetic.sal`:

```salus
module arithmetic;
fn adjust(n: i32, enabled: bool) -> i32 {
    if enabled { n + 10 } else { n }
}
```

```sh
compiler/prototype/build/salus repl --engine native arithmetic.sal
```

```text
salus> :type adjust(2, true)
i32
salus> adjust(2, true)
12
```

While keeping the REPL open, change `n + 10` to `n * 10` and save. Then enter the following commands:

```text
salus> :reload
Native module reloaded.
salus> adjust(2, true)
20
salus> :quit
```

A module can be opened without an entry point `main`. The native prompt accepts expressions containing calls, arithmetic and boolean operations, comparisons, and interpolated strings (`f"…"`). For example, you can enter `adjust(1 + 1, !false) + adjust(4, false)`. All expressions are type-checked before execution. `:type EXPR` checks the expression against the currently accepted module and prompt bindings and prints only its type without executing code, re-reading saved files, or invoking Clang.

The prompt handles expressions returning `i32`, `f64` and `f64[unit]`, `bool`, strings and protected values, coordinates and transforms, fixed-length arrays, and `unit`. For example, `:type 1 + 2` prints `i32` and `1 + 2` prints `3`. `:type 20[Cel] + 5[K]` prints `f64[Cel]` and evaluating it prints `25 Cel`. `f64[1]` keeps its unit annotation in the type while printing the value without a suffix. String and protected-value results are printed as `<masked>`. Expressions returning `unit` or ending in a semicolon suppress result printing; a semicolon does not hide I/O already performed. Points and coordinate transforms are also displayed as results. Module function argument types may be `i32`, `f64` and `f64[unit]`, `bool`, `str`, `Phi<str>`, `PatientId`, `Point3`, `Affine`, and fixed-length arrays of those values; return types may also be `unit`. Structs, enums, and arrays thereof can also be passed to and returned from functions. Integer ranges can be used in loops. Tasks are outside the scope of this mode.

`text::field`, `text::field_count`, `text::byte_len`, and `text::contains_only` work in both function bodies and prompt expressions. [Classifying responses with string patterns](#classifying-responses-with-string-patterns)

In the native REPL, `io::println` and `log::info` write `i32`, `f64` and `f64[unit]`, `bool`, plain `str`, points, and coordinate transforms to stdout followed by a newline. Interpolated strings also display quantity units and coordinate spaces. Plain string bytes including UTF-8 and `\0` are written verbatim. `trace::audit(label)` evaluates a plain `str` label expression once, flushes preceding stdout, and writes one line `audit:<masked>` to stderr. REPL prompts and diagnostics also go to stderr.

Wrap a plain string in `Phi<str>` with `Phi::new(text)`. Protected values can be stored in prompt bindings, cloned, or passed to and returned from module functions. `PatientId` has no public constructor in the prototype. Printing, logging, auditing, interpolation, comparisons, string helpers, and patterns enforce the same protection checks as standard Salus. A cell that fails checking is never executed.

`salus repl --engine native --input FILE MODULE.sal` supplies a separate input file for `io::read_line()`. If the input file cannot be opened, the session does not start. `io::read_line()` flushes preceding stdout and reads one UTF-8 line, preserving any line terminator; at EOF it returns an empty string. Omitting `--input` yields EOF immediately. `:type` and `:reload` do not read input. If execution is canceled or panics partway through, already-read input is not rewound. An invalid UTF-8 line panics at the read site, and subsequent calls can continue reading from the next line.

Pass the entry source directly or open a project's entry source with `salus repl --engine native FILE.salproj`. Local modules are resolved from the entry source's directory just like the standard module loader. Entry source functions are called as `adjust(2, true)`, and public functions from a module imported via `import lib.rules as rules;` are called as `rules::adjust(2, true)`. Re-exported public names use the same qualifier syntax and execute the original definition. Names from modules not directly imported and private functions of other modules cannot be called. Panics in linked programs report the file and location of the original definition.

Errors in call inputs report the cell location and error category without echoing the entered expression. Program and manifest diagnostics may show file paths and declaration names needed to locate the error. Failures in the native library compiler are summarized by Salus.

`:reload` re-reads the saved entry source and its dependencies, verifying the entry file, linked file list/order/names, import aliases and re-exports, and per-file declarations. With the structure unchanged, it checks and compiles the new bodies, opens the new shared library, and verifies call entry points; subsequent calls use the new bodies. If the interface or module graph changed, or on manifest/read/syntax/check/compile/load errors, the previous module stays active. Calls hitting checked division errors, contract violations, or the call-depth limit display diagnostics and accept the next command. Temporary build files are cleaned up after each compile. This is a development REPL; regular `salus build` executables contain no reload entry points.

#### Native REPL Session Commands

| Command | Behavior |
|---|---|
| `:load path` | If checking, compiling, and loading the `.sal` source or `.salproj` project all succeed, opens a new binding scope from that path and clears breakpoints; subsequent `:reload` uses this path. On failure, keeps the existing source, bindings, and breakpoints. Paths with spaces are entered without quotes. |
| `:reset` | Clears stored bindings. Keeps the accepted module and breakpoints without re-reading disk changes. |
| `:own name` | Displays the type and static ownership state of a stored binding (`copy` for copyable scalar/text bindings; `owned` or `moved` for `Phi<T>` and other non-`Copy` bindings). |
| `:{` / `:}` | Place each delimiter on its own line to submit multiple lines as one cell. Group multiple statements in a Salus block `{ ... }`. Reaching EOF before closing discards the cell. |

The program input file's read position persists across `:load` and `:reset`. Multi-line cells are checked as source, with line and column numbers counted from the first line of the cell. These commands are used at the normal prompt; commands available while paused before a call can be viewed with `:help` in the paused state.

#### Storing Values at the Prompt

In a single-line cell, `let name = EXPR;` creates an immutable binding and `var name = EXPR;` creates a mutable binding. Numbers, booleans, strings, protected values, coordinates and transforms, and fixed-length arrays can be stored at the prompt. After declaration, the name and type are printed. `var` bindings can be updated with `=` and numeric values support compound assignments like `+=`.

```text
salus> var count: i32 = 2;
count : i32
salus> count += 3;
salus> count
5
```

Redeclaring an existing prompt name is an error. Declaring a local variable with the same name inside an inner block shadows the prompt name only within that block. Prompt cells that bind multiple names via patterns are outside the scope of this mode. Prompt values can be passed as arguments to module functions.

When a cell finishes executing, new bindings and mutated values take effect together. If checking or compilation fails, or if execution ends in a panic or cancellation, pre-cell values remain and no new names are created; output already written and input already read are not rolled back. `:reload` preserves existing prompt bindings regardless of success or failure. If you change the unit, coordinate space, transform direction, or array length of a function's parameters or return value, use `:load` to open a new binding scope.

Reloads are rejected if a function used in an assertion or contract of a paused call gains input/output effects. If an earlier version's call later reaches an assertion or contract and the latest function has such effects, the cell is aborted before executing that function.

#### Working with Arrays at the Prompt

Create arrays with literals `[5[mg], 9[mg]]` or repeat initializers `[value; 3]`. Arrays can be elements of other arrays. `.len()` returns the length as `i32`, and indices are 0-based. `for value in values` iterates sequentially over the initially evaluated array. An array stored in `var` can be replaced wholesale by an array of the same type, while copied bindings keep the previous array.

Evaluating an array at the prompt prints its type such as `<[f64[mg]; 2]>` instead of its contents. Protected values read by indexing print as `<masked>` and are rejected in printing and interpolation by the standard protection checks. Out-of-bounds indexing panics at that location and reverts the cell's binding changes. Panics in linked functions display the defining file path.

Opening `salus repl --engine native examples/arrays.sal` and running `main()` prints `5 mg` and `9 mg`. [Array example](../examples/arrays.sal)

#### Working with Structs and Enums in the Native REPL

Structs, enums, and arrays of them can be constructed inside functions or cells, destructured with patterns, or moved into other functions. Owned arguments are moved when continuing past a breakpoint to actually enter the function; if canceled or EOF is reached before entry, the caller cleans up the arguments. Structs and enums evaluated at the prompt display only their type (such as `<Job>`) and are dropped when the cell ends. Move-only values cannot be stored in cross-cell `let` or `var` bindings.

In `salus repl --engine native examples/enum.sal`, entering `io::println(describe(Job::Queued(3)))` prints `queued 3`. Same-named types across modules are distinguished by definition, and standard checking rules apply to private fields and protected values. If struct field or enum variant layouts change, `:reload` keeps the previous version. [Enum example](../examples/enum.sal) · [Pattern binding example](../examples/pattern_bindings.sal)

#### Running Destructors in the Native REPL

When a move-only value reaches the end of its lifetime, the destructor from the latest accepted version is looked up by defining module and name. Helpers called by the destructor run in that same version, and call breakpoints do not pause during cleanup. After running the parent's destructor, children are cleaned up in reverse order of declaration or array index. If a temporary prompt result has a destructor, it runs before the type is printed. Audit labels in the native REPL are masked in destructors as well.

Even when a call unwinds due to cancellation, EOF, or panic, every live value's destructor runs once. If a first panic occurs during cancellation-triggered cleanup, its location is reported and the cell's binding changes are reverted as usual. If a panic occurs during cleanup ending the session via EOF or `:quit`, its location is reported and the process exits with code 1 while preserving I/O already performed. If a second panic occurs during panic-triggered cleanup, the second location is reported, remaining destructors stop, and the process exits with code 1. Reloads that add I/O effects to destructors needed by assertions or contracts in a running version are rejected. [Destructor example](../examples/guards.sal) · [Double-panic example](../examples/cleanup_panic.sal)

#### Working with Coordinates at the Prompt

`Point3<Lps>` and `Point3<Ras>` take `f64[mm]` for each axis. Multiplying `Affine<Lps,Ras>::flip_xy()` or `Affine<Ras,Lps>::flip_xy()` by a point flips the signs of X and Y while leaving Z unchanged. Prompt and module functions use the same coordinate transforms and distance calculations.

```text
salus> let p = Point3::<Lps>::new(3[mm], 4[mm], 12[mm]);
p : Point3<Lps>
salus> let q = Affine::<Lps,Ras>::flip_xy() * p;
q : Point3<Ras>
salus> q
Point3<Ras>(-3 mm, -4 mm, 12 mm)
salus> q.distance(Point3::<Ras>::new(0[mm], 0[mm], 0[mm]))
13 mm
```

Measuring distance directly between points in different coordinate spaces or applying a transform with a mismatched direction produces `E_SPACE`. Coordinates written in `cm` must first be converted with `as f64[mm]`. [Aligning RAS and LPS to compute distance](#aligning-ras-and-lps-to-compute-distance)

#### Swapping Function Bodies Right Before a Call

`:break NAME` adds a breakpoint that pauses right before entering `NAME` from a function body or console expression. For example, `:break rules::adjust` selects the directly imported public function or the original function targeted by a re-export. When the entire console expression is a direct call to that function (such as `rules::adjust(1 + 1)`), that call skips the breakpoint; calls like `rules::adjust(2) + 1` or argument calls like `wrapper(rules::adjust(2))` pause at the breakpoint. The pause banner shows the original module and function name along with the call depth; the console expression itself does not add depth, so a function entered from the console expression is at depth 1.

Breakpoints can be set on multiple functions. Aliases or re-exports pointing to the same definition share one breakpoint. `:breaks` lists original module and function names, and when set via a different name also shows the name to pass to `:clear NAME`. `:clear NAME` removes that function's breakpoint, and `:clear` with no name removes all. Breakpoints persist across `:reload`. All three commands work while paused, and `:continue` enters the waiting function.

While paused, you can save edits to the file and load a new version with `:reload`. Entering `:continue` enters the waiting call once using the most recently loaded body. Functions already entered keep their previous bodies and local values, while subsequent new calls from those functions or the current console expression use the latest version. If loading the new version fails, execution continues with the last accepted version. If a function callable by `assert` in the running cell gains observable effects such as I/O in the new version, reload checks call paths even from already-entered older functions and rejects the reload. `:cancel` aborts the entire current console call and returns to the prompt; any version accepted before cancellation remains active for subsequent calls. `:quit` or EOF while paused ends the call and exits the REPL.

Program output produced so far is flushed before reporting a pre-call pause or panic. Lines already written remain after reload, cancellation, or panic and are printed only once for that call. Strings remain usable in calls holding them even after the native library that created them is unloaded.

#### Checking Reloads with Sanitizers

`--sanitize-native` instruments the shared libraries used by the native REPL for startup, reload, and console expression execution with AddressSanitizer. To use this option, Salus itself must also be built with Clang's AddressSanitizer enabled, using the same Clang for both `CXX` in the Salus build and `SALUS_CLANGXX` for building shared libraries.

```sh
make -C compiler/prototype BUILD_DIR=build-sanitize CXX=clang++ \
  CXXFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all' all
SALUS_CLANGXX=clang++ compiler/prototype/build-sanitize/salus repl --engine native --sanitize-native arithmetic.sal
```

In this build, Salus's C++ code is checked with ASan and UBSan, and reloaded LLVM code is checked with ASan. Salus language panics are reported in the REPL and the prompt accepts the next command; sanitizer-detected errors are reported according to the sanitizer configuration. To run all existing CLI scenarios in this mode:

```sh
SALUS_CLANGXX=clang++ SALUS_TEST_NATIVE_REPL_SANITIZE=1 \
  python3 -IB tests/prototype/test_cli.py compiler/prototype/build-sanitize/salus -k repl_native
```

## Inspecting MIR Execution at Breakpoints

In VS Code, set a breakpoint on line 9 of `examples/prototype.sal` and press **F5**. Press **F11** to step into `total` and inspect both arguments, and **Shift+F11** to step back out to `main`. [Editor debugging usage](../editors/vscode/README.md#inspecting-values-at-breakpoints)

From a terminal, open the same source with:

```sh
compiler/prototype/build/salus debug examples/prototype.sal
```

At the prompt, enter `b 9` then `c` to stop at line 9, and press `s` to step into `total`. `locals` shows local variables in the current frame, and `bt` shows the call stack. Use `n` for the next statement, `o` to step out to the caller, and `c` to continue to the next breakpoint. Set a breakpoint at line 13 with `b 13` and remove it with `d 13`. Quit with `q`. Plain strings and protected identifiers are masked in variable views.

In `salus debug examples/branches.sal`, entering `b 4 hit 1 if n == 0`, `c`, and `locals` in order lets you inspect `n: i32 = 0` on the second call to `sign`. The syntax is `b LINE [hit N|>=N|%N] [if EXPR]`. Combining a condition with a hit count counts only visits where the condition is true—for example, `b 4 hit %3 if n > 0` stops on every third positive input across the session. [Using conditional breakpoints in VS Code](../editors/vscode/README.md#stopping-on-specific-values-or-hit-counts)

### Finding Which Task Modified a Shared Cell

Start `compiler/prototype/build/salus debug examples/lost_update.sal` and enter the following commands:

```text
b 12
c
watch cell
d 12
c
bt
c
```

The `cell` selected at line 12 is shared by two child tasks. Under the default schedule, the first write shows `0 -> 1` at line 5, column 10, and the second write shows `1 -> 2` at the same site. At each stop, `bt` shows writer `increment` and caller `update`. Use `watch` to list active watches with their numbers and `unwatch 1` to remove watch #1. Continue with `c` to finish execution.

A watch stops immediately after a write takes effect. When reproducing an interleaving where both tasks read 0 via `--schedule-path`, the watch stops only on the first `0 -> 1`; the following write also writes 1, so execution proceeds to the original assertion failure. [How to find schedules](#exploring-task-schedules-and-reproducing-failures) · [Setting watches in the VS Code Variables pane](../editors/vscode/README.md#stopping-on-lines-where-shared-values-change)

### Inspecting Calls and Variables Right Before a Panic

```sh
compiler/prototype/build/salus debug review/g2-coverage/sources/div-zero.sal
```

Entering `panic on` and `c` at the prompt stops at `/` on line 4, column 18 of `divide`. `locals` shows `value = 7` and `divisor = 0`, and `bt` shows `divide` and its caller `main`. Continuing with `c` prints the original runtime diagnostic and exits with code 1. Check the current setting with `panic` and disable it with `panic off`. In VS Code, enable **Run and Debug → Breakpoints → Runtime Panic**. [Division example](../review/g2-coverage/sources/div-zero.sal) · [Following along in the editor](../editors/vscode/README.md#stopping-where-a-runtime-panic-occurs)

### Stepping Through a Multi-File Program with the Debugger

Programs importing local modules also open in `salus debug`. Passing an entry source or `.salproj` debugs the exact set of files loaded and checked by the loader, and the debugger does not re-read those files. Run from the repository root:

```sh
compiler/prototype/build/salus debug review/g2-coverage/linked/app.sal
```

Both `ward/left.sal` and `ward/right.sal` have the same statement `if n > 0 { n + n } else { 0 }` at line 5, column 5, and `app.sal` passes 2 to the left module and 3 to the right module. Enter the following commands at the prompt:

```text
sources
b 1:5 if n == 3
b 3:5 if n == 3
c
bt
locals
c
```

`sources` lists source indices matching loader order (same as diagnostics and `file` in `--trace-mir`), with 0 as the entry source:

```text
0 review/g2-coverage/linked/app.sal (entry)
1 review/g2-coverage/linked/ward/left.sal (module ward.left)
2 review/g2-coverage/linked/care/res.sal (module care.res)
3 review/g2-coverage/linked/ward/right.sal (module ward.right)
```

`b source-index:line` sets a breakpoint on that file's line, with hit counts and conditions tracked per file. Although both conditions are identical text, `n` is 2 in the left module so it passes through, stopping only in the right module at `[breakpoint] ward.right::twice at review/g2-coverage/linked/ward/right.sal:5:5`. `bt` shows `#0 ward.right::twice …/ward/right.sal:5:5` and `#1 main …/app.sal:11:5`, and `locals` shows `n: i32 = 3`. Imported function names are prefixed with their logical module name. `b line` and `d line` still refer to the entry source, and `d 3:5` deletes the right-module breakpoint. Conditions may only reference local variables in scope on that line of that file; on a line without `n` (such as `b 2:5 if n == 3`), it reports `a condition name is outside the scope of this line`. Stepping (`s`, `n`, `o`), `panic on`, and `watch` follow the same frame rules across files. For example, in `review/g2-coverage/linked/unwind.sal`, `panic on` then `c` stops at `ward.right::check at …/ward/right.sal:9:58` before cleanup runs.

In a normal debug session, you can edit and save function bodies in the entry source and imported modules and apply them in one revision with `reload`. Calls already in progress finish with their original bodies while subsequent calls run the new bodies. [Hot-reloading function bodies in multi-file programs](#hot-reloading-function-bodies-in-multi-file-programs) You can [record](#recording-a-debug-session-for-a-multi-file-program) this session with `debug --record`, and v2 recordings saved from `run --record` or from a debug session run to completion without applied reloads can be [replayed read-only](#replaying-a-saved-v2-recording-in-the-debugger) in the same debugger.

An explored schedule can also be pinned in the debugger. The script below creates a project in a fresh temporary directory whose entry file is under `src/` rather than beside `.salproj`, explores for the path where both tasks read 0, and opens the debugger with that path and fingerprint without modifying repository files or existing paths:

```sh
SALUS=./compiler/prototype/build/salus
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-linked.XXXXXX")"
mkdir -p "$DEMO/src/lib"
cat > "$DEMO/src/lib/race.sal" <<'EOF'
module lib.race;

export fn increment(cell: AtomicI32) {
    let previous = cell.load();
    cell.store(previous + 1);
}

export async fn update(cell: AtomicI32) { increment(cell); }
EOF
cat > "$DEMO/src/app.sal" <<'EOF'
module app;
import lib.race;

export async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| {
        s.spawn(race::update(cell));
        s.spawn(race::update(cell));
    }).await;
    let count = cell.load();
    assert(count == 2);
    count
}
EOF
printf 'entry "src/app.sal";\n' > "$DEMO/race.salproj"
"$SALUS" run --engine mir --explore-schedules --fingerprint "$DEMO/race.salproj" > "$DEMO/report.json"
PATH_TOKEN="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["failure"]["schedulePath"])' "$DEMO/report.json")"
FINGERPRINT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["fingerprint"])' "$DEMO/report.json")"
printf 'b 1:5 hit 2\npanic on\nc\nbt\nlocals\nc\nlocals\nc\n' |
  "$SALUS" debug --schedule-path "$PATH_TOKEN" --expect-replay "$FINGERPRINT" "$DEMO/race.salproj"
```

Because exploration finds the failing path, it first reports `…/src/app.sal:11:5: [E_RUNTIME] assertion failed`. Guided by `b 1:5 hit 2`, the debugger stops on the second visit in task 3 at `lib.race::increment at …/src/lib/race.sal:5:5`, where `locals` shows `previous: i32 = 0`. Next it stops at `[panic] [E_RUNTIME] assert main at …/src/app.sal:11:5` showing `count: i32 = 1`, then exits with code 1. Task order is given either directly via `--schedule ORDER` or pinned via `--schedule-path`; combining them exits with `select one of --schedule, --schedule-path and --explore-schedules` and code 2. `--input FILE` and `--trace-mir` can be added to either. Because the combined fingerprint is verified before the debugger banner and first stop, editing `"$DEMO/src/lib/race.sal"` and re-running the same command exits with `salus: replay source has changed` and code 2. Adding `--debug-sources 1` to the same exploration changes only `"linked"` in the report to `{"debugger":true,…}` while keeping the path and fingerprint identical. Running exploration with the default AST engine (omitting `--engine mir`) yields the same path and fingerprint, so the same debugger command reproduces it verbatim. In VS Code, opening `race.salproj` or `src/app.sal` and picking the panic entry in **Task Schedule Exploration** stops at the line 11 panic in `src/app.sal` along the same path, and can be saved and reopened later.

In VS Code, set breakpoints in each module file and press **F5** or **Debug Current File** from the entry file or `.salproj`. See [Editor documentation](../editors/vscode/README.md#debugging-multi-file-programs).

## Reading from Standard Input During Execution

`io::read_line()` flushes stdout before waiting and synchronously reads one UTF-8 line, preserving the LF and any preceding CR in the string. It returns `"\n"` for an empty line, the read content for a final line without a newline, and `""` at EOF when no bytes remain. Invalid UTF-8 or read errors emit `E_RUNTIME` at the call site. Reading input directly or transitively inside contract or `assert` expressions emits `E_TYPE`. [Valid UTF-8 ranges](https://datatracker.ietf.org/doc/html/rfc3629#section-4)

The program below prints the first field of the input, `검체`. <!-- doccheck-allow: hangul --> Run from the repository root:

```sh
make -C compiler/prototype
workdir=$(mktemp -d)
cat > "$workdir/field.sal" <<'SAL'
module sample;
fn main() {
    let line = io::read_line();
    io::println(text::field(line, "|", 0));
}
SAL
# doccheck-allow: hangul
printf '검체|A01\n' | compiler/prototype/build/salus run --engine mir "$workdir/field.sal"
```

| Operation | Result |
|---|---|
| `text::field(value, separator, index)` | 0-based field split by a literal separator. Preserves empty fields and a trailing empty field. Negative or out-of-range indices return an empty string. |
| `text::field_count(value, separator)` | Number of fields from the same split. An empty string has 1 field, and an empty separator treats the entire string as 1 field. |
| `text::byte_len(value)` | UTF-8 byte count. Lengths and field counts saturate at the `i32` maximum. |
| `text::contains_only(value, alphabet)` | True if every Unicode scalar value in the string belongs to the allowed character set. True for an empty string. |

Passing protected `Phi<str>` or `PatientId` to string operations produces `E_PHI`. As a real program reading such input, there is a Salus handler that validates the message type and patient identifier of synthetic A01 messages and writes ACKs. [A01 source](../review/m2-equivalence/admission.sal) · [Comparing four executions](prereg/m2-a01-equivalence.md#execution-comparison-between-rust-and-salus)

## Running the Same Source on MIR and Native

The function contracts example checks preconditions and postconditions of `7 - 3` and prints `4`. Both runs below pass through the shared type checker and MIR lowering. The first command interprets MIR instructions, and the second builds a native executable for the current machine via LLVM. The `build` linker driver targets macOS and Linux and requires Clang supporting opaque pointers (LLVM 16 or later recommended). To use a compiler at a different path, set `SALUS_CLANGXX` to the executable path. [Example source](../examples/contracts.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/contracts.sal
"$salus" build -o "$workdir/contracts" examples/contracts.sal
"$workdir/contracts"
```

`run --engine mir` and `build` support synchronous function calls, branches, contracts, `i32`, `f64`, unit-annotated quantities, `bool`, strings, protected values, fixed-length arrays, and structs. Structs can be moved as arguments or return values, and destructors run when leaving scope. RAS/LPS coordinate transforms and distance calculations, string interpolation, `async` function calls, scoped tasks, channel send/receive, virtual clock and timeouts, and sequentially consistent `AtomicI32` loads/stores also run on both engines. If source that passes the shared checker falls outside the MIR implementation scope, `E_MIR` is reported at that location. [Diagnostic catalog](../spec/diagnostics.md)

Use `--trace-mir` to see which execution points were reached along with their original source line and column. Single-file programs write `hit point line:column`, while programs with linked local modules write JSON lines containing file index and path. [MIR hit tracing for linked programs](#mir-hit-tracing-for-linked-programs) `--trace-result` writes the result of a non-panicking `main` to stderr. For native executables, select both options at build time. You can also inspect the LLVM IR generated from the same MIR with `emit-llvm` (or `emit-llvm --release` to strip debug, trace, and recording hooks per `CL-01` while rejecting `--sanitize-native`, `--trace-mir`, `--trace-tasks`, and `--trace-result`; add `--anti-attach` with `--release` to opt into `ptrace(PT_DENY_ATTACH)` / `prctl(PR_SET_DUMPABLE, 0)` per `ADR-001` / B10). An executable linked manually with `clang++ -pthread -Wno-override-module file.ll compiler/prototype/build/libsalus_rt.a -o program` has the same entry point (`@main(i32 %argc, ptr %argv)`) and emits the same recordings as `build`. Only programs that make no calls to the runtime (no output, input, panic, tasks, or tracing) can use `emit-llvm --no-salus-runtime` to emit IR linkable without the archive. Because such an executable cannot record, passing `--record` or `--embed-input` to it prints the reason using only the OS C runtime and exits with code 2. Passing this option to a program that requires the runtime emits no IR and exits with code 2. [Execution recording for built executables](#execution-recording-for-built-executables)

```sh
"$salus" run --engine mir --trace-mir --trace-result examples/contracts.sal
"$salus" build --trace-mir --trace-result -o "$workdir/contracts-traced" examples/contracts.sal
"$workdir/contracts-traced"
"$salus" emit-llvm examples/contracts.sal > "$workdir/contracts.ll"
python3 -IB review/g2-coverage/measure.py
```

The last command runs the 16 pre-registered cases on both engines. In JSON, `runs` contains per-engine effects, return values or panics, and execution order. `matched` is the number of cases where both engines satisfied expectations. `points` shows the required number of cases or schedules and the observed passing count for each of the 24 points. `unmeasured` lists cases not attempted, and `floor_failures` lists unmet floors. When all cases and floors match, it returns `scalar-match` and exit code 0 as in prior reports; mismatches return 1, and tool or input errors return 2. [Measurement results and interpretation](prereg/g2-coverage.md#full-16-case-measurement-including-virtual-time-and-atomics)

## Entry Point Results

The return type of synchronous or asynchronous `main()` is one of `void`, `i32`, or `Result<void>` using the built-in `Error`. Below is the prototype's execution and recording policy:

| Return result of `main()` | Exit code | stderr with `--trace-result` |
|---|---:|---|
| `void` | 0 | `result unit` |
| `i32` value (e.g., 7) | 0 | `result i32:7` |
| Explicit or implicit `Ok()` | 0 | `result Result<void>:ok` |
| Explicit `Err` or `Err` propagated via `?` | 1 | `result Result<void>:err` |

When `Err` is returned, after cleanup finishes, `salus: [E_MAIN_ERR] main returned Err` is written to stderr regardless of trace options. This line does not expose error details or source locations. Panics continue to emit `E_RUNTIME` with a location and exit code 1, without emitting a return-value trace.

Execution recordings distinguish the two `Result<void>` outcomes. `replay --info` and its summary attach `"mainResult":"ok"` or `"mainResult":"err"` only to such recordings. Replay also compares the outcome and reproduces the same exit code and diagnostic. Older recordings remain readable. Schedule exploration includes `"resultKind":"Result<void>"` and `"result":0` or `1` on returning paths. When exploration covers all paths, exploration itself finishes with `"status":"complete"` and exit code 0 even if `Err` paths exist; replaying such a path in a normal run produces the `Err` diagnostic and exit code 1. VS Code's exploration list and recording replay names also distinguish `Ok()` from `Err`.

## Printing Interpolated Strings Across All Three Executors

`f"안녕, {name}!"` <!-- doccheck-allow: hangul --> evaluates the expression inside the braces to produce a `str` value. Running the repository's first program as shown below prints `안녕, Salus!` <!-- doccheck-allow: hangul --> in all three runs. [Example source](../examples/hello.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run examples/hello.sal
"$salus" run --engine mir examples/hello.sal
"$salus" build -o "$workdir/hello" examples/hello.sal
"$workdir/hello"
```

Strings, integers, floating-point numbers, booleans, unit-annotated quantities, points, and coordinate transforms can be interpolated. For example, `f"투여량 {125[mg] as f64[g]}"` <!-- doccheck-allow: hangul --> produces `투여량 0.125 g`. Literal braces are written `{{` and `}}`. Interpolated results can be returned from functions, stored in arrays, or passed to tasks.

Each expression is evaluated once from left to right. If an earlier expression returns from the function or terminates via panic or timeout, subsequent expressions are not evaluated. Interpolating `Phi<str>` or `PatientId` causes the shared checker to report `E_PHI` at that expression's location. [Protected value error example](../tests/prototype/cases/phi.sal) · [Executor regression tests](../tests/g2/test_engines.py)

## Aligning RAS and LPS to Compute Distance

The flagship example checks whether `(1, 2, 3) mm` in LPS and `(-1, -2, 3) mm` in RAS represent the same location. `Affine::<Ras, Lps>::flip_xy() * other` negates the x and y coordinates of the RAS point while preserving z. The distance between the transformed point and the LPS point is `0 mm`. For the opposite direction, use `Affine::<Lps, Ras>::flip_xy()`. [Example source](../examples/prototype.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/prototype.sal
"$salus" build -o "$workdir/prototype" examples/prototype.sal
"$workdir/prototype"
```

Both runs print `1 g`, `0 mm`, and `accepted`, one per line. `Point3::<Ras>::new(x, y, z)` takes `f64[mm]` for each axis. Convert `cm` values with `1[cm] as f64[mm]`. Passing `cm` directly to the constructor emits `E_UNIT`, and calling `.distance()` on points in different coordinate spaces emits `E_SPACE` with the source location. Coordinate spaces are preserved when points are stored in arrays or structs or passed to functions and tasks.

Import the two standard coordinate spaces with `import med.geometry.{Lps, Ras};`. Qualified names and aliases from selective imports or re-exports refer to the same standard coordinate spaces, and unqualified built-in `Lps` and `Ras` in older code remain compatible with the corresponding types. `flip_xy()` is used between these two standard coordinate spaces. Custom marker types declared such as `struct Scanner;` can also parameterize millimeter points `Point3<Scanner>`. When declared inside a block, the name is visible from its declaration to the end of the block, shadowing outer names. Points passed out of the block retain their type, and formatted output appends the declaring module, name, line, and column. [Standard coordinate space imports and Section 6.6 comparison](prereg/p1a-doc-typecheck.md#standard-coordinate-system-imports-and-original-66-comparison) · [Checking and executing block-local coordinate spaces](prereg/p1a-doc-typecheck.md#block-local-coordinate-systems)

All three executors compute each axis difference in `f64` and round the Euclidean distance of those three values to the nearest `f64[mm]`, breaking exact ties to even (last significand bit 0). If any axis difference or the rounded distance overflows finite `f64`, `E_RUNTIME` is reported at the `distance` call. [Distance verification record](prereg/g2-coverage.md#2026-11-19-coordinate-transforms-and-distance-rounding)

## Computing Absolute Temperatures and Temperature Differences

Write Celsius values as `20[Cel]` and Fahrenheit values as `68[[degF]]`—the inner brackets in Fahrenheit are part of the UCUM symbol. Subtracting two Celsius values yields a difference in `K`; subtracting two Fahrenheit values yields `[degR]`. To subtract values in different units, convert them to the same scale first.

```sh
compiler/prototype/build/salus run examples/temperature.sal
```

The example adds `5 K` to `20 °C` and prints `25 Cel`, `77 [degF]`, `5 K`, and `0 Cel`. Opening `salus repl --engine native examples/temperature.sal` and running `main()` gives the same output. Adding two absolute temperatures or writing `5[K] as f64[Cel]` produces `E_UNIT`. When you know a kelvin value represents an absolute temperature, use `Cel::from_absolute(value)` or `DegF::from_absolute(value)`; distinguishing absolute temperatures from temperature differences for a kelvin input is the caller's responsibility. [Runnable example](../examples/temperature.sal) · [Conversion and rounding verification](prereg/m1-unit-oracle.md#temperature-conversions-and-rounding)

## Reproducing Unit Conversions and Native Memory Checks

Run the commands below on macOS or Linux. The first line builds the compiler and the sanitizer-instrumented C++ runtime. If using a different Clang, set `SALUS_CLANGXX` to its path so the same tool is used for building and measurement.

```sh
make -C compiler/prototype all sanitized-runtime
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/g2-coverage/measure.py --sanitize-native
```

In the second command's JSON, `passed` is the number of cases passing both expectations and cross-engine comparison, and `engine_passed` is the count satisfying the oracle on MIR and native respectively. To reproduce a single case, pass `--case atom:mg:g` or `--case small-factor-limit` to the same command: the former converts 1 mg to g, and the latter checks the `E_UNIT` diagnostic for the precision limit. [Oracle and judgment criteria](prereg/m1-unit-oracle.md)

The third command builds native programs for the 16 cases using `salus build --sanitize-native`. In the report, `address` in `native_sanitizers.llvm` indicates ASan applied to memory accesses in generated LLVM code, and `native_sanitizers.runtime` lists `address` and `undefined` applied to the C++ runtime. The measurer verifies instrumentation symbols in the runtime with `nm` and records the archive hash in `native_runtime_sha256`. Regular builds have both sanitizer lists empty. If you changed `BUILD_DIR`, also build `sanitized-runtime` in that directory and pass the compiler path via `--salus`. [G2 measurement tool](../review/g2-coverage/measure.py)

To check a single example, run the following, which reads two elements from an array and prints `5 mg` and `9 mg`:

```sh
salus_dir=$(mktemp -d)
compiler/prototype/build/salus build --sanitize-native -o "$salus_dir/arrays" examples/arrays.sal
"$salus_dir/arrays"
```

## Fixing a Unit Error in Your First File

Create a path to save a practice file, and run the subsequent commands in the same terminal:

```sh
salus_work=$(mktemp -d)
printf '%s\n' "$salus_work/mass.sal"
```

Paste the code below into your editor and save it at the printed path:

```salus
module mass;
import std.io;

export fn main() {
    let total = 250.0[mg] + (0.75[g] as f64[mg]); // Convert right operand to mg before adding.
    io::println(total as f64[g]);
}
```

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

The output is `1 g`. The right-hand side converted `0.75[g]` to 750 mg before adding, and the sum was converted back to grams for printing.

Now change the addition in your editor to `let total = 250.0[mg] + 0.75[g];`, save, and run:

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
echo "$?"
```

The first command emits `mass.sal:5:27: [E_UNIT]`, and the second prints exit code `1`. Even when adding two masses, the prototype requires matching unit annotations on both sides. Restore the right-hand operand to `(0.75[g] as f64[mg])`, save, and run the command below to get `1 g` again:

```sh
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

## Computing with Signed 32-Bit Integers

Using `i32` annotations or unconstrained integer literals evaluates decimal integer literals and arithmetic in integer mode. The program below can be run directly from the repository. [Integer example](../examples/integers.sal)

```salus
module integers;
fn half(n: i32) -> i32 { n / 2 }
fn main() {
    io::println(half(-7));
    io::println(-7.0 / 2.0); // Decimal literals evaluate as f64 and print -3.5.
    let n: i32 = 10;
    io::println((7 / 2) + n);
}
```

Running `compiler/prototype/build/salus run examples/integers.sal` prints `-3`, `-3.5`, and `13` in order. Integer division truncates toward zero. Unconstrained bare integer literals default to `i32`, while literals with a decimal point or exponent evaluate as `f64`.

When one operand is already `i32`, an integer literal expression on the other side adopts the same type, so `(7 / 2) + n` after `let n: i32 = 10;` yields `13`. `n as f64` preserves the value exactly, and `n as f64[mg]` attaches `mg` to it. Assigning a literal with a decimal point or exponent, or an already-`f64` binding, to `i32` emits `E_TYPE`.

`i32` ranges from −2,147,483,648 to 2,147,483,647. Out-of-range integer literals are rejected by `check`. Overflow or division by zero on valid operands stops in `run` with `E_RUNTIME` at the operator. The case below passes `check` and, when run, prints `first` and `second` followed by an error at line 4, column 18. [Sources and expected results for two integer panics](prereg/g2-coverage.md#prototype-verification-of-two-integer-panic-cases)

```sh
compiler/prototype/build/salus check review/g2-coverage/sources/div-zero.sal
compiler/prototype/build/salus run review/g2-coverage/sources/div-zero.sal
```

## Returning Different Values Conditionally

The condition of `if` must be `bool`. In the example, `sign(n)` prints `then` and returns `1` when `n > 0` is true, and prints `else` and returns `-1` when false. `main` passes 1 and 0 to the same function in turn. [Branching example](../examples/branches.sal)

```sh
compiler/prototype/build/salus check examples/branches.sal
compiler/prototype/build/salus run examples/branches.sal
```

```text
then
return=1
else
return=-1
```

Numbers support `==`, `!=`, `<`, `<=`, `>`, and `>=`. Align units on both sides when comparing quantities—for example, `500[mg] < (1[g] as f64[mg])` evaluates to `true`. Strings and booleans support `==` and `!=`, and `!` negates a condition.

When a branch is used as a value, both continuing paths must produce the same type. Additional conditions can be chained with `else if`. Branches that only print or `return` early may omit `else`. A `let` inside a branch is visible only within that block. Both `check` and VS Code lint check both branches, so unit errors or protected-identifier prints inside `if false` are caught while editing.

### Multiple Conditions and Short-Circuit Evaluation

`a && b` evaluates `b` only if `a` is true; `a || b` evaluates `b` only if `a` is false. Both operands must be `bool`. Precedence decreases in the order `!`, comparisons, `&&`, `||`, so `a || b && c` evaluates as `a || (b && c)`. Types, units, and names in the skipped branch are still checked by `check` and VS Code lint.

In `examples/logic.sal`, `groups > 0 && 12 / groups >= 3` checks whether dividing 12 items yields at least 3 per group, returning `false` immediately when `groups` is 0. Open the example in VS Code and choose **▶ Run Current File** or **Salus: Native Build and Run**, or verify from the CLI: [Runnable example](../examples/logic.sal)

```sh
compiler/prototype/build/salus run examples/logic.sal
compiler/prototype/build/salus run --engine mir examples/logic.sal
compiler/prototype/build/salus build -o /tmp/salus-logic examples/logic.sal
/tmp/salus-logic
```

All three execution modes print `false`, `true`, `false`. The same expression works in VS Code conditional breakpoints: setting `groups != 0 && 12 / groups >= 3` on line 6 and pressing **F5** stops on the call where `groups` is 3.

## Classifying Queue States with `match`

`queue_state(count, paused)` handles negative numbers and 0 first, then checks whether the queue is paused for values between 1 and 8. `queue_state(8, true)` returns `paused`; passing `false` with the same count selects the next pattern `1..=4 | 8` and returns `ready`. [Full example and boundary tests](../examples/match.sal)

```sh
compiler/prototype/build/salus run examples/match.sal
compiler/prototype/build/salus run --engine mir examples/match.sal
compiler/prototype/build/salus build -o /tmp/salus-match-queue examples/match.sal
/tmp/salus-match-queue
compiler/prototype/build/salus test --engines=both examples/match.sal
```

`match` evaluates its scrutinee once. It checks patterns top to bottom, evaluating an `if` guard only when its pattern matches; if the guard is true (or absent), it returns that arm's expression. `a..b` excludes the end value, while `a..=b` includes both endpoints. Alternatives joined by `|` must bind the same names with the same types. `_` and identifier patterns like `other` match all values, with identifier patterns binding the entire value in that arm's guard and body. `bool` is exhausted by covering `true` and `false`, and `i32` can be exhausted using ranges alone.

Removing the final `_ => "waiting",` from the example makes `E_MATCH` report the first unhandled value `5`. Guarded ranges must be covered again for when the guard is false. Adding arms after all values are already covered also produces `E_MATCH`. In VS Code, typing `sal-match` inserts a snippet covering both booleans.

## Classifying Responses with String Patterns

String patterns compare a `str` value against quoted codes. In the example, `route` selects response records with `let "REPLY" = … else { … };` and handles empty fields with `if let "" = code`. In the subsequent `match`, `"BUSY" | "대기" if retry` <!-- doccheck-allow: hangul --> is chosen when retry is enabled; if the guard is false, the next arm matching the same codes returns `hold`. [Runnable example](../examples/string_patterns.sal)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/string_patterns.sal
compiler/prototype/build/salus test --engines=both examples/string_patterns.sal
```

The first run prints `accepted`, `retry`, `hold`, `unknown`, `empty`, `skipped`, one per line. Opening `salus repl --engine native examples/string_patterns.sal` and running `main()` produces the same output. Patterns compare UTF-8 bytes after escape interpretation: `"A"` and `"\u{41}"` are the same pattern, whereas `"ACK"` and `"ack"` are distinct. Hangul, empty strings, and embedded `\0` follow the same rules.

Inputs other than listed codes are handled by an unguarded `_` arm. Removing the final arm causes both CLI and VS Code to report `E_MATCH`. Reusing an already-covered literal in a later independent arm also emits `E_MATCH`. Matching `Phi` or `PatientId` against a literal pattern produces `E_PHI`.

## Extracting Enum Variants and Fields

Use `enum` when a single job can be in one of several states, each carrying different data. [Runnable example](../examples/enum.sal)

| State | Constructing a value | Extracting values in a branch |
|---|---|---|
| Idle | `Job::Idle` | `Job::Idle => "idle"` |
| Queued | `Job::Queued(3)` | `Job::Queued(count)` binds `count` to 3. |
| Held | `Job::Held { count: 7, retry: true }` | `Job::Held { retry: again, .. } if again` reads the retry flag. |

Tuple variants extract values by position, and struct variants extract them by field name. In the latter, `{ count }` is shorthand for `{ count: count }`, and `..` skips remaining fields; use `_` to skip a single slot. Patterns joined by `|` must provide the same names with the same types to share a guard and body.

`match job` takes ownership of the enum value. Guards borrow the bound whole value or fields for reading. If a guard is false, the next arm inspects the original value, and the selected arm's body may move owned values. Bound names are visible only within that arm's guard and body. Unguarded arms must cover every combination of variants and payloads—for example, covering only `Envelope::Pair(Flag::On, Flag::On)` and `Envelope::Pair(Flag::Off, Flag::Off)` leaves mismatched pairs unhandled. When complex combinations hit the checker limit, it reports `cannot prove match covers …`; add an unguarded `_` or whole-value binding to cover remaining values.

Nested variant patterns work in both tuple and named fields: `Envelope::Data { item: Reply::Queued(count), .. }` binds `count` when the inner variant also matches. The same syntax works in `match`, `if let`, `let`, `while let`, and `for`. Inner patterns accept qualified enum variants, bindings, `_`, `true`/`false`, signed `i32` literals and `..`/`..=` ranges, string literals, and `task::Priority` constants—for instance, `Envelope::Data { item: Reply::Queued(1..=3), .. }` matches only when the queued value is 1 through 3. Because strings are compared as unescaped UTF-8 bytes, a finite list of literals cannot exhaust all strings. Variant patterns can be nested up to 200 levels along a single path. `|` connects whole patterns. Generic user enums (such as `enum Either<L, R>`) are also supported; see [Language Tour](guide/language.md#enums-and-match).

```sh
compiler/prototype/build/salus run examples/enum.sal
compiler/prototype/build/salus run --engine mir examples/enum.sal
compiler/prototype/build/salus build -o /tmp/salus-enum-queue examples/enum.sal
/tmp/salus-enum-queue
compiler/prototype/build/salus test --engines=both examples/enum.sal
```

All three execution modes print `idle`, `queued 3`, `retry`, and `held 7` in order. In VS Code, setting a breakpoint on `Job::Queued(count)` at line 13 and pressing **F5** shows `count = 3` in the **Variables** pane. Pressing **Go to Definition** on `Queued` in `Job::Queued(3)` jumps to its declaration.

## Binding Variables When a Pattern Matches

`if let` runs its block only when the pattern matches, and fields extracted in the pattern are available inside the success block. `let pattern = value else { … };` passes bindings to subsequent statements in the same block when the pattern matches. Every path through the `else` block must exit before reaching the next statement: functions may use `return` or panic, and loops may also use `continue` or `break`. For example, `assert(false);` always panics, whereas `assert(flag);` continues when `flag` is true. Irrefutable patterns covering all values may omit `else`. [Runnable example](../examples/pattern_bindings.sal)

In the example, `status` extracts the same-typed value from `Queued(count)` and `Retry { count }` under the name `count`, returning `"idle"` immediately on `Idle`. The next `if let` checks the inclusive range 1 through 3 and 0 in turn. Deleting `return` on line 11 to leave only `"idle";` allows falling through after failure and produces `E_MATCH`.

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/pattern_bindings.sal
compiler/prototype/build/salus test --engines=both examples/pattern_bindings.sal
```

The first run prints `idle`, `ready 2`, `empty`, and `review` in order. The last command runs both tests across AST, MIR, and native and compares them. In VS Code, setting a breakpoint on line 13 with condition `count == 2` skips the queued item and stops on the second call.

The right-hand expression of a pattern binding is evaluated once. If the pattern fails to match, any temporary owned value produced by that expression is dropped before entering `else`. A matching `let` moves selected fields into subsequent statements and drops remaining fields. `let _ = value;` discards the whole value without introducing a name and drops the resource at the end of that statement. Wrap right-hand expressions ending in `}`—struct literals, `if`, and `match`—in parentheses, e.g., `let Entry::Retry { count } = (Entry::Retry { count: 2 }) else { return; };`.

## Processing Multiple Lines of Input with `while`

`while condition { … }` evaluates its `bool` condition before each iteration of the body. `while let pattern = expr { … }` evaluates `expr` once per iteration and repeats while the pattern matches; variables bound by the pattern are usable in that iteration's body. `continue` jumps back to the innermost loop's condition, and `break` moves to the statement following that loop. [Full example](../examples/loops.sal)

In the example, `read_record()` returns `Record::Line` with an empty field on a blank line and `Record::End` at EOF to end the loop. The commands below feed the same input to both interpreters and the native executable:

```sh
make -C compiler/prototype
printf 'ACK\r\n\nBUSY\nSTOP\nOK\n' > /tmp/salus-replies.txt
compiler/prototype/build/salus run --input /tmp/salus-replies.txt examples/loops.sal
compiler/prototype/build/salus run --engine mir --input /tmp/salus-replies.txt examples/loops.sal
compiler/prototype/build/salus build -o /tmp/salus-while examples/loops.sal
/tmp/salus-while < /tmp/salus-replies.txt
```

Task-free executables without recording flags (`--record`, `--embed-input`) do not parse arguments and read from stdin as before, so supply the input file via redirection. All three runs print `accepted`, `retry`, and `done`; `STOP` terminates the loop before reaching the final `OK`. In VS Code, setting a breakpoint on line 25 and pressing **F5** skips the blank line and stops on the record to classify. Pressing **F12** on `code` at line 25 jumps to the binding on line 18.

Consuming a move-only value created before a loop on every iteration allows re-moving on the next iteration and produces `E_MOVE`—you can see this by moving `let record = read_record();` before the loop and changing the header to `while let Record::Line(code) = record`. Either produce a fresh value each iteration or exit via `break`/`return` on paths that move the value. Bound resources and local variables are dropped when leaving each iteration; unused payloads are dropped before entering the body.

## Aggregating Batch Latencies with `var`

`examples/batch_latency.sal` sums 100, 240, 50, and 210 ms and counts responses of 200 ms or more. Declaring `var total = 0[ms];` and executing `total += elapsed;` preserves `ms` as the sum's unit. Integer counters are declared as `var slow: i32 = 0;`. [Example source](../examples/batch_latency.sal)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/batch_latency.sal
compiler/prototype/build/salus run --engine mir examples/batch_latency.sal
compiler/prototype/build/salus build -o /tmp/salus-batch-latency examples/batch_latency.sal
/tmp/salus-batch-latency
compiler/prototype/build/salus test --engines=both examples/batch_latency.sal
```

Each run prints `total 600 ms, slow 2`. In VS Code, changing `var slow` to `let slow` flags `slow += 1` with immutable-binding error `E_TYPE`. Restoring the declaration and changing `total += elapsed` to `total += 1[kg]` flags the line adding mass to time with `E_UNIT`. Setting a breakpoint on `slow += 1` and pressing **F5** shows local variable `slow` equal to `1` on the second stop.

The prototype supports `=`, `+=`, `-=`, `*=`, and `/=` on initialized local names. Compound arithmetic assignments read the left-hand value first, evaluate the right-hand side once, and store the result. Plain assignment finishes evaluating the right-hand side before dropping the previous value. Even if an owned struct was already moved, assigning a new value to the whole name makes it usable again. Pattern declarations such as `var Entry::Row(item) = entry else { return; };` allow mutating the extracted name on success. Assignment expressions have type `void`. Mutable struct fields and fixed-size array elements support direct assignment. An indexed write evaluates the index once and rejects overlapping mutable borrows during evaluation.

### Iterating Over Fixed-Length Arrays with `for`

`for elapsed in samples` evaluates the array expression once and reads elements sequentially from the first element. In the example above, `elapsed` has type `f64[ms]`. If the array is empty, the body does not execute. `continue` advances to the next element and `break` exits the nearest enclosing loop.

For arrays of copyable elements, assigning a new array to the original variable during iteration still finishes iterating over the initially evaluated array. For arrays of move-only elements (such as structs with destructors), the loop takes ownership of the array, so reusing the array outside the body produces `E_MOVE`. On early exit, unconsumed elements are dropped from the back of the array forward. Enum patterns in `for` must cover all variants; use `if let` in the body to filter a specific variant. [Iteration and resource-release tests across all three engines](../tests/g2/test_engines.py)

In VS Code, type `sal-for` to fill in the element and array names. Setting a breakpoint on `total += elapsed;` lets you inspect the value and unit on each iteration. Measured with the same formatter, the batch example shrank from 40 lines / 935 bytes to 37 lines / 848 bytes, and the CPU tile example shrank from 40 lines / 1,196 bytes to 38 lines / 1,139 bytes. Accumulator types and execution outputs before and after the change are identical in both examples. [CPU tile example](../examples/cpu_jobs.sal)

### Splitting Work with Integer Ranges

Use `for i in 0..jobs` for fixed-count work. `0..3` yields 0, 1, 2, while `0..=3` also includes 3. Use `_` when the index is not needed. Saving the code below as `ranges.sal` and running `compiler/prototype/build/salus run ranges.sal` prints `12`:

```salus
module ranges;

fn sum(rows: Range<i32>) -> i32 {
    var total: i32 = 0;
    for row in rows { total += row; }
    total
}

fn main() {
    let rows = 0..=3; // Inclusive upper bound 3 sums to 6 in a single pass.
    io::println(sum(rows) + sum(rows));
}
```

Both endpoints are evaluated once from left to right in `i32` context. If start exceeds end, the body executes 0 times. `3..3` is empty, while `3..=3` executes once; `2147483647..=2147483647` also executes once and terminates cleanly. In the REPL, `:type 0..3` displays `Range<i32>`. In VS Code, insert a range loop with `sal-for-range` and inspect the range and current index at breakpoints.

In the image tile example, `let batches = 0..jobs;` is used for both submission and collection. Each job receives its row range and width by value. `priority(i)` assigns the job's priority class, and `s.join_next().await` collects results in submission order. Regardless of worker count, the two images always output 50,918 and 1,632,440, respectively. Compare direct computation against 16-job and 128-job runs for both images with: [Runnable source](../review/thread-pool/tile_jobs.sal) · [Verification script](../review/thread-pool/measure_salus.py)

```sh
python3 -IB review/thread-pool/measure_salus.py --repeat 1
```

## Viewing Multiple Diagnostics at Once

Passing a positive integer to `check --max-errors N` continues checking from recoverable points and writes up to N diagnostics to stderr. Plain `check` stops at the first error. Clean files exit with code 0 and no output, source diagnostics exit with 1, and invalid options exit with 2. Combine with `--library` for function-only libraries. [Live checking while editing in VS Code](../editors/vscode/README.md#checking-errors-while-editing)

The command below pipes a modified copy of the example to stdin to verify `E_SYNTAX` at line 30, column 17 and line 31, column 19. In the original example, `fib_pair` computes the previous two terms in a single recursive call; `fib`'s input contract is 0 through 46 because the 47th term overflows the prototype's signed 32-bit integer range. [Example and boundary tests](../examples/fibonacci.sal)

```sh
make -C compiler/prototype
sed -e 's/let small = fib(10);/let small = ;/' \
    -e 's/let largest = fib(46);/let largest = ;/' examples/fibonacci.sal |
  compiler/prototype/build/salus check --max-errors 50 --stdin fibonacci.sal
compiler/prototype/build/salus test --engines=both examples/fibonacci.sal
```

Fixing syntax errors first reveals per-function static errors on the next check. When subsequent token boundaries cannot be determined (such as unterminated strings or comments), diagnostics up to that point are emitted.

## Attaching Contracts to Functions

Write preconditions `pre(condition)` and postconditions `post(result_name: condition)` after the function signature. `result_name` is visible only inside that `post` clause; if you do not need to reference the return value, write `post(condition)`. Inside the body, `assert(condition)` checks a condition at that point. All three conditions must have type `bool`. Calling a function that performs output inside a condition expression—even indirectly—is a static error. [Runnable contract example](../examples/contracts.sal)

```sh
compiler/prototype/build/salus run examples/contracts.sal
compiler/prototype/build/salus run review/g2-coverage/sources/precondition.sal
compiler/prototype/build/salus run review/g2-coverage/sources/postcondition.sal
```

The first program prints `4`. The second passes 0 to the function and terminates with `E_RUNTIME` before entering the body. The third prints `body` and raises `E_RUNTIME` at the moment it attempts to return 0. Both explicit `return` statements and implicit trailing-expression returns check `post`. `check` and VS Code lint verify condition types and side effects before execution.

## Reading Elements from Fixed-Length Arrays

`[f64[mg]; 2]` is the type of an array holding two masses, and `[5[mg], 9[mg]]` is a value of that type. `samples.len()` returns the length as `i32`. The first element is at index 0 and the last is at `samples.len() - 1`. Indexing preserves units, coordinate spaces, and protection types. [Array example](../examples/arrays.sal)

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/arrays.sal
"$salus" build -o "$workdir/arrays" examples/arrays.sal
"$workdir/arrays"
```

Both runs print `5 mg` and `9 mg`, one per line. Check bounds-error locations and output order with the following example:

```sh
src=review/g2-coverage/sources/out-of-bounds.sal
"$salus" check "$src"
"$salus" run --engine mir --trace-mir "$src"
"$salus" build --trace-mir -o "$workdir/bounds" "$src"
"$workdir/bounds"
```

`check` succeeds. At runtime, index 2 is past the end of the length-2 array. Both runs print `before`, then emit `hit panic.index 5:11` and `E_RUNTIME`, exiting with code 1. Line 5, column 11 is the opening bracket of `values[index]`. Negative indices produce the same error. Typing `samples[true]` in VS Code triggers a pre-save lint index-type error.

Fill an array with a repeated value using `let zeros: [i32; 3] = [0; 3];`. The repeat initializer expression is evaluated once even when the length is 0. An empty literal `[]` can be used where the element type is known, such as `let empty: [i32; 0] = [];`. In the prototype, array lengths are decimal integer literals from 0 to 2,147,483,647.

Functions taking or returning arrays of dimensionless quantities declare the element type as `f64[1]`—for example, a parameter accepting `[0.25[1]]` has type `[f64[1]; 1]`. Converting an element to percent inside the function yields `25 %`.

## Verifying Struct Ownership and Drop Order

Declaring `~Guard() { trace::audit(self.label); }` inside `struct Guard` lets you observe each guard's label when it is dropped. `let owner = hand_off(first);` transfers ownership of the guard into the function and stores the returned value in `owner`. Changing `io::println(owner.label)` to `io::println(first.label)` causes `check` and VS Code lint to report `E_MOVE` on the already-moved name. [Runnable example](../examples/guards.sal)

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/guards.sal 2>&1
"$salus" build -o "$workdir/guards" examples/guards.sal
"$workdir/guards" 2>&1
```

```text
first
audit:first
audit:second
done
```

Inside the inner block, `owner` is created after `second`. On leaving the block, the first guard held by `owner` drops first, followed by `second`. The outer `first`, whose ownership was already transferred, is not dropped again. `trace::audit` is a built-in function for observing execution order in the prototype: it takes a plain string and writes one line prefixed with `audit:` to stderr, and passing a protected patient identifier triggers `E_PHI` during static checking. `2>&1` above shows stdout and audits in occurrence order.

Verify the assertion-failure unwinding path with the commands below. `check` succeeds with no output. Both engines print `body`, emit `hit panic.assert 13:9`, and run destructors in inner-then-outer guard order. Line 11, column 21 and line 9, column 17 next to `mir.drop.unwind` are where each guard was created. The final line reports `E_RUNTIME` at the original assertion site with exit code 1. Running `drop-normal.sal` the same way marks drop sites as `mir.drop.normal`. [Panic example](../review/g2-coverage/sources/unwind-assert.sal) · [Normal exit example](../review/g2-coverage/sources/drop-normal.sal)

```sh
src=review/g2-coverage/sources/unwind-assert.sal
"$salus" check "$src"
"$salus" run --engine mir --trace-mir "$src" 2>&1
"$salus" build --trace-mir -o "$workdir/unwind" "$src"
"$workdir/unwind" 2>&1
```

Struct literals initialize named fields in source order; if initialization fails partway through, values created so far are dropped in reverse order. A completed struct runs its own destructor first, then drops owned fields in reverse declaration order. Guards inside fields of a struct with a destructor or elements of an array can be read in place, or the owning struct/array can be moved as a whole.

## Verifying Channel Receive Order

In the channel example, the parent creates an empty channel of capacity 1 and has a child send `7`. `ch.send(value).await` waits until buffer space is available, and `ch.recv().await` waits until a value is available. `task::scope(...).await` does not proceed to the next statement until all children finish. [Runnable source](../examples/channel.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" check examples/channel.sal
"$salus" run --engine mir --schedule sender-first --trace-tasks examples/channel.sal
"$salus" run --engine mir --schedule receiver-first --trace-tasks examples/channel.sal
"$salus" build --trace-tasks --trace-mir -o "$workdir/channel" examples/channel.sal
"$workdir/channel" --schedule sender-first
"$workdir/channel" --schedule receiver-first
```

Every run writes `7` once to stdout. On stderr, `task=0` is the parent and `task=1` is the child. A native executable can be built once and run with different `--schedule` orders at runtime; omitting the flag uses the build-time schedule (default `receiver-first`). In the example built with `--trace-mir`, the execution point of `ch.recv()` at line 11, column 27 also appears.

| Schedule | Parent (`task=0`)'s first receive | Order observed in trace |
|---|---|---|
| `sender-first` | `await-ready op=receive` | Child sends and finishes, then parent receives. |
| `receiver-first` | `await-suspend op=receive` | Parent waits; child sends and wakes parent to receive. |

Under the default `receiver-first`, the parent continues running after spawning a child. Under `sender-first`, the child gets a turn immediately upon creation. Both names follow their roles in the example above and govern turn order between parent and child in all programs. If all tasks are waiting and none can be woken, `run` terminates with `E_RUNTIME` at the wait location.

Currently the channel type is `Channel<i32>` with a positive `i32` capacity. An `async fn` call is either executed with `.await` or passed directly to a scope's `.spawn(...)`. `.spawn(...)` accepts functions returning `void` with copyable arguments. The scope parameter is used inside its body to spawn children. To return early from the enclosing function, place `return` after the scope's `.await`. [Syntax design](02-syntax.md#210-async-and-structured-concurrency)

## Checking CPU Job Priorities and Results

Even the same compute function can be given different priorities per call: `s.spawn_parallel(tile_total(tile), task::Priority::High)` submits this tile at high priority. Omitting the second argument defaults to `Normal`, and background work can specify `task::Priority::Low`. Variables or function return values of type `task::Priority` can also be passed. [Tile sum example](../examples/cpu_jobs.sal)

In one scope, the example spawns a task via `s.spawn` to send a value over a channel, submits a tile summing to 10 as `Low`, and submits a tile summing to 100 as `High`. Under the default schedule, both jobs are ready when the parent begins waiting on the channel. Run from the repository root:

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
"$salus" run --trace-tasks examples/cpu_jobs.sal
"$salus" run --engine mir --trace-tasks examples/cpu_jobs.sal
"$salus" test --engines=both examples/cpu_jobs.sal
```

On stderr, `task=3 job-start priority=High` appears before `task=2 job-start priority=Low`. Meanwhile, calling `s.join_next().await` twice collects results in submission order (`collect child=2`, `collect child=3`). Adding 5 received from the channel prints `tiles 10, 100, adjusted 115` to stdout. In VS Code, open the example and press **Ctrl+F5** to run. [Running and building in the editor](../editors/vscode/README.md#running-and-building-in-the-editor)

- **Which job starts first.** The scheduler picks the waiting CPU job with the highest effective priority, breaking ties by earliest submission. Every time 8 other CPU jobs start, each waiting job's effective priority rises by one level up to `High`. Once started, a job runs to completion.
- **What constitutes a job.** A job is a synchronous function returning `i32`. Arguments are evaluated once at submission. Value types and fixed-length arrays of them may be passed; strings are passed by value as `str`. Capturing borrowed parameters `&str`, move-only structs/enums, or shared channels/atomic cells produces a static diagnostic. The same external-effect restrictions apply to helpers and destructors called by the job. Channel waits and output belong in the parent or `s.spawn` tasks.
- **When results are collected.** `s.join_next().await` waits for the first uncollected job in that scope. Each scope allows up to 256 uncollected jobs; collecting when empty or submitting past the limit raises `E_RUNTIME` at the call site. A scope still waits for children to finish even without collection calls, and a failing job's panic is reported at its original location.

AST and MIR execute jobs one at a time under this policy. Normal native execution assigns jobs to idle workers using the same priority rules. [Reference policy for job priorities](prereg/thread-pool-jobs.md#reference-policy-for-job-priorities)

### Running Jobs on the Native Worker Pool

Build the tile program above as-is. Normally you do not need to specify a worker count: when assigning the first CPU job, the runtime starts 1–4 workers capped by the host's reported concurrency and joins them on program exit.

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" build --trace-tasks -o "$workdir/tiles" examples/cpu_jobs.sal
"$workdir/tiles"
"$workdir/tiles" --job-workers 4 --job-stats
"$workdir/tiles" --job-workers 0
```

All three runs print `tiles 10, 100, adjusted 115` to stdout. `--job-workers auto` selects automatically, `0` uses reference execution, and `1`–`64` fixes the worker count. `job-start` in `--trace-tasks` shows each job's turn in the reference schedule; actual computation across cores may overlap. The scheduler commits each job's result or panic on its turn, and the scope returns results in submission order. A saved `--schedule-path` uses reference execution by default, and passing `--job-workers 4` replays the same path on the pool. Per-instruction MIR tracing (`--trace-mir`) runs with 0 workers.

`--job-stats` writes per-job `job-sample` and aggregate `job-pool` lines to stderr. `wait-ns` is the time from submission to when a worker starts computing, and `peak-active` is the maximum number of workers computing simultaneously. Two very short jobs may both be completed by a single worker even with four workers available. Verify per-dispatch checks and true overlapping execution with:

```sh
python3 -IB tests/g2/test_engines.py -k native_cpu_pool
python3 -IB review/thread-pool/measure_salus.py --repeat 11
```

Across all scopes combined, the pool allows 256 pending/running jobs and 64 MiB of captured inputs; exceeding either raises `E_RUNTIME` at the submission call. Captured size sums argument slots, actual array storage slots, and string headers/bytes; if multiple jobs share the same input, its size is counted for each job. Large batches can submit jobs in chunks and collect via `join_next` to free capacity. In VS Code, adjust `salus.native.jobWorkers` and enable `salus.native.jobStats` to view the same stats in the run terminal. [Measurements and results by input size](prereg/thread-pool-jobs.md#salus-native-job-measurements)

### Selecting Job Priority Classes per Worker

Assign one worker and two workers respectively to the tile program built above:

```sh
"$workdir/tiles" --job-worker-order Low,High --job-stats
"$workdir/tiles" --job-worker-order High,Normal --job-worker-order Low,Normal --job-stats
```

In the first command, worker 1 claims the pending Low tile first and then processes the High tile. In the second command, worker 1 takes the High tile and worker 2 takes the Low tile. Each worker falls back to its next-preferred class (Normal) when its preferred queue is empty. If new jobs keep arriving in a preferred class, lower-preference jobs may be delayed on that worker. Within the same class, eligible jobs are claimed in submission order. A worker whose assigned queues are all empty waits for new-job notifications. Both commands receive results in submission order and print `tiles 10, 100, adjusted 115`.

Looking at the two lines actually emitted by the first command, `order=1` is attached to the Low tile:

```text
job-claim task=3 worker=1 priority=High order=2
job-claim task=2 worker=1 priority=Low order=1
```

In `job-claim` from `--job-stats`, `worker` is the 1-based physical worker number and `order` is the sequence number in which each job was first claimed. Because each line is printed when the scheduler finalizes the job, compare them by `order`. `job-start` in `--trace-tasks` and starvation promotion follow the reference schedule in which the program commits results and panics. If a speculatively started pure computation occupies a worker needed by the currently required job, the runtime may suspend that computation and pick another job under the same selection rules; suspended computations re-run with the same inputs. [Execution order and verification cases](prereg/thread-pool-jobs.md#per-worker-assignment-in-salus)

Each `--job-worker-order` defines one worker, up to 64. Each list contains the priority classes that worker handles (`High`, `Normal`, `Low`), each at most once and without spaces. If `--job-workers` is omitted or set to `auto`, the worker count equals the number of lists; if a numeric count is given, it must match the number of lists. Submitting a job whose class no worker accepts reports `E_RUNTIME` at that `spawn_parallel` call. Because jobs without an explicit priority default to `Normal`, include `Normal` in at least one list when using them.

In VS Code, adding `"salus.native.workerPriorities": [["High", "Normal"], ["Low", "Normal"]]` to settings JSON assigns workers in the same order as the second command. Enabling `salus.native.jobStats` and running natively displays each job's claiming worker and claim sequence in the terminal's `job-claim` lines. [Extension execution guide](../editors/vscode/README.md)

When choosing batch sizes for real decoding, you can compare batch time and per-class start latency between submitting JPEG-LS frames one by one versus in batches of eight. The review document provides the public compressed images, original pixels, and run commands together. [JPEG-LS frame decoding comparison](prereg/thread-pool-jobs.md#jpeg-ls-frame-decoding-comparison)

### Processing Large Inputs with a Bounded Number of Jobs

Submitting a 257th job in a scope before collecting results triggers a limit error. The streaming example tracks submitted-but-uncollected jobs in `outstanding`. Once the eighth slot fills, it prints the earliest submitted job's result via `s.join_next().await`, and the next input line takes the freed slot. At EOF, it drains remaining results in order. If input arrives slowly, the first result waits until 8 lines arrive or EOF is reached; changing `window` to 1 reads one line and prints its result each time. [Runnable source](../examples/windowed_jobs.sal)

The input format is `kind|payload`: `urgent` submits as High, `batch` as Low, and everything else as Normal. Each job returns the UTF-8 byte count of the second field. The example below prints `3`, `6`, and `1` in order; the final line need not end with a newline:

```sh
make -C compiler/prototype
workdir=$(mktemp -d)
compiler/prototype/build/salus build -o "$workdir/stream" examples/windowed_jobs.sal
# doccheck-allow: hangul
printf 'batch|ABC\nurgent|한글\nnormal|Z' |
  "$workdir/stream" --job-worker-order High,Normal --job-worker-order Low,Normal
python3 -IB tests/g2/test_engines.py -k windowed_stream
```

The `windowed-cpu-jobs` case in default verification (`python3 -IB tools/verify.py`) checks that the ninth job is submitted only after collecting the first result. The engine test above runs empty input and 7, 8, 9, and 519 lines to verify that uncollected results never exceed 8 and that sending 8 lines while keeping input open produces the first result. The 8 in the example is the number of in-flight jobs; worker count is configured separately at runtime. Programs sending large strings or arrays must also size their in-flight inputs within the pool's 64 MiB total capture limit. [Cross-engine comparison tests](../tests/g2/test_engines.py)

When comparing code size reduced by AI, format both versions with the same formatter. On this example, `wc -lc` shows 39 lines / 1,115 bytes for the previous version versus 37 lines / 1,045 bytes for the current version. `window` and `outstanding`, which need integer checking, are declared as `i32`. Window size, result order, and wait positions can be verified with the engine test above. [Syntax criteria for authoring with AI](02-syntax.md#is-the-syntax-familiar-to-c-developers)

```sh
git show 0c447df:examples/windowed_jobs.sal | compiler/prototype/build/salus fmt --stdin | wc -lc
compiler/prototype/build/salus fmt examples/windowed_jobs.sal | wc -lc
```

Feeding 257 records of 272 KiB each to the same executable writes 257 lines of `278528` to `results`. `peak-capture-bytes` in the final statistics line shows the maximum simultaneous input size held by jobs during execution:

```sh
python3 -c 'for _ in range(257): print("normal|" + "x" * (272 * 1024))' |
  "$workdir/stream" --job-worker-order High,Normal --job-worker-order Low,Normal --job-stats \
  > "$workdir/results" 2> "$workdir/pool.log"
wc -l "$workdir/results"
tail -1 "$workdir/pool.log"
```

## Reproducing Timeouts with the Virtual Clock

`task::timeout_at(3, async |s| { ... }).await` returns `true` if its body and all children spawned within it finish before tick 3. If work remains at tick 3, it cancels that scope, drops child guards, and returns `false`. In the example, the child sleeps until tick 5 while the parent's deadline is tick 3. [Runnable source](../examples/timeout.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir --schedule deadline-first examples/timeout.sal 2>&1
"$salus" build --trace-mir --trace-tasks --trace-result -o "$workdir/timeout" examples/timeout.sal
"$workdir/timeout" --schedule deadline-first 2>&1
```

Running without tracing leaves the two lines below; `2>&1` shows the guard's stderr audit entry and the parent's stdout message in execution order:

```text
audit:drop-child
timeout
```

In the trace, `clock tick=3` is followed by `task.cancel` at line 14, column 21 where the deadline was set. After `mir.drop.normal` and the audit entry for the guard created at line 8, column 17 finish and the child exits, the parent prints `timeout`. Finally, the parent's requested `clock tick=5` appears and execution ends with `result unit`. `time::now()` reads the current tick as `i32`. Values passed to `time::sleep_until(t).await` and `task::timeout_at(t, ...)` are absolute ticks starting from 0 at program launch, and each fresh run resets the clock to 0.

When all runnable tasks are waiting, the scheduler advances the virtual clock to the next deadline or wake time, processing deadline expirations first at the same tick. `deadline-first` is a timeout-verification schedule in which the parent keeps running when spawning a child. Sleeping until a tick already in the past finishes immediately, and a scope whose deadline has already passed returns `false` before running its body. Negative ticks are runtime errors.

## Checking Return Values of Atomic Loads

Create a cell with `AtomicI32::new(0)` and pass handles to two children. The writer calls `cell.store(1)` once, and the reader loads once with `cell.load()` and sends the value to the parent over a channel; `main() -> i32` returns that value. Copying a cell handle shares the same storage. [Runnable source](../examples/atomic.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir --schedule store-first --trace-tasks --trace-result examples/atomic.sal
"$salus" run --engine mir --schedule load-first --trace-tasks --trace-result examples/atomic.sal
"$salus" build --trace-tasks --trace-result -o "$workdir/atomic" examples/atomic.sal
"$workdir/atomic" --schedule store-first
"$workdir/atomic" --schedule load-first
```

| Schedule | Operation order in trace | Final line |
|---|---|---|
| `store-first` | `task=1 seqcst-store` followed by `task=2 seqcst-load` | `result i32:1` |
| `load-first` | `task=2 seqcst-load` followed by `task=1 seqcst-store` | `result i32:0` |

Under both schedules, the parent keeps running after spawning children until it joins them. This example spawns the writer first: `store-first` enqueues new children at the back and `load-first` enqueues them at the front, so different tasks run first despite identical spawn order. Safe atomic operations in the prototype use sequential consistency (SeqCst). [Memory ordering design](03-safety.md)

`--trace-result` writes the result of a non-panicking `main` to stderr (`result unit` for `void`). Both runs of the example exit with code 0 and produce no output when tracing is off.

## Exploring Task Schedules and Reproducing Failures

In `examples/lost_update.sal`, two tasks read the same cell, add 1, and store it back. Each load and store is a SeqCst atomic operation; if both read 0 before either writes, the final value is 1. When the command below discovers this interleaving, it exits with code 1, writing the assertion diagnostic to stderr and a JSON report to stdout. [Example source](../examples/lost_update.sal)

```sh
salus=compiler/prototype/build/salus
"$salus" run --engine mir --explore-schedules examples/lost_update.sal
schedule_path='v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2'
"$salus" debug --schedule-path "$schedule_path" examples/lost_update.sal
```

`failure.schedulePath` in the report is the path above. Entering `panic on`, `c`, `locals` in the debugger confirms `count: i32 = 1`. For normal execution, use `run --engine ast|mir --schedule-path TOKEN`. For native executables, bake a path in with `build --schedule-path TOKEN -o OUTPUT FILE`, or pick a different path at launch with `--schedule-path TOKEN`. [Selecting results in VS Code](../editors/vscode/README.md#finding-schedule-dependent-task-errors)

| Report status | Exit code | How to interpret |
|---|---|---|
| `complete` | 0 | Executed every path in this schedule model for this input. `outcomes` lists counts and one reproduction path per return value. |
| `panic` | 1 | Found the first runtime error. `failure` gives the source location and reproduction path. |
| `limited` | 3 | Unexplored interleavings remain. `runLimit` and `depthLimit` indicate which limit was hit. |

Adjust bounds with `--max-schedules N` (default 256) and `--schedule-depth N` (default 8). For example, `run --explore-schedules --max-schedules 500 --schedule-depth 64 examples/atomic.sal` finds both return values 0 and 1 across 280 paths. Branch points occur whenever multiple tasks are runnable at child spawn, channel/join/virtual-clock waits, or SeqCst loads/stores. Synchronous drops and global panic unwind order are preserved, and virtual time advances only when all runnable tasks are waiting.

Each `TASK/WIDTH` in a path records the chosen task ID and the number of runnable tasks at that point. After all recorded choices are consumed, the lowest ready task ID is chosen. If a choice does not match during execution or the program finishes before consuming the whole path, the runner exits with code 2. Reproducing the same execution requires the same source, input, and schedule model version.

Default program input for exploration and path replay is an empty stream; supply an input file with `--input FILE`. The explorer reads its contents once and feeds them from the start of each run. The same file can be passed to the CLI debugger or a native task executable. Program stdout and audits are discarded during exploration and emitted normally when replaying a single path.

Add `--fingerprint` to exploration to verify that replay uses the exact same source and input. For example, the commands below find the lost update (exiting with code 1), recording `failure.schedulePath` and `fingerprint` in the report:

```sh
"$salus" run --engine mir --explore-schedules --fingerprint examples/lost_update.sal > report.json
schedule_path=$(python3 -c 'import json; print(json.load(open("report.json"))["failure"]["schedulePath"])')
fingerprint=$(python3 -c 'import json; print(json.load(open("report.json"))["fingerprint"])')
"$salus" debug --schedule-path "$schedule_path" --expect-replay "$fingerprint" examples/lost_update.sal
```

The same two options work with `run --engine ast|mir`, `build -o OUTPUT`, and `emit-llvm`. If file input was used, also pass `--input FILE` to the interpreter, debugger, or built executable. If the source changed, execution stops with exit code 2 before checking or building; if the input changed, it stops with exit code 2 before producing program output. Moving files passes verification as long as the bytes match. The full source and fixed input are identified by SHA-256, with the input hash incorporating the source hash. Replaying files that recorded an actual execution is covered in the next section. [Saving results in VS Code](../editors/vscode/README.md#saving-and-reopening-exploration-results)

## Hot-Reloading Function Bodies While Debugging

Save the source below as `trial.sal` and open it with `./compiler/prototype/build/salus debug --record trial.salrec trial.sal`:

```salus
module trial;
fn pick(x: i32) -> i32 {
    let n = x + 0; // Edit this constant to compare the visible body across the current and next calls.
    n
}
fn main() {
    io::println(pick(3));
    io::println(pick(3));
}
```

1. Enter `b 4` then `c` in the debugger. When the first call to `pick` stops, verify `n = 3` with `locals`.
2. In your editor, change `x + 0` to `x + 10` and save. Enter `reload` in the debugger to apply revision 2; `bt` shows that the in-progress first call is still on revision 1.
3. Continue with `c`. After the first call prints `3`, the second call stops at the same breakpoint with `n = 13` in `locals`. Entering `c` one last time prints `13` and exits.

Running `./compiler/prototype/build/salus replay trial.salrec --info` in another terminal shows `replayable` as `false` and one swap point in `reloads`. A debug recording that runs to completion without any reload can be replayed like a normal execution recording. Force-killing the process leaves the file unfinished. [Execution recording and key location](#recording-execution-and-reopening-at-breakpoints)

If struct field order/types, function parameter/return types, or contracts change, the current code keeps running; restart to run a program with changed declarations. When an edited `async` function has a created, running, or queued future, retry `reload` after that future finishes. Queued CPU jobs and their helpers run to completion on the revision checked at submission time. VS Code commands and reload-on-save use the same checker. [VS Code hot reload](../editors/vscode/README.md#hot-reloading-function-bodies-while-debugging)

### Hot-Reloading Function Bodies in Multi-File Programs

Programs importing local modules also hot-reload function bodies in a normal `salus debug` session (via a direct entry source or `.salproj`). The script below creates a project in a new temporary directory with its entry file under `src/`, where two modules share the same function name and local name at the same line and column. After stopping at line 5 of the left module, it edits and saves both modules together and sends `reload`, without modifying repository files:

```sh
SALUS=./compiler/prototype/build/salus
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  cat > "$DEMO/src/ward/$side.sal" <<EOF
module ward.$side;

export fn twice(n: i32) -> i32 {
    let k: i32 = n + n;
    k
}
EOF
done
cat > "$DEMO/src/app.sal" <<'EOF'
module app;
import ward.left;
import ward.right;
fn main() {
    io::println(left::twice(1));
    io::println(right::twice(1));
    io::println(left::twice(2));
    io::println(right::twice(2));
}
EOF
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nbt\nlocals\nc\nlocals\nc\n'
} | "$SALUS" debug "$DEMO/twins.salproj"
```

`reload` responds with `updated function bodies; existing calls keep their revision (revision 2)`. `bt` shows `#0 ward.left::twice at …/src/ward/left.sal:5:5 (frame 2, revision 1)` and `#1 main at …/src/app.sal:5:5 (frame 1, revision 1)`, and `locals` shows `k: i32 = 2`. The paused call finishes with the old body and prints `2`, then `right::twice(1)` prints `100` from the new body. The second stop is `left::twice(2)` on the new revision with `k: i32 = 20`. Stdout is `2`, `100`, `20`, `200`, and exit code is 0.

- **Candidate bundle.** `reload` reads each path in the current revision's file list once from the entry source and module root chosen at session start. On macOS and Linux, only regular files are read; non-regular paths such as FIFOs or device files are treated immediately as unreadable without blocking for a writer (single-source `reload` behaves identically; Windows keeps the previous read behavior and is unverified here). The standard loader follows imports using only those bytes, runs standard checking and debug lowering, builds the source table, and publishes the revision atomically. `.salproj` is not re-read to change the entry file. If all file bytes match, it reports `source is unchanged`.
- **What the new revision inherits.** Active frames, already-constructed structs/enums/arrays, stdin/stdout positions, virtual clock, tasks, and watched `AtomicI32` cell IDs remain intact. Submitted CPU jobs finish with the kernel and helpers of their submission revision. Functions, nominal types, and destructors are keyed by `(defining file, name)`, so identical names in two modules never collide. Locations in terminal `bt`, stop notices, panics, watches, and `--trace-mir` reflect the revision and file executed by that frame.
- **Edits requiring restart.** Per-file rules match single-file reload: changing signatures, units, contracts, `export`, `#[test]`, traceability attributes, field/variant order or types, destructor presence, adding/removing functions, or changing built-in library imports (`std.*`/`med.*`) reports `declarations, contracts or type layout changed; restart required`. Changing an imported file's `module` declaration reports the loader's `edited source failed checking [E_MODULE_NAME] at …/ward/left.sal:1:8`. Body edits that only reorder declarations within the same file are accepted. Adding or removing imported modules, changing the entry source's `module` declaration, or changing file indices (load order), paths, or logical names reports `the linked source files, their module names, imports or load order changed; restart required`.
- **Recovering from errors.** If the entry source disappears, its fingerprint differs from the bytes confirmed by the editor, yielding `source changed while preparing the reload; retry` (stale); `cannot read the edited source` occurs only when neither terminal nor editor could read the entry source. Syntax/type errors report the file and line/column in the new bytes, e.g., `edited source failed checking [E_SYNTAX] at …/src/ward/right.sal:4:21`. Deleting an imported file reports `[E_MODULE_NOT_FOUND]` at its import site, and replacing a file with a special file like a FIFO immediately returns the same response as deletion. If an edited `async` function (in that module) has a live or queued future, it reports `an edited async function has a live or queued future; retry after it finishes` without affecting same-named `async` functions in other modules. On any failure, no co-edited files are applied; execution continues with the original code, breakpoints, and sources so you can fix, save, and `reload` again.
- **Recording and pinned sessions.** `debug --record` hot-reloads under the same rules and records a swap point for each applied revision ([section below](#hot-reloading-function-bodies-in-a-recording-debug-session)). `replay --debug` rejects reload with reason `replay-linked`, and `debug --schedule-path` rejects it with `replay uses a fixed source`. Neither session includes `linkedReload` in `ready`, and editors negotiating only source-list protocol 1 receive the previous `reloaded` statuses (`linked` for pinned paths, `replay-linked` for replay). Rejections never alter recording bytes, events, swap points, or execution results. Single-source hot reload is unchanged, and its recording/replay is covered in the [single-source section](#replaying-multi-revision-and-interrupted-debug-recordings-for-single-source-programs). Multi-revision recordings replay deterministically via the per-revision source store ([section below](#storing-per-revision-sources-and-replaying-multi-revision-recordings)). Hot reload in native executables and edits changing file sets or type layouts are not yet supported.

In VS Code, launch with F5 on the same `.salproj` or entry source and run **Apply Modified Function Bodies**, or save any participating file with `salus.debug.reloadOnSave` enabled. [VS Code hot reload](../editors/vscode/README.md#hot-reloading-function-bodies-while-debugging)

## Recording Execution and Reopening at Breakpoints

From the repository root, record and replay a timeout run once with the commands below. The example cancels the child at virtual tick 3 and prints `timeout`:

```sh
SALUS=./compiler/prototype/build/salus
"$SALUS" run --record timeout.salrec --schedule sender-first examples/timeout.sal
"$SALUS" replay timeout.salrec --info
"$SALUS" replay timeout.salrec --engine mir --trace-tasks
"$SALUS" replay timeout.salrec --debug
```

Entering `continue` in the debugger runs the recorded execution to completion. If you moved the source, pass `--source newpath.sal` (passing a `.salproj` to `--source` opens its `entry`). Passing `--trace-mir` during MIR replay writes the same hit lines to stderr as `run --engine mir --trace-mir`; passing it to an AST replay (`--engine ast` or an AST-recorded file without `--engine`) is a usage error (exit code 2). Before running, the replayer checks the source and input; during execution, it verifies every contested task choice and virtual clock advance; at the end, it verifies consumed input and the return value or runtime panic location. Reproducing `Err` or a panic exits with 1, other matching returns exit with 0, and key/source/input/replay mismatches exit with 2. A recording can be opened in either AST or MIR, while breakpoint debugging uses MIR.

| Program input | When recording | When reopening |
|---|---|---|
| Reads no input or empty input | `run --record R.salrec FILE.sal` | `replay R.salrec` |
| Terminal or input file | `run --record R.salrec [--input orig.txt] FILE.sal` | `replay R.salrec --input orig.txt`. If typed into the terminal, pass a file with the exact same bytes. |
| Synthetic test input bundled together | `run --record R.salrec --embed-input --input synth.txt FILE.sal` | `replay R.salrec`. Can be replayed even after deleting the original input file. |

By default, a recording stores the length and hash of the bytes read by the program (including LF/CRLF line endings); unread trailing bytes do not affect replay. Regardless of recording type (complete, interrupted, or multi-revision), replay reads unbuffered from `--input` only the exact number of bytes consumed during recording, leaving subsequent bytes intact in FIFOs, pipes, or `/dev/stdin`. If 0 bytes were consumed, it checks only that the file can be opened (non-blocking) without waiting. Regular-file behavior and `cannot read replay input file`/`replay input has changed` are unchanged. `--embed-input` encrypts and embeds the consumed plaintext itself, so use it for synthetic data. Built executables can also record themselves in the same format ([section below](#execution-recording-for-built-executables)). Format-preserving pseudonymization of clinical data and external device recording are deferred to later work.

Each `.salrec` is authenticated and encrypted with XChaCha20-Poly1305 using a fresh nonce per file. The user key is created on first recording at `$XDG_STATE_HOME/salus/record.key` or `~/.local/state/salus/record.key`, and replay requires the same key. On macOS and Linux, recordings and keys are created owner-read/write only, and existing destination files are not overwritten. Limits per run are 16 MiB of consumed input and 1,000,000 events. The format slot for external input events is left empty in v1 and v2. [Monocypher AEAD encryption](https://monocypher.org/manual/aead)

### Execution Recording for Programs Importing Local Modules

Programs that import local modules (such as `import dose.rate;`) can also be recorded and replayed without the debugger. Pass either the entry source or a `.salproj`; even if `.salproj` sits in a different directory, its `entry` and module root are used. Run from the repository root (since existing recording files are never overwritten, place each recording and hit output in a fresh `mktemp -d` directory):

```sh
SALUS=./compiler/prototype/build/salus
WORK="$(mktemp -d)"
"$SALUS" run --engine mir --record "$WORK/infusion.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/infusion.salrec" --info
"$SALUS" replay "$WORK/infusion.salrec" --engine ast
"$SALUS" replay "$WORK/infusion.salrec" --trace-mir 2> "$WORK/hits.txt"
```

`--info` outputs `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":false}`, where `sources` is the count of linked files. `debugger:false` in this unnegotiated query is byte-identical to earlier versions for older editor extensions that replay v2 without a debugger; whether the debugger can open it is reported by the [negotiated query](#replaying-a-saved-v2-recording-in-the-debugger) `--info --debug-sources 1`. Paths, module names, hashes, and input plaintext are not exposed, and the output is the same even if the source or input files are absent. Replaying on AST produces the exact same stdout, audits, and exit code as when recorded. `"$WORK/hits.txt"` contains hit lines with file indices and paths such as `hit {"point":…,"file":0,"path":…}`.

| Case | Result |
|---|---|
| Moved the same tree or renamed the entry source | Run with `replay R.salrec --source newdir/newname.sal` or `--source newdir/project.salproj`. Diagnostics and hits use the newly loaded paths. If the file is missing at the default location (the entry source's absolute path at recording time), it hints `use --source FILE` and exits with code 2. |
| Edited (including comments/whitespace), deleted, or renamed an imported module, or newly invalid source | Exits with `salus: replay source has changed` and code 2 before reading program input or emitting output/audits. Applies equally to transitively imported modules. |
| Added an unimported `.sal` file to the same directory | No effect. The replayer follows only `import` declarations just like the standard loader. |
| `replay R.salrec --debug` | Opens a read-only debugger with the file set reloaded by the loader ([section below](#replaying-a-saved-v2-recording-in-the-debugger)). |
| `debug --record` | Creates the same v2 recording from a MIR debug session. Running to completion without applied `reload` replays as above; stopping early creates an interrupted recording that [replays up to the stop point](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point); modifying bodies via `reload` creates a multi-revision recording replayed via the per-revision source store ([section below](#recording-a-debug-session-for-a-multi-file-program)). |
| `--input`, `--embed-input`, or programs reading no input | Same as the table above. `input` in `--info` is `external`, `embedded`, or `empty`. |

The commands below copy the same tree into a new directory under `"$WORK"` above, replay it, and demonstrate rejection when an imported module in the copy is modified (leaving `examples/modules` and other files in the repository untouched):

```sh
MOVED="$WORK/moved-modules"
cp -R examples/modules "$MOVED"
"$SALUS" replay "$WORK/infusion.salrec" --source "$MOVED/app.sal"
printf '\n' >> "$MOVED/dose/round.sal"
"$SALUS" replay "$WORK/infusion.salrec" --source "$MOVED/infusion.salproj"   # replay source has changed, exit code 2
```

Programs with a single source file or only built-in library imports like `import std.io;` produce the same v1 recordings (`SALREC01`) as before, and v1 recordings created by earlier versions open and replay in the debugger unchanged. Linked programs produce v2 recordings (`SALREC02`). Both versions bind their header as authenticated associated data, so tampering with only the header is rejected with `recording authentication failed`. v2 stores in its encrypted payload the default entry source path, the file list in loader order (entry source 0 plus each module's logical name relative to the module root and the SHA-256 of its original bytes), the combined fingerprint across all files, and (for panics) the failing file index, line, and column. Source text is never stored in either version. Thus failures at the same line 4, column 21 in `ward/left.sal` and `ward/right.sal` are distinguished, and if replay fails in a different file it exits with `outcome differs from the recording` (exit code 2). The file list is used solely for comparison and never to locate or open files by name. Recordings with invalid list length (2–1024), malformed names, duplicates, invalid hash formats, out-of-range failure file indices, or truncation report `invalid or unsupported recording`. [Regression fixture](../tests/prototype/cases/recording/linked/app.sal)

#### Replaying a Saved v2 Recording in the Debugger

`replay R.salrec --debug` re-executes any v2 recording saved by either AST or MIR under the MIR debugger, provided it ran to completion without applied reloads (interrupted debug-session recordings open [up to the stop point](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point), and multi-revision recordings open with [`--sources-from`](#storing-per-revision-sources-and-replaying-multi-revision-recordings)). The debugger matches the [standard multi-file debugger](#stepping-through-a-multi-file-program-with-the-debugger): `sources`, `b FILE_ID:LINE [hit ...] [if ...]`, stepping, `panic on`, `watch`, `bt`, and `locals` all work, displaying paths of the reloaded files. Program input comes from the recording (if embedded) or `--input`, separately from debugger commands on stdin. Reusing `"$SALUS"` and `"$WORK"` (a fresh `mktemp -d` directory) from above:

```sh
"$SALUS" replay "$WORK/infusion.salrec" --info --debug-sources 1
printf 'sources\nb 2:8\nc\nbt\nlocals\nd 2:8\nc\n' | "$SALUS" replay "$WORK/infusion.salrec" --debug
```

The first command outputs `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":true}`. The second stops at line 8 of file 2 (`dose/round.sal`) listed by `sources`, printing `[breakpoint] dose.round::nearest at …/examples/modules/dose/round.sal:8:5`; `bt` shows `dose.rate::ml_per_hour` and `main`, and `locals` shows `numerator: i32 = 15000` and `denominator: i32 = 120`. Because this function is called once more later, deleting the breakpoint with `d 2:8` and continuing with `c` finishes the remaining execution under the recorded task schedule and virtual clock, verifies the outcome, and prints `[program finished]` with exit code 0. If the command stream ends with the breakpoint still set, it stops again on the second call, prints `[session ended; program stopped]` on stdin EOF, and exits with code 0 without outcome verification. Open a moved copy with `--source "$MOVED/infusion.salproj"`; banners, stop locations, and diagnostics use the copy's paths.

| Query / Case | Result |
|---|---|
| `replay R.salrec --info` | Includes `inputBoundaries` (count) only for recordings that have input boundaries (shared across all three queries); recordings without boundaries are byte-identical to earlier versions. v2 reports `"debugger":false` so older editor extensions that replay v2 without a debugger keep working. |
| `replay R.salrec --info --debug-sources 1` | Negotiated query for clients that understand source-list protocol 1. Reports `"debugger":true` (can open with `replay --debug`) for a completed v2 recording with no applied reloads. v1 output matches `--info`; sessions that reloaded before finishing or stopped early report `"debugger":false` (v2) along with `replayable`, `interrupted`, and `reloads`, and interrupted recordings written by this CLI append the stop site `end` ([section below](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point)). Both queries authenticate the recording to read metadata only, require no source or input files, and execute nothing. |
| `replay R.salrec --info --debug-sources 1 --summary` | Summary query for clients deciding only how to open a recording (option order independent). Matches the negotiated query except edited/interrupted sessions emit `reloadCount` instead of the `reloads` array, capping responses at 161 bytes regardless of reload count. Multi-revision recordings with per-reload sequence numbers append `sourcesFrom` (≤ 177 bytes), and interrupted recordings with a stop site append `end` (≤ 332 bytes). Including `inputBoundaries` adds at most 24 bytes, for an overall cap of 356 bytes. For directly replayable recordings, summary output is byte-identical to the negotiated query. Recording validation and errors are identical across both queries. |
| Unsupported version like `--info --debug-sources 2` (`unsupported --debug-sources protocol (this salus supports 1)`), `--debug-sources` without `--info` (`--debug-sources requires --info` even with `--summary`), `--summary` without `--debug-sources` (`--summary requires --info --debug-sources 1` with or without `--info`), mixing other options with `--info` or repeating options (`invalid or repeated replay option`) | Usage error (exit code 2) before opening the recording. CLIs prior to this version reject `--summary` (and still earlier CLIs reject `--debug-sources` itself) with `invalid or repeated replay option`. |
| Before debugger banner | Verifies key authentication, entry source hash, logical names/order/hashes and combined fingerprint of every file read by the loader, and the consumed prefix of embedded or `--input` input. Any mismatch exits with code 2 and standard errors (`replay source has changed`, `replay input has changed`, `recording authentication failed`, etc.) with no banner, stop, output, or audits. Never opens files by names stored in the recording. |
| Natural completion | Verifies remaining schedule events, consumed input, and return value or panic file index/line/column. Matching results print `[program finished]` and exit 0 (`Err` prints the same completion marker and exits 1; panics emit the original diagnostic and exit 1). Because exit code 0 alone does not distinguish early exit below, `[program finished]` in a terminal confirms verification passed. On mismatch, already-emitted output remains, `[program finished]` is omitted, and execution exits with `salus: Schedule replay …` or `replay input consumption or outcome differs from the recording` and code 2. |
| `q`, command-stream EOF, or editor disconnect | Stops the program and exits 0. Remaining events and outcome are not verified, and the recording file is untouched so reopening replays from the beginning. |
| `reload` | Because the recorded file bundle is a read-only snapshot, responds with `this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload`. Single-source v1 replay response is unchanged. |
| Combining `--debug` with `--engine` | `--debug selects the MIR debugger`, exit code 2. |

VS Code's **Replay Execution Recording** sends the summary query first and, if `debugger:true`, opens the debugger pausing at the first statement and on panics. Completed multi-revision recordings (`"sourcesFrom":true`) prompt for the per-revision source store folder and open in the same debugger ([Editor replay](#replaying-multi-revision-recordings-in-the-editor)). Interrupted recordings carrying a stop site (`end`) open in the same debugger up to that stop point (prompting for the store folder if multi-revision; [section below](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point)). Only when an older CLI rejects the syntax (exit code 2, empty stdout, first line `salus: invalid or repeated replay option`) does it fall back to the negotiated query, and if that is also rejected, to `--info` and non-debugger replay. Authentication, read, format errors, and timeouts are reported directly. Summary stdout and stderr for all queries are read up to 356 bytes (longer stderr is drained and discarded); verbose responses from older CLIs can grow to ~184 MiB with many reloads and are parsed incrementally without buffering. [VS Code recording replay](../editors/vscode/README.md#recording-and-replaying-real-executions)

#### Recording a Debug Session for a Multi-File Program

`debug --record R.salrec` saves a [standard multi-file debugger](#stepping-through-a-multi-file-program-with-the-debugger) session directly as a v2 recording. The recorded file bundle, logical names, and hashes are the bytes read by the loader when starting the debugger. Reusing `"$SALUS"` and `"$WORK"` (a fresh `mktemp -d` directory) from above:

```sh
printf 'sources\nb 2:8\nc\nbt\nd 2:8\nc\n' | "$SALUS" debug --record "$WORK/session.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/session.salrec" --info
"$SALUS" replay "$WORK/session.salrec" --engine ast
printf 'b 2:8\nc\nq\n' | "$SALUS" debug --record "$WORK/stopped.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/stopped.salrec" --info
"$SALUS" replay "$WORK/stopped.salrec"   # Replays to the stop point and prints a one-line notice, exit code 0
```

The first session stops at line 8 of `dose/round.sal` and runs to completion (`[program finished]`, exit code 0). Because this recording is a completed recording identical to non-debugger `run --engine mir --record`, `--info` prints `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":false}`, it replays with identical output on AST, MIR, and `replay --debug`, and earlier CLI versions open it unchanged. The second session quits with `q` at the same site (`[session ended; program stopped]`, exit code 0). `--info` (even with `--debug-sources 1`) prints `{"version":2,"engine":"mir","input":"empty","events":0,"sources":6,"debugger":false,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":2,"line":8,"column":5,"sequence":"7"}}`. The trailing `end` marks the stop site (file 2, line 8, column 5, sequence 7), and replay runs up to that point, prints `salus: reached the end of the interrupted recording: the session stopped at …/examples/modules/dose/round.sal:8:5 (task 1)`, and exits with code 0. [Section below](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point)

| How the session ends | Recording |
|---|---|
| Normal return (including `unit` and negative values) or panic (including continuing after stopping on `panic on`) with no applied `reload` | A replayable completed recording. On panic, exits with the original diagnostic and code 1, distinguishing failures at identical line/column across modules by file index. |
| `q` (including at the first prompt), command-stream EOF, or editor command-channel (FD 3) EOF | An interrupted recording stopped before completion. Records only observed schedule events and the consumed prefix of input, with no return value or panic. Quitting with `q` while paused at a panic via `panic on` saves an interrupted recording without finalizing the panic. Exit code 0. This CLI also records where the session stopped (that stop, before first `go`, or a read waiting for input) and [replays up to that point](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point). A recording editor session also monitors the command channel while the program waits in `io::read_line()`, so if the channel closes it exits cleanly with the same interrupted recording instead of waiting for a force-kill: only bytes already read (including any unterminated prefix) are recorded, no input arriving after channel close is read, and no subsequent output/audits/results occur. Commands received during the wait are retained and handled at the next stop. If queued commands exceed 1 MiB or both inputs cannot be watched simultaneously, it stops without reading unmonitored input, prints `salus: the debug session ended: …`, and saves the same interrupted recording. |
| Program input ends while command channel remains open | Real input EOF, not interruption. Empty input or a final line without newline is read normally and the program continues. |
| Function bodies modified with `reload` | A multi-revision recording storing a swap point per applied revision. Completed recordings replay only via `replay --sources-from DIR` supplying per-revision sources, and interrupted recordings replay up to their stop point with the same store. Even if disk files are reverted to starting bytes, `replay` without `--sources-from` rejects before reading sources ([section below](#hot-reloading-function-bodies-in-a-recording-debug-session)). Unchanged-byte or rejected `reload` attempts do not alter the recording; thus a completed session with zero applied reloads stores starting hashes, so editing disk modules afterward yields `replay source has changed` (exit code 2) and reverting them allows replay. |
| Process force-killed | Recording may not be published. Any published file is always complete. |

Debugger commands (`c`, `s`, `bt`, `locals`, `watch`, etc.) never become program input or schedule events. Without `--input`, the program and debugger share stdin, yet only bytes consumed by the program (including CRLF) enter the recording and `--embed-input`. Named `--schedule`, `--trace-mir`, `--trace-tasks`, and `--trace-result` can be combined, whereas `--schedule-path` and `--expect-replay` remain mutually exclusive with recording (exit code 2).

Recording proceeds in three stages. Before starting, it verifies that the destination does not exist (symlinks and directories count as existing), that its directory is writable, and that input and source files are valid; any failure exits without banner, program output, or creating a recording. The key is prepared before the banner for terminal sessions and upon session establishment below for editor sessions. When the session ends, the completed payload is written to a private temporary file in the same directory, synced to disk, and published via a non-overwriting link. If two sessions target the same vacant destination, only the first to publish wins; the later one exits with `recording already exists; choose a new filename` and code 2, leaving the winning file's bytes and permissions intact (likewise if a file, symlink, or directory appears at that name mid-session).

An editor recording via `--editor` must acknowledge source-list protocol 1 by sending `sources 1` after `ready`. Receiving the full list establishes the session; closing the command channel anywhere before or after `go` thereafter publishes an interrupted recording. If an older editor sends `go` without acknowledging, it receives `E_MODULE_UNSUPPORTED` (exit code 1) before any program effects; if the channel closes before acknowledgment, it prints `salus: no recording was saved: the editor closed the debug session before accepting linked source table 1` and exits 0. Neither creates a recording file or key. Single-source `debug --record` (v1) with no applied reload or interruption is byte-identical to before; reloaded or interrupted single-source recordings record sequence numbers, revision hashes, and stop sites ([single-source section](#replaying-multi-revision-and-interrupted-debug-recordings-for-single-source-programs)). [Recording debug sessions in VS Code](../editors/vscode/README.md#recording-and-replaying-real-executions)

#### Hot-Reloading Function Bodies in a Recording Debug Session

In a multi-file session opened with `debug --record`, `reload` modifies function bodies under the same candidate, validation, and rejection rules as a [non-recording session](#hot-reloading-function-bodies-in-multi-file-programs), adding one swap point to the recording for each applied revision. The commands below recreate `twins.salproj` in its initial state in a fresh `"$DEMO"` and run it, reusing `"$SALUS"` and `"$WORK"` from above:

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nd 1:5\nc\n'
} | "$SALUS" debug --record "$WORK/revised.salrec" "$DEMO/twins.salproj"
"$SALUS" replay "$WORK/revised.salrec" --info
"$SALUS" replay "$WORK/revised.salrec"   # Refuses replay without --sources-from, exit code 2
```

The first `reload` publishes revision 2 while paused in `ward.left::twice(1)`, and the second publishes revision 3 while paused in `left::twice(2)` (started on revision 2). Stdout is `2`, `2`, `20`, `200`, ending with `[program finished]` and exit code 0. `--info` (even with `--debug-sources 1`) outputs:

```json
{"version":2,"engine":"mir","input":"empty","events":0,"sources":3,"debugger":false,"replayable":false,"interrupted":false,"reloads":[{"task":"1","revision":1,"source":1,"line":5,"column":5,"changed":[1],"sequence":"3"},{"task":"1","revision":2,"source":1,"line":5,"column":5,"changed":[2],"sequence":"9"}],"sourcesFrom":true}
```

The summary query (`--info --debug-sources 1 --summary`) outputs `{"version":2,"engine":"mir","input":"empty","events":0,"sources":3,"debugger":false,"replayable":false,"interrupted":false,"reloadCount":2,"sourcesFrom":true}` for the same recording. Each entry in `reloads` represents one applied reload. `task`, `revision`, `line`, and `column` match single-source v1 recordings (the paused task and that frame's revision, line, and column); `source` is the paused file index (`FILE_ID` in `sources`); `changed` lists the file indices whose bytes changed relative to the immediately preceding revision; and `sequence` is the stop's execution sequence number (as a decimal string). The execution sequence number counts how many times the debugger has evaluated a stop since program start (every pre-statement/pre-contract site, panic, and `AtomicI32` value change summed across all tasks), uniquely identifying that exact moment regardless of breakpoints or stepping. Above, 3 is the third stop (`left::twice` line 5, after `main` line 5 and `left::twice` line 4), and 9 is the second visit to `left::twice` line 5. Consecutive reloads applied at the same stop share the same sequence number. The trailing `"sourcesFrom":true` indicates that this recording can be replayed with a per-revision source store (`"replayable":false` retains its meaning that replay is unavailable without extra sources). A reload applied at the first prompt before `c` has no stop site, so `task` is `"0"` and `source`, `line`, `column`, and `sequence` are 0, and the program runs from the start on the new revision.

| Case | Recording |
|---|---|
| What is stored | For each swap point: paused task, frame revision, file index, line, column, execution sequence number, the combined fingerprint (`modules::digest`) of all files in the new revision, and per-file SHA-256 hashes. File count, logical names, and order match revision 1 (changes are rejected with `modules`) and are not repeated. Source text is never stored in any revision. `--info` shows only file indices—never paths, module names, or hashes. |
| Identical bytes or failed `reload` | `source is unchanged`, syntax/type errors, `interface`, `modules`, `async`, and editor `stale`/`unreadable` do not create a revision and leave the recording, events, swap points, and key untouched. A session with zero applied reloads produces a completed/interrupted recording identical down to plaintext to previous versions. |
| `q`, command-stream EOF, or editor channel EOF after reload | An interrupted recording storing the observed prefix, swap points so far, and stop site (`end`) (`"interrupted":true`, no result, `"sourcesFrom":true`). Replays [up to that stop point](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point) with `--sources-from DIR`. Recordings written by the immediately preceding CLI lack `end`, report `"sourcesFrom":false`, and cannot be replayed. |
| Edit reverting to revision 1 bytes | Counts as a new revision; `changed` lists the reverted file index again. |
| `replay` without `--sources-from` (regardless of engine, `--debug`, `--editor`, `--source`, or `--input`) | Rejected before reading sources/input or emitting FD events (exit code 2) because the recording lacks later revisions' source text. Completed recordings and interrupted recordings with a stop site report `this session reloaded function bodies; replay it with --sources-from DIR holding the sources of every revision (salus debug --keep-sources DIR saves them)`. Earlier interrupted recordings without a stop site report `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`, and unnumbered completed recordings from the immediately preceding CLI keep `session was reloaded or interrupted; deterministic replay unavailable (use --info)`. Per-revision hashes remain as audit evidence identifying the executed code. [Replay](#storing-per-revision-sources-and-replaying-multi-revision-recordings) |
| Earlier CLI versions | The immediately preceding version does not recognize sequence markers and rejects multi-revision recordings written by this version in both `--info` and replay with `invalid or unsupported recording` (exit code 2); still earlier versions do not recognize v2 reload markers at all. Unnumbered multi-revision recordings from the immediately preceding version keep their previous `--info` (no `sequence`/`sourcesFrom`) and rejection message in this version. Recordings with no applied reloads have identical header, decrypted content, and `--info` output to earlier versions (single-source swap-point recordings stayed unchanged at this step and gained sequence numbers in the [single-source section](#replaying-multi-revision-and-interrupted-debug-recordings-for-single-source-programs) below; because each save uses a fresh random nonce, re-saving even with the same CLI produces different ciphertext). Versions that do not know the summary query reject it before opening the recording with `invalid or repeated replay option` (exit code 2). |

When an editor sees `"recordReload":1` in `ready` of a recording linked session, it negotiates revisions by sending `revisions 1` after `sources 1`; subsequent commands and events match a [normal session](#hot-reloading-function-bodies-in-multi-file-programs). Older editors unfamiliar with this field skip negotiation, receive the previous `linked` status, and leave no swap points. The immediately preceding CLI does not advertise `recordReload` in this session. VS Code's recording launch configuration accepts `keepSources` (the per-revision source store) alongside `recordFile` and passes it as `--keep-sources`. [Recording debug sessions in VS Code](../editors/vscode/README.md#recording-and-replaying-real-executions)

#### Storing Per-Revision Sources and Replaying Multi-Revision Recordings

Because multi-revision recordings do not embed source text, they replay using a separate **per-revision source store** holding the bytes of each published revision. `debug --record R.salrec --keep-sources DIR` writes all revision 1 files when the session is established and every file changed in each subsequent reload as `DIR/<lowercase-hex-SHA-256>` (no extension). `replay R.salrec --sources-from DIR` re-applies each recorded revision at its recorded stop sequence. The commands below record the same session as the [section above](#hot-reloading-function-bodies-in-a-recording-debug-session) with a store and replay it, reusing `"$SALUS"` and `"$WORK"`:

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nd 1:5\nc\n'
} | "$SALUS" debug --record "$WORK/kept.salrec" --keep-sources "$WORK/kept" "$DEMO/twins.salproj"
ls "$WORK/kept"
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept"
printf 'b 1:5\nc\nlocals\nc\nlocals\nbt\nc\n' | "$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept" --debug
```

`ls` shows five 64-hex-digit files (three from revision 1, `left.sal` from revision 2, and `right.sal` from revision 3). Because disk now holds the final revision, the first replay reads revision 1 and 2 files from the store and revision 3 files from their original paths, prints `2`, `2`, `20`, `200`, and exits 0 with empty stderr. The second replay follows the same execution under the debugger: at the first stop `[breakpoint] ward.left::twice at …/src/ward/left.sal:5:5 (task 1, frame 2)`, `locals` shows revision 1's `k: i32 = 2`; on `c`, it announces `[recorded reload] revision 2 applied at …/src/ward/left.sal:5:5 (task 1)` at the recorded sequence and continues. The second stop is a call started on revision 2 with `k: i32 = 20` and caller `#1 main at …/src/app.sal:7:5 (frame 1, revision 1)` in `bt`. Continuing past that stop announces revision 3 in the same way and finishes with `[program finished]` and exit code 0.

You can also populate a store manually since replay checks only filename and content hash—for example, `cp "$DEMO/src/ward/left.sal.bak" "$WORK/kept/$(shasum -a 256 "$DEMO/src/ward/left.sal.bak" | cut -d' ' -f1)"` restores revision 1's `left.sal` saved by `sed -i.bak`. If that file is missing from the store, replay exits with `salus: replay source for revision 1, file 1 is neither at its path nor in the --sources-from directory` and code 2. Sources no longer needed by any recording can be inspected and removed with [`salus sources`](#cleaning-up-the-source-store).

| Case | Behavior |
|---|---|
| Execution sequence number | Records each swap point's stop sequence (`sequence` in `--info`): the number of times the MIR interpreter has queried the debugger for a stop since program start, incremented once per pre-statement/pre-contract site, panic (including deadlock), and value-changing `AtomicI32` store across all tasks. Because the debugger only decides whether to pause at those queries, the same moment has the same sequence regardless of breakpoints, conditions, hit counts, stepping, `panic on`, or `watch`. Reloads before the first `go` have sequence 0. |
| `--keep-sources DIR` | Valid only with `debug --record` (terminal and `--editor`), including single-source programs ([single-source section](#replaying-multi-revision-and-interrupted-debug-recordings-for-single-source-programs); usage error in prior versions). Using it without `--record` or with other subcommands is a usage error (exit code 2) creating nothing. Verified after destination checks and before key setup, banner, or program effects: creates DIR with mode 0700 if absent (parent must exist); rejects symlinks or files with `--keep-sources must name a directory that is not a symbolic link`, creation failures with `cannot create the --keep-sources directory`, and missing read/write/search permissions with `cannot write in the --keep-sources directory` (holds an open read handle to the directory for the session)—all exit code 2. Trailing `/` is stripped before checking so `LINK/` pointing to a directory is still rejected. Opens DIR once without following a final symlink and anchors all temp files, publications, and existing-entry checks to that directory handle, so swapping DIR to another directory or symlink mid-session still writes into the originally opened directory. |
| Stored bytes | Writes the exact bytes read and published by the compiler for that revision (never re-reading disk) to a private temp file in the same directory, synced to disk and published via a non-overwriting link with mode 0600. If the name already exists, opens it without following symlinks and accepts it only if it is a regular file whose content hash matches the name; symlinks to matching files, FIFOs, or directories do not count as stored and trigger the failure case below (never blocking on a FIFO). Unchanged or failed `reload` attempts create no revision and leave the store untouched. Recording files still contain no source text. |
| Store write failure | If revision 1 cannot be written, exits before program effects with `salus: cannot keep a source in the --keep-sources directory` and code 2 (without creating a recording file). If a reloaded revision fails to write mid-session, reload and execution continue; after publishing the recording at session end, it prints `salus: the recording was saved, but the sources of a reloaded revision could not be kept in the --keep-sources directory` and exits 2 (if the session ended in a panic, that diagnostic is printed first). |
| Source resolution | For every file of every revision, if the normal path (recording's entry path or `--source` entry path and its module root) has disk bytes matching that revision's hash, uses them; otherwise reads `DIR/<hash>` and re-verifies its hash. If the normal path is not a readable regular file (FIFO, directory, socket, or unopenable), falls back to the store without waiting. Store entries are read following symlinks (with content hash re-verified). Even if the original tree is gone, replay succeeds as long as all revisions exist in the store. Diagnostics, hits, and the debugger display normal paths. |
| Pre-effect validation | Verified in two stages before any output, audits, or debugger banner; any failure exits 2. **Before reading input:** key auth and recording format, unsupported option combinations, revision 1 sources (selected per file in loader order while parsing and linking) with combined fingerprint/logical names/order, revision 2+ sources, revision 1 checking and debug lowering, and revision 2+ preparation (in revision order via standard loader, checker, debug lowering, and the same `modules`/`interface` reload checks as a recording session). Failing here reads zero bytes from `--input` pipes/stdin. Missing sources report `replay source for revision R, file F is neither at its path nor in the --sources-from directory`; mismatched store files report `replay source for revision R, file F in the --sources-from directory does not match the recording` (never printing paths, module names, or hashes). Any revision that cannot be rebuilt (including revision 1) reports `recorded revision N cannot be rebuilt: …` (showing only diagnostic codes like `its sources failed checking [E_TYPE]` for parse/check/lowering failures, or the `interface`/`modules` message for reload-check failures; if the revision 1 loader requests more files than the recorded source table, reports `the loader read a different set of files` without reading those paths). **After reading input:** external input is opened and read next. Missing `--input` for a recording that consumed external input reads nothing and reports `replay requires --input FILE …`. With `--input FILE`: unopenable files (including directories) report `cannot read replay input file` before reading; EOF before reaching the recorded byte count reports `replay input has changed`; and hash mismatch after reading the recorded byte count also reports `replay input has changed` (bytes read from pipes/stdin in the latter two cases cannot be returned). Embedded input (`--embed-input`) is extracted from the recording without reading files and verified against the same digest. Any rejection exits 2 with no program output, audits, or debugger banner. |
| Execution | Runs debug-lowered MIR under the recorded schedule and input, applying each revision at the stop matching its swap sequence (consecutive reloads at the same stop apply in recorded order). If task, frame revision, file, line, or column at that stop differs, exits 2 with `replay reached the stop of recorded revision N at a different place than the recording`; if execution finishes before reaching every swap sequence, exits 2 with `replay ended before reaching the stop of every recorded revision`. Natural completion verifies remaining events, consumed input, and outcome as usual. Non-debugger replay produces identical stdout, audits, and exit code to the original session (0 on normal return, 1 with original diagnostic on recorded panic). Compatible with `--input`, `--trace-result`, `--trace-tasks`, and `--trace-mir` (hits from debug lowering). |
| `--debug --editor` | Opens the same replay over the editor bridge (command FD 3, event FD 4). Writes `ready` only after all pre-effect checks above succeed, so rejections match terminal replay messages/exit code 2 with no editor events. Linked `ready` includes `"replayReload":1` and reports recorded revisions only to clients that send `revisions 1` after `sources 1`. Sending `go` after accepting `sources 1` without negotiating revisions exits 2 before program output or task start (external input was already read during pre-effect validation before `ready`) with `this editor debugger cannot show the recorded revisions of this replay; update the Salus extension, or run salus replay --sources-from DIR --debug in a terminal` (older clients not accepting `sources 1` still receive `E_MODULE_UNSUPPORTED`). Each revision emits the same `reloaded` event (`"status":"applied"`, per-revision `sources`, `revision`, `hash`, `lines`) as a recording editor session plus `"recorded"` holding `task`, `source`, `line`, `column` (UTF-16 column in that frame's revision source) or `{}` for pre-first-`go` revisions; removing `"recorded"` yields bytes identical to the recording session's event. As in the terminal, stop revisions apply after that stop's `go` and pre-first-`go` revisions apply after the starting `go` before program effects, accepting commands until the next `go` so the client can re-set breakpoints for the new revision (new revision starts with empty rules). Unsubscribed panic or watch stops still count in the sequence and emit their revision events. `revision` on frames and locations is the revision on which that frame started. The toolchain does not send source text for revision 2+; clients resolve bytes from the original path (if hashes match) or `DIR/<hash>` using hashes in `sources`. Client `reload` returns `replay-linked`, and command-channel EOF exits 0 without outcome verification. [Example below](#replaying-multi-revision-recordings-in-the-editor) |
| `--debug` | Same rules as [debugger replay](#replaying-a-saved-v2-recording-in-the-debugger), automatically applying recorded reloads at their sequence numbers. After each applied revision, re-applies user breakpoints against that revision (warning `breakpoint on …: line has no executable statement` if a line is no longer executable, just like `reload` in a recording session) and writes `[recorded reload] revision N applied at FILE:LINE:COLUMN (task T)` to stderr (or `… applied before the program started` before the banner for pre-first-`go` reloads). Multiple revisions at one stop follow this order per revision so warnings match the recording session's order. User `reload` is rejected with the `replay-linked` message. Frames from older revisions show their older source/locations. `q` and command-stream EOF exit 0 without outcome verification. |
| Out of scope | `--engine ast` (`a reloaded recording replays only with the MIR engine` for completed multi-revision recordings, `an interrupted recording replays only with the MIR engine` for interrupted multi-revision recordings with stop sites; both exit 2), earlier interrupted recordings without stop sites (v1/v2, `this interrupted recording was saved by an earlier salus …`), unnumbered multi-revision recordings from earlier versions (`this recording does not number the stops of its reloads; …`), and non-reloaded recordings (`--sources-from requires a recording of a linked debug session that reloaded function bodies`, same message as before and also used for single-source recordings) all exit 2 before reading sources or input. Combining with `--info` is a usage error. |
| `--info` | Recordings with sequence numbers keep all existing fields across all three queries while adding `sequence` to each reload entry and `"sourcesFrom":true` (`false` for earlier interrupted recordings without a stop site) at the end of the object; interrupted recordings from this version append `end` after that. Without `inputBoundaries`, the summary cap is 332 bytes (177 bytes without `end`), plus up to 24 bytes with `inputBoundaries`. Unnumbered recordings remain byte-identical to earlier versions. The VS Code extension (0.35.0) opens `"sourcesFrom":true` recordings in the debugger after prompting for the per-revision source store folder (replaying interrupted recordings with `end` [up to their stop point](#replaying-an-interrupted-debug-session-recording-up-to-the-stop-point)), and declines to open interrupted recordings without `end` or unnumbered recordings with an explanation. |

#### Replaying Multi-Revision Recordings in the Editor

`replay R.salrec --sources-from DIR --debug --editor` opens the same replay over the editor bridge. Reusing the recording and store from the section above, the commands below feed source-list/revision negotiation and `go` to the command channel (FD 3) and capture events (FD 4) into a file. One `go` is read at every stop and every announced recorded revision:

```sh
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept" --debug --editor \
  3< <(printf 'sources 1\nrevisions 1\n'; yes go | head -n 40) 4> "$WORK/events.jsonl"
grep -n '"recorded"' "$WORK/events.jsonl"
```

Stdout matches terminal replay (`2`, `2`, `20`, `200`), stderr is empty, and exit code is 0. `ready` ends with `"linkedSources":3,"replayReload":1`. The event file has 19 lines: `ready`, three sources, 12 sites, two `reloaded` events, and `taskEnd`. `grep` highlights line 8 (after the third site) and line 15 (after the ninth site), corresponding to `--info`'s `sequence` 3 and 9. Line 8 is:

```json
{"event":"reloaded","status":"applied","recorded":{"task":1,"source":1,"line":5,"column":5},"sources":[{"id":0,"hash":"ac4bf4d0d8f010b77ac5b7912857e276f51bb4163b532b1b3a7fc9ef6e01c2e1","size":197,"lines":[5,6,7,8]},{"id":1,"hash":"1fdcdd735e2171f82f4724d8e04081a7d73c4ff2a5a605b6e5f59f20b8ab4299","size":85,"lines":[4,5]},{"id":2,"hash":"c5f612b42beb13b2544e7e816b8420eb0c1542590967db4f5c36af23455222e2","size":85,"lines":[4,5]}],"revision":2,"hash":"5d8fb74a89f5557df3d4b15119217761a2442bc17abe60a101ee4d96692da648","lines":[5,6,7,8]}
```

Stripping `"recorded"` makes it byte-identical to the event emitted when a recording editor session publishes the same revision. File 1's hash is revision 2 of `left.sal` (`n * 10`); because the toolchain does not send source text, the client reads it from the original path (if disk currently holds those bytes) or `$WORK/kept/1fdc…` and verifies the hash. The second `reloaded` is revision 3, where file 2 holds `right.sal`'s `n * 100` bytes.

| Case | Behavior |
|---|---|
| Revision negotiation | Negotiation is `sources 1` followed by `revisions 1`. On receiving the starting `go`, the toolchain checks both steps in order: if the source list was not accepted, exits 1 with `E_MODULE_UNSUPPORTED` (same as other linked sessions since 3363f6b); if the source list was accepted without negotiating revisions, exits 2 with the revision rejection above. `revisions 1` sent before `sources 1` is ignored, so `revisions 1` → `go` exits 1 and `revisions 1` → `sources 1` → `go` exits 2. Neither rejection produces program output. |
| After announcing a revision | Accepts `bp`, `delbp`, `panic`, `watch`, `text`, and `reload` until the next `go`. `stack` returns an empty list, `reload` returns `replay-linked` (with that revision's `revision`, `hash`, `lines`), and other lines are ignored. Multiple revisions at the same stop follow this sequence one by one. Closing the command channel during this window (whether before first `go` or at a stop) exits 0 without outcome verification, preserving output emitted so far. |
| Revisions before first `go` | Announced one by one with `"recorded":{}` after receiving the starting `go` and before the first site. |
| Unsubscribed stops | Panics without `panic on` and `AtomicI32` changes without `watch` still increment the sequence; revisions recorded at those stops apply and announce even though no stop event was sent. |
| Pre-effect rejections | Missing sources, altered store files, wrong key, unrebuildable revisions, earlier interrupted recordings without stop sites, unnumbered recordings, and non-reloaded recordings all match terminal replay's message and exit code 2 without writing `ready`. |
| Earlier CLI | The immediately preceding CLI rejects this combination before `ready` with `replay --debug --editor cannot replay a reloaded recording yet; use replay --debug in a terminal` (exit code 2). |

VS Code's **Replay Execution Recording** prompts for the store folder and launches this command (with `--source` and `--input`). [Multi-revision replay in VS Code](../editors/vscode/README.md#recording-and-replaying-real-executions)

#### Replaying an Interrupted Debug Session Recording Up to the Stop Point

A v2 recording from a debug session stopped before completion (`q`, command-stream EOF, or editor command-channel EOF) stores the observed prefix along with where the session ended. `replay` executes up to that exact point with the same output as the recording session and stops there. The commands below reuse `"$SALUS"`, `"$WORK"`, and `stopped.salrec` (the session ended with `q` at line 8 of `dose/round.sal`) from the [recording session section](#recording-a-debug-session-for-a-multi-file-program):

```sh
"$SALUS" replay "$WORK/stopped.salrec" --info
"$SALUS" replay "$WORK/stopped.salrec"
printf 'c\nbt\nlocals\nc\nq\n' | "$SALUS" replay "$WORK/stopped.salrec" --debug
"$SALUS" replay "$WORK/stopped.salrec" --debug --editor \
  3< <(printf 'sources 1\nends 1\n'; yes go | head -n 40) 4> "$WORK/stopped-events.jsonl"
tail -n 1 "$WORK/stopped-events.jsonl"
```

The first command outputs the following. The trailing `end` is the stop site: kind `site`, task 1, frame revision 1, file 2 (`dose/round.sal`) line 8, column 5, execution sequence 7 (the seventh stop evaluated by the debugger):

```json
{"version":2,"engine":"mir","input":"empty","events":0,"sources":6,"debugger":false,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":2,"line":8,"column":5,"sequence":"7"}}
```

The second command runs up to that stop. Because this program prints nothing prior to it, stdout is empty, stderr receives one line `salus: reached the end of the interrupted recording: the session stopped at …/examples/modules/dose/round.sal:8:5 (task 1)`, and exit code is 0 (matching the recording session). The third command pauses after the first `c` regardless of breakpoints with `[end of recording] dose.round::nearest at …/dose/round.sal:8:5 (task 1, frame 3)`. `bt` shows `dose.round::nearest`, `dose.rate::ml_per_hour`, and `main`, and `locals` shows `numerator: i32 = 15000` and `denominator: i32 = 120`. Entering `c` there is rejected as unrecorded execution with `the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for real; q ends the replay)` leaving the session intact, while `q` prints `[session ended; program stopped]` and exits 0. Entering `resume` first continues into real execution from that point ([Resuming section](#resuming-real-execution-from-the-end-of-an-interrupted-recording)).
The fourth command's event file has 14 lines: `ready` (ending with `"linkedSources":6,"replayEnd":1`), six sources, six sites, and the stop site. The last line is a standard `site` event with `"recordingEnd":"stop"` appended; sending `go` at that stop ends the session with the same stderr line as the second command and exit code 0:

```json
{"event":"site","task":1,"frame":3,"depth":3,"source":2,"line":8,"column":5,"lineEntry":true,"recordingEnd":"stop"}
```

| Case | Behavior |
|---|---|
| Stop site (recording) | Always recorded in v2 interrupted recordings written by this CLI's `debug --record`. When ending at a stop, records that stop's kind (`site`, `panic`, `data`), execution sequence, task, frame revision, file, line, and column—whether a user-observed stop (`q`, command EOF, editor command-channel EOF) or the first stop after the editor event channel closed. Because the toolchain detects channel closure when an event send fails, stops that emit no event (unsubscribed `panic`/`data`) pass by and the first stop after the first failed send (including non-stop events like `taskEnd`) becomes the stop site—for example, closing only the event channel at the `site` right before a child task's `cell.store(5)` skips the data change and ends at the parent's next `site`. Ending before the first `go` records `start` with zeros elsewhere. If a recording editor session ends while waiting for input in `io::read_line()` (command-channel EOF, queued commands > 1 MiB, or inability to watch both inputs), records `input` at that read instruction with the sequence count so far. Also records the count of schedule events observed up to the end (not exposed in `--info`). Single-source (v1) interrupted recordings also store and replay the same stop site ([single-source section](#replaying-multi-revision-and-interrupted-debug-recordings-for-single-source-programs)). |
| Replay (without debugger) | Runs debug-lowered MIR through the debug-session VM path under the recorded schedule and input, stopping at the end site without executing further. Stdout is byte-identical to the recording session's program output. Stderr prints `salus: reached the end of the interrupted recording: ` followed by one of `the session stopped at FILE:L:C (task T)`, `the session stopped at the panic at …`, `the session stopped at a data change at …`, `the program was waiting for input at …`, or `the session ended before the program started`, and exits 0. LF/CR in paths are replaced with spaces so it is always one line (editor `go` emits the same line). Recordings ending at a panic do not run that panic's cleanup (destructors/audits). |
| `--debug` | Uses breakpoints and stepping like normal debugger replay, pausing at the end stop regardless of breakpoints. Any revisions recorded at that stop are applied and announced first (so the user sees the last revision seen during recording), followed by `[end of recording]` and the stop reason (none for `site`, `[panic] [E_RUNTIME] KIND` for panic, `[data change] (#CELL) P -> V` for data change, `[waiting for input]` for input wait). Recordings ended before first `go` print `[end of recording] the session ended before the program started` right after the banner. `bt`, `locals`, `watch`, `b`, and `sources` all work there; `c`, `s`, `n`, and `o` are rejected with the message above leaving the session intact. Typing `resume` switches to real execution from there, after which `c`, `s`, `n`, and `o` work normally ([Resuming section](#resuming-real-execution-from-the-end-of-an-interrupted-recording)). `reload` gives the read-only message, and `q`/command EOF exits 0. |
| `--debug --editor` | Adds `"replayEnd":1` to linked `ready`, reporting the stop site only to clients that send `ends 1` after `sources 1` (plus `revisions 1` for multi-revision recordings). `ends 1` sent before `sources 1` or after reaching the end (after receiving the end stop event or reaching the input-wait end) is ignored; for such a late client that stop is unnegotiated, so one `go` ends it without resending the stop with `recordingEnd`. For negotiated clients, after announcing any revisions at that stop (`reloaded` with `recorded`), sends the standard `site`/`panic`/`data` event with `"recordingEnd":"stop"` regardless of subscriptions (even without `panic on` or `watch`) and accepts commands. An input-wait end sends a `site` event at the read site with `"lineEntry":false,"recordingEnd":"input"` (`stack` returns the active stack; `match` is not answered). Recordings ended before first `go` send `{"event":"recordingEnd","at":"start"}` after the starting `go` and any pre-start revisions and exit without starting the program. Clients that also send `resumes 1` after `ends 1` receive `"resumable":true` on these end events and can send `resume` to continue into real execution ([Resuming section](#resuming-real-execution-from-the-end-of-an-interrupted-recording)). |
| Editor `go` and non-negotiating clients | Sending `go` at the end site terminates with the same single stderr line as non-debugger replay and exit code 0; command-channel EOF exits 0 without that line. Non-negotiating clients (such as extension 0.34.0's adapter) receive byte-identical events to earlier versions and terminate with the same single line and exit code 0 on `go` at the end stop (or upon reaching an unsubscribed panic/data-change/input-wait end). In either case, no program effects occur past the end without `resume`. |
| Multi-revision interrupted recordings | When swap points exist, reports `"sourcesFrom":true` and replays with `--sources-from DIR` (otherwise exits 2 with the source-store-required message). Revisions before the end apply at their recorded sequences, and revisions at the end stop apply before announcing the end, so the current revision at the end stop is the last revision seen during recording and older frames display their revision number in `bt`. |
| Verification | Pre-effect checks (key auth, unsupported combinations, revision rebuilds, input) follow the same order and messages as other replays. Input checks only the consumed prefix: `--input FILE` reads unbuffered only the exact recorded byte count (retrying short reads and `EINTR`), leaving subsequent bytes in FIFOs/pipes/`/dev/stdin` intact (regular files behave as before, reporting `replay input has changed` if shorter). With `--input /dev/stdin --debug`, subsequent bytes are read as debugger commands. Recordings with embedded input (`--embed-input`) read no external input when `--input` is omitted; supplying `--input` still takes precedence and reads only the consumed byte count (no over-consumption). At the end site, verifies stop kind, sequence, task, frame revision, file, line, column, and consumed schedule-event count and input; after ending the session (including events consumed by other tasks' unwinding), verifies no unconsumed events remain just like completed recordings. Mismatches exit 2 with one of `replay reached the end of the interrupted recording at a different place than the recording`, `replay ran past the end of the interrupted recording` (passed the sequence of an input-wait recording), `replay ended before reaching the end of the interrupted recording` (program finished early), `replay input consumption differs from the interrupted recording at its end`, or `Schedule replay …`, preserving output emitted so far. |
| Out of scope | `--engine ast` exits 2 before reading sources/input with `an interrupted recording replays only with the MIR engine` even when swap points exist (with `--sources-from`, including pre-first-`go` reloads); `--sources-from` on an interrupted recording without swap points gives the standard `--sources-from requires …` message. v2 interrupted recordings written by the immediately preceding CLI (8efb95b) or earlier lack a stop site, so they exit 2 before reading sources/input with `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`, and `--info` stays byte-identical to before. |
| Earlier CLI | The immediately preceding and earlier CLIs reject any non-zero outcome byte on interrupted recordings, rejecting this version's interrupted recordings in both `--info` and replay with `invalid or unsupported recording` (exit code 2). Decrypted content and `--info` of completed recordings (reloaded or not), replay of completed recordings, and output/channel bytes of `debug` and `debug --editor` are identical to the immediately preceding version; output/editor-channel bytes of sessions producing interrupted recordings are also identical (only the recording file differs). |
| Format | After outcome byte 3 of a v2 interrupted recording (flag 32): kind (1 byte: 0 `start`, 1 `site`, 2 `panic`, 3 `data`, 4 `input`), sequence (8), task (8), frame revision (4), file index (4), line (4), column (4), and schedule-event count observed up to the end (4). The reader validates the same invariants as the encoder: `start` has zeros elsewhere, zero events/input, and all swap points before first `go`; otherwise values are ≥ 1 and in range, all swap points precede or coincide with the end with sequence flags present, reloads at the end stop match its location, and frame revision does not exceed the active revision. |

Sessions that ended outside a stop also replay. When a recording editor session's command channel closes while waiting for input in `io::read_line()`, the recording stores the bytes already read (including any unterminated prefix) and that read's location—the exact moment the read demanded one more byte after exhausting captured bytes. Replay supplies those bytes and stops at that demand on the same sequence (reads at the end of the prefix before that sequence receive normal EOF as in the recording session). The commands below create such a program in a new directory, send two bytes `ha`, and close the command channel 1 second later:

```sh
WAIT="$(mktemp -d "${TMPDIR:-/tmp}/salus-wait.XXXXXX")"
mkdir -p "$WAIT/care"
printf 'module care.reply;\nexport fn code(n: i32) -> i32 {\n    100 / (n - 5) - 25\n}\n' > "$WAIT/care/reply.sal"
printf 'module waiting;\nimport care.reply;\nfn main() -> i32 {\n    io::println("waiting");\n    let line = io::read_line();\n    io::println(line);\n    reply::code(text::byte_len(line))\n}\n' > "$WAIT/app.sal"
{ printf 'ha'; sleep 2; } | "$SALUS" debug --editor --record "$WORK/waited.salrec" --embed-input "$WAIT/app.sal" \
  3< <(printf 'sources 1\n'; yes go | head -n 3; sleep 1) 4> /dev/null
"$SALUS" replay "$WORK/waited.salrec" --info
"$SALUS" replay "$WORK/waited.salrec"
printf 'c\nbt\nn\nq\n' | "$SALUS" replay "$WORK/waited.salrec" --debug
```

The recording session prints `waiting` and exits 0. `--info` shows `"input":"embedded"` and ends with `"end":{"kind":"input","task":"1","revision":1,"source":0,"line":5,"column":16,"sequence":"2"}` (line 5, column 16 is `io::read_line()`, preceded by two sites on lines 4 and 5). Replay prints `waiting`, writes `salus: reached the end of the interrupted recording: the program was waiting for input at …/app.sal:5:16 (task 1)`, and exits 0—neither the line reading `ha` nor any subsequent output appears. `--debug` stops at `[end of recording] [waiting for input] main at …/app.sal:5:16 (task 1, frame 1)`, `bt` shows that read location, and `n` without `resume` is rejected.

Multi-revision interrupted recordings also replay up to their stop point via the per-revision source store. The script below recreates `twins.salproj` from the [multi-revision section](#storing-per-revision-sources-and-replaying-multi-revision-recordings) in a fresh `"$DEMO"`, applies revision 2 in `left::twice(1)`, and quits with `q` at the next stop (`left::twice(2)` started on revision 2):

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\nq\n'
} | "$SALUS" debug --record "$WORK/cut.salrec" --keep-sources "$WORK/cut" "$DEMO/twins.salproj"
"$SALUS" replay "$WORK/cut.salrec" --sources-from "$WORK/cut"
printf 'c\nlocals\nbt\nq\n' | "$SALUS" replay "$WORK/cut.salrec" --sources-from "$WORK/cut" --debug
```

The recording session and both replays print `2`, `2` to stdout. `--info` reports one swap point (`"sequence":"3"`), `"sourcesFrom":true`, and `"end":{"kind":"site","task":"1","revision":2,"source":1,"line":5,"column":5,"sequence":"9"}`. The first replay prints `salus: reached the end of the interrupted recording: the session stopped at …/src/ward/left.sal:5:5 (task 1)` and exits 0. Debugger replay announces `[recorded reload] revision 2 applied at …/left.sal:5:5 (task 1)` at sequence 3 and pauses at sequence 9 with `[end of recording] ward.left::twice at …/left.sal:5:5 (task 1, frame 4)`; `locals` shows revision 2's `k: i32 = 20` and `bt` shows caller `#1 main at …/src/app.sal:7:5 (frame 1, revision 1)`. Replaying without `--sources-from` exits 2 with the store-required message.

VS Code's **Replay Execution Recording** (extension 0.35.0) opens interrupted recordings with stop sites in the debugger, prompting first for the store folder if multi-revision (canceling aborts launch). The adapter sees `replayEnd` in `ready` and negotiates `ends 1`. At the end site, it pauses regardless of breakpoints with stop reason **End of Recording** and notifies the Debug Console; continuing or stepping there returns a rejection notice leaving the session paused (starting in extension 0.37.0, enabling `resumeAfterEnd` in the replay configuration continues into real execution). Earlier interrupted recordings without stop sites are declined with a message asking to re-record (from 0.36.0, single-source interrupted recordings open the same way). Extension 0.34.0 declines these recordings with **Cannot open recording** because their summary exceeds its 177-byte cap; opening via a hand-written config on that adapter does not negotiate, so continuing at the end stop exits cleanly with code 0. [VS Code recording replay](../editors/vscode/README.md#recording-and-replaying-real-executions)

### Replaying Multi-Revision and Interrupted Debug Recordings for Single-Source Programs

Recording debug sessions of programs without local module imports (v1 recordings, `SALREC01`) also record modified-body revisions and early stop sites and replay them identically to [linked programs](#storing-per-revision-sources-and-replaying-multi-revision-recordings). `--keep-sources DIR` stores per-revision sources under the same rules. The script below creates a program in a new directory from the repository root, records a session that reloads `step`'s body at the second loop iteration's stop on line 10, and replays it:

```sh
SALUS=./compiler/prototype/build/salus
SOLO="$(mktemp -d "${TMPDIR:-/tmp}/salus-solo.XXXXXX")"
printf 'module solo;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n    var i: i32 = 0;\n    var total: i32 = 0;\n    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n    io::println(total);\n}\n' > "$SOLO/solo.sal"
{
  printf 'b 10\nc\nc\n'
  sleep 1
  sed -i.bak 's/n + 1/n \* 10/' "$SOLO/solo.sal"
  printf 'reload\nd 10\nc\n'
} | "$SALUS" debug --record "$SOLO/solo.salrec" --keep-sources "$SOLO/kept" "$SOLO/solo.sal"
ls "$SOLO/kept"
"$SALUS" replay "$SOLO/solo.salrec" --info
"$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept"
printf 'b 3\nc\nc\nbt\nc\nc\n' | "$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept" --debug
"$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept" --debug --editor \
  3< <(printf 'revisions 1\n'; yes go | head -n 40) 4> "$SOLO/events.jsonl"
grep recorded "$SOLO/events.jsonl"
```

The recording session prints `31` (1 + 10 + 20). The store holds two source files for revisions 1 and 2 (`a5be057a…`, `1a5b6de1…`). `--info` outputs the following, where `sequence` is the execution sequence of the second visit to line 10 and `"sourcesFrom":true` indicates store-based replayability; v1 swap points omit `source` and `changed` since there is only one file:

```json
{"version":1,"engine":"mir","input":"empty","events":0,"replayable":false,"interrupted":false,"reloads":[{"task":"1","revision":1,"line":10,"column":9,"sequence":"9"}],"sourcesFrom":true}
```

Non-debugger replay prints `31` and exits 0. Replaying without `--sources-from` gives the same `this session reloaded function bodies; replay it with --sources-from DIR …` (exit code 2) as linked programs. Debugger replay shows the first stop in `step`, announces `[recorded reload] revision 2 applied at …/solo.sal:10:9 (task 1)`, and at the next stop `bt` labels `main` (started on revision 1) with `(frame 1, revision 1)`. Editor replay appends `"replayReload":1` to single-source `ready` and notifies clients sending `revisions 1` (without a source list) using the recording session's `reloaded` event plus `"recorded"` (that stop's task, line, and UTF-16 column, or `{}` before first `go`), using that revision's original-byte SHA-256 (`hash`) just like single-source hot reload instead of a per-revision source table:

```json
{"event":"reloaded","status":"applied","recorded":{"task":1,"line":10,"column":9},"revision":2,"hash":"1a5b6de122787e07287c829e17df1ecd012523345715c9776f8ca624d73f7b51","lines":[3,4,7,8,9,10,11,13]}
```

Sessions ended early also record their stop site. Recording and replaying a session on `solo.sal` (revision 2 bytes) ended with `q` at the same stop:

```sh
printf 'b 10\nc\nc\nq\n' | "$SALUS" debug --record "$SOLO/stopped.salrec" "$SOLO/solo.sal"
"$SALUS" replay "$SOLO/stopped.salrec" --info
"$SALUS" replay "$SOLO/stopped.salrec"
printf 'c\nbt\nc\nq\n' | "$SALUS" replay "$SOLO/stopped.salrec" --debug
```

`--info` ends with `"end":{"kind":"site","task":"1","revision":1,"source":0,"line":10,"column":9,"sequence":"9"}` (`source` is always 0 for single-source). Non-debugger replay produces no stdout, prints `salus: reached the end of the interrupted recording: the session stopped at …/solo.sal:10:9 (task 1)`, and exits 0. `--debug` pauses at `[end of recording] main at …/solo.sal:10:9 (task 1, frame 1)` and rejects `c` before `resume`. Editor replay appends `"replayEnd":1` to `ready` and notifies clients sending `ends 1` with `"recordingEnd":"stop"` (`"input"` for input wait, `{"event":"recordingEnd","at":"start"}` before start) without a `source` field on locations.

| Case | Behavior |
|---|---|
| Recording | Adds the stop's execution sequence and published revision's original-byte SHA-256 to each v1 swap point (task, frame revision, line, column). Early-ended sessions (terminal `q`, command EOF, editor command-channel EOF) record the same stop site as linked programs (`start`/`site`/`panic`/`data`/`input`, sequence, task, frame revision, line, column, event count up to end). Decrypted content and `--info` of non-reloaded, non-interrupted single-source debug recordings, single-source `run --record` recordings, and all v2 recordings match the immediately preceding version, as do session stdout and editor-channel bytes (only the recording file differs). |
| `--keep-sources DIR` | Same rules as linked programs (revision 1 on session establishment, changed bytes on each applied revision, symlink rejection, anchored to initially opened directory). The previous usage error for single-source programs (`--keep-sources requires a program that imports local modules`) has been removed. |
| Reading sources | Entry sources and imported modules of recordings replayed without `--sources-from` (v1/v2, completed/interrupted) and `--source FILE.salproj` manifests of all replays use the same standard reader as `run` and `debug`, so sources provided via `--source /dev/stdin`, process substitution, or a FIFO with a writer are read. Missing or unreadable files exit 2 with `cannot read recorded source; use --source FILE` (`replay source has changed` for imported modules, `FILE.salproj:1:1: [E_PROJECT_IO] cannot read the project manifest` for manifests). Remaining boundary: a FIFO without a writer blocks waiting for one (indistinguishable from a piped source). `--sources-from` replay checks original entry/module paths without blocking before falling back to the store, so it gives identical results even if the original source/module directory is completely gone or from a different working directory (arguments are absolute paths and module root is derived from the entry source path). |
| Replay | `replay R [--sources-from DIR] [--source FILE] [--input FILE]`, `--debug`, and `--debug --editor` follow the same pre-effect checks (key auth, unsupported combinations, all revisions' sources and rebuilds, then external input), messages, and exit codes as linked multi-revision and interrupted replay. Revision sources come from disk bytes at the original path (when hash matches, skipping non-regular files without waiting) or `DIR/<hash>`, with missing sources reporting `replay source for revision N, file 0 …` and unrebuildable revisions reporting `recorded revision N cannot be rebuilt: …` without consuming pipe/stdin bytes. Both completed and interrupted recordings read only the recorded consumed byte count from `--input`. |
| Editor negotiation | Adds `"replayReload":1` (multi-revision) and `"replayEnd":1` (interrupted) to single-source `ready`. With no source list, accepts `revisions 1` and `ends 1` without `sources 1`. Starting `go` from a client that did not negotiate revisions (extension 0.35.0) exits 2 before program output or task start (external input was already read during pre-effect checks before `ready`) with `this editor debugger cannot show the recorded revisions of this replay; …`; `go` at an end stop emits the end-site line and exits 0 regardless of negotiation. `ends 1` sent after reaching the end is ignored. User `reload` returns the standard single-source message (`replay uses a fixed source; …`). |
| `--info` | Preserves existing fields while adding `sequence` to swap points and trailing `sourcesFrom` (`true` for store-replayable recordings—both completed and interrupted multi-revision recordings written by this version) for numbered recordings, and trailing `end` for recordings with stop sites (same meaning as linked programs). Summary cap is set by v2's shape: 356 bytes with `inputBoundaries`, 332 bytes without (the longest v1 summary is shorter because it omits `sources` and `debugger`). |
| Earlier recordings | Single-source interrupted recordings written by the immediately preceding CLI (`b699fef`) or earlier (no stop site) report `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`, and unnumbered single-source multi-revision recordings report `this recording does not number the stops of its reloads; record the session again with this salus to replay it with --sources-from`—both exit 2 before reading sources/input (regardless of `--sources-from`, `--debug`, `--editor`, or `--engine ast`), with `--info` byte-identical to before. |
| Earlier CLI | Earlier readers reject v1's sequence flag (128) and outcome byte 3 on v1 interrupted recordings, so they reject this version's single-source multi-revision and interrupted recordings in both `--info` and replay with `invalid or unsupported recording` (exit code 2) rather than misinterpreting them. |
| Format | In v1 recordings with sequence flag (128, alongside reload flag 16 and MIR flag 4), each swap point is 92 bytes: task (8), frame revision (4), line (4), column (4), sequence (8), and published revision's SHA-256 (64 lowercase hex chars). The 37-byte stop site after outcome byte 3 of an interrupted recording matches v2 with file index 0. The reader enforces the same invariants as v2 (monotonic sequence, same site at same stop, hash distinct from previous revision, relationship between stop site and swap points). |
| Out of scope | `--engine ast` (`a reloaded recording replays only with the MIR engine`, or `an interrupted recording replays only with the MIR engine` for interrupted recordings), AST engine replay, and native executable recordings. Continuing execution past the stop site is covered in the next section. |

VS Code extension 0.36.0's **Replay Execution Recording** opens these recordings in the same way as linked programs (store folder picker for multi-revision, end-of-recording indicator and rejection of step/continue, read-only revision views like `solo.sal (recorded revision 2)`). [VS Code recording replay](../editors/vscode/README.md#replaying-a-session-with-hot-reloaded-function-bodies-revision-by-revision)

### Resuming Real Execution from the End of an Interrupted Recording

Debugger replay of an interrupted recording (`replay R [--sources-from DIR] [--input FILE] --debug`, `--debug --editor`) continues into real execution from the stop point only when requested by the user, allowing you to pick up an interrupted debug session right where it left off. Up to the end site, replay performs all standard verification (schedule events, consumed input, sequence, revisions); execution past that point is unrecorded and unchecked against the recording. The script below creates a two-line input program in a new directory from the repository root, records a session ended with `q` at the second loop iteration's line 12 stop, and resumes from there; the final command debugs the same program uninterrupted for comparison:

```sh
SALUS=./compiler/prototype/build/salus
GO="$(mktemp -d "${TMPDIR:-/tmp}/salus-resume.XXXXXX")"
printf 'module twice;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n    let first = io::read_line();\n    io::println(first);\n    var i: i32 = 0;\n    var total: i32 = 0;\n    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n    let second = io::read_line();\n    io::println(second);\n    io::println(total);\n}\n' > "$GO/twice.sal"
printf 'alpha\nbeta\ngamma\n' > "$GO/input.txt"
printf 'b 12\nc\nc\nq\n' | "$SALUS" debug --record "$GO/stopped.salrec" --input "$GO/input.txt" "$GO/twice.sal"
printf 'c\nc\nresume\nbt\nc\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug
"$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --editor \
  3< <(printf 'ends 1\nresumes 1\n'; yes "$(printf 'resume\ngo')" | head -n 80) 4> "$GO/events.jsonl"
grep resum "$GO/events.jsonl"
printf 'c\n' | "$SALUS" debug --input "$GO/input.txt" "$GO/twice.sal"
```

The recording session prints only the first line `alpha` (including its read newline) and exits 0; the recording stores only the fingerprint of the 6 consumed bytes `alpha\n`. The second command pauses on the first `c` at `[end of recording] main at …/twice.sal:12:9 (task 1, frame 1)` and rejects `c` there with `the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for real; q ends the replay)`. `resume` prints the line below and stays at the same stop; `bt` shows `#0 main at …/twice.sal:12:9 (frame 1)`. The next `c` continues real execution, printing `beta` and `6`, `[program finished]`, and exiting 0:

```text
[resumed] past the end of the recording the program runs for real: nothing from here on is replayed or checked against the recording
```

In the editor replay's event file, the end stop and response are the two lines below. Because `resume` sent at stops before the end is ignored, repeating the same command pair works cleanly. The final command's (uninterrupted `debug`) stdout is byte-identical to both replays:

```json
{"event":"site","task":1,"frame":1,"depth":1,"line":12,"column":9,"lineEntry":true,"recordingEnd":"stop","resumable":true}
{"event":"resumed"}
```

| Case | Behavior |
|---|---|
| Not requested | Program output, editor channel bytes, `--info`, and recording files for replay/debug/recording without `resume` (terminal) or `resumes 1`/`resume` (editor) match the immediately preceding version (`eca9b21`). Terminal replay of interrupted recordings mentions `resume` in the end-site rejection message and pre-resume help. Silent replay (without `--debug`) has no resume. |
| Terminal `resume` | Works only at the end site of a `--debug` replay of an interrupted recording—covering all five kinds: `site`, panic stop, data-change stop, input wait, and pre-start (first prompt after banner). Before reaching the end site, prints `resume works only at the end of the interrupted recording`; after resuming, prints `the replay already runs past the end of the recording`, changing nothing. In non-interrupted sessions (normal `debug`, completed recording replay), prints `unknown command; type 'help'` as before. During interrupted-recording replay, `help` and `h` list `resume` until execution resumes. |
| Semantics by kind | `site` and data-change stops continue from that stop; panic stops actually unwind that panic and exit 1 with the same `FILE:L:C: [E_RUNTIME] …` diagnostic as normal `debug`; input-wait stops feed that read the first byte per the input rules below; pre-start runs the program from the beginning with any recorded pre-start revisions applied. All tasks, locals, applied revisions, and virtual time remain as at the end site, and subsequent scheduling behaves like continuing normal `debug` from the same state (same `--schedule` choice, non-recording tape). An end `site` is also counted as a breakpoint visit before applying revisions (`hit N`, `hit >=N`, `hit %N`, and conditions), so post-resume hit counts match a normal `debug` session reaching the same point; any condition error on that visit (`condition error … skipped this visit`, or Debug Console condition notice in the editor) is emitted upon resuming and hidden if not resumed. Step commands (`c`, `s`, `n`, `o`) issued at the end site set stepping state identically to a normal stop. Panic, data-change, input-wait, and pre-start ends have no breakpoint state even in normal `debug`. No kind is rejected as undefinable. |
| Input | With `--input FILE`, post-resume program input continues immediately after the recorded consumed bytes (continuing on the same open descriptor for regular files, pipes, FIFOs, and `/dev/stdin`). Without `--input`, recordings with embedded input (`--embed-input`) or no input see immediate EOF after resuming (equivalent to a file holding only the consumed bytes). Even if a read hit EOF at the end of the recorded prefix (unterminated prefix or read exhausting prefix), that EOF was only the end of the prefix, so post-resume reads clear stream EOF and read the remainder. Terminal stdin is read only for debugger commands and never as program input; with `--input /dev/stdin --debug`, both share one stream and which consumer reads subsequent bytes is unspecified. |
| Boundary | After resuming, the schedule tape no longer checks against the recording (and records no new events without `--record`; [Saving section](#saving-a-resumed-session-as-a-new-recording)), nor does session exit verify remaining events, consumed input, or outcome, nor print the end-site line (`salus: reached the end …`). Normal exit prints `[program finished]` and exits 0; panic prints diagnostics and exits 1; `q`/command EOF prints `[session ended; program stopped]` and exits 0 (or `[session ended]` and 0 if still before program start after resuming from a pre-start end—matching normal `debug`). |
| Hot reload | Sources stay fixed up to the end of the recording. After `resume` in the terminal, `reload` works just like normal `debug`. When resuming from an input wait, reload applies at the next debugger stop after that read progresses. In-flight calls keep their previous revision. Combine with `--keep-sources DIR` when also passing `--record`. |
| Mismatch before end | Even when resume is requested, execution up to the end site follows standard replay; any divergence (different location, event count, consumed input, or early program exit) exits 2 with standard messages without resuming. |
| Editor negotiation | Send `resumes 1` after `ends 1` and before reaching the end site (`resumes 1` sent late or without `ends 1` is ignored). The toolchain sends no immediate reply and appends `"resumable":true` to end-site events (`"recordingEnd":"stop"`/`"input"` stop events and `{"event":"recordingEnd","at":"start"}`), identifying a resume-capable toolchain; pre-start ends also accept commands afterward. |
| Editor `resume` | When a negotiated client sends `resume` at the end site, the toolchain replies `{"event":"resumed"}` and accepts further commands until `go`, which continues the program (or starts it from the beginning for pre-start). Subsequent site/panic/data events match a normal debug session. Sending `go` without `resume` terminates with the end-site line and exit code 0 as before, and command-channel EOF exits 0 without that line. For non-negotiating clients (extension 0.36.0), `resume` and `resumes 1` are ignored as unknown lines, preserving prior bytes and exit behavior. |
| Editor hot reload | Optionally send `resumeload 1` right after `resumes 1`. The toolchain replies `{"event":"resumed","hotReload":true}` only when post-resume hot reload is available; subsequent `reload DIGEST` and per-revision sources match the normal debugger. Earlier toolchains ignore the new request and reply `{"event":"resumed"}`. |
| Out of scope | Resuming silent replay, native recordings, AST engine, and completed recordings (which have no stop site). |

VS Code extension 0.37.0 exposes this via `resumeAfterEnd` (default `false`) in replay configurations. [VS Code recording replay](../editors/vscode/README.md#recording-and-replaying-real-executions)

### Saving a Resumed Session as a New Recording

Adding `--record NEW.salrec` to debugger replay of an interrupted recording (`replay R [--sources-from DIR] [--input FILE] --debug [--editor] --record NEW.salrec`) saves the entire resumed session—from program start to the end of the resumed run—as a new recording (v1/v2, completed/interrupted/multi-revision), enabling seamless chains of stop → resume → stop → resume. Up to the end site, verified schedule events and input from the original recording are carried over, and after `resume`, real execution's events and input are appended. If the program saw EOF and then consumed more input after resuming, an input boundary is recorded at that point. The commands below reuse `"$SALUS"`, `"$GO"`, and `stopped.salrec` (stopped with `q` at the second line 12 stop) from the [Resuming section](#resuming-real-execution-from-the-end-of-an-interrupted-recording):

```sh
printf 'b 12\nc\nc\nresume\nc\nq\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --record "$GO/again.salrec"
"$SALUS" replay "$GO/again.salrec" --info
"$SALUS" replay "$GO/again.salrec" --input "$GO/input.txt"
printf 'c\nresume\nc\n' | "$SALUS" replay "$GO/again.salrec" --input "$GO/input.txt" --debug --record "$GO/whole.salrec"
"$SALUS" replay "$GO/whole.salrec" --info
"$SALUS" replay "$GO/whole.salrec" --input "$GO/input.txt"
printf 'c\nq\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --record "$GO/unused.salrec"
```

The first command passes the first stop of the breakpoint set during replay, resumes at the second stop (`[end of recording]`), and quits with `q` at the third stop. Stdout is `alpha` (with its newline) plus a blank line, exit code 0, and `again.salrec` is an interrupted recording ending at the third stop. The second command outputs (sequence 16 counted from session start):

```json
{"version":1,"engine":"mir","input":"external","events":0,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":0,"line":12,"column":9,"sequence":"16"}}
```

The third command replays up to that stop with identical stdout, `salus: reached the end of the interrupted recording: the session stopped at …/twice.sal:12:9 (task 1)`, and exit code 0. The fourth replays that recording, resumes at the end site, and runs to completion (`alpha`, `beta`, `6`, `[program finished]`, exit code 0). Because `whole.salrec` is a completed recording, the fifth command prints `{"version":1,"engine":"mir","input":"external","events":0}`, and the sixth (silent replay) produces stdout byte-identical to uninterrupted `debug`. Editor replay accepts the same option with identical negotiation (`ends 1`, `resumes 1`) and events (`"resumable":true`, `{"event":"resumed"}`) and no new events. Because the final command did not resume, it writes no file and appends one line to stderr:

```text
salus: no recording was saved: the replay did not resume past the end of the interrupted recording
```

| Case | Behavior |
|---|---|
| Not requested | Output, editor channel bytes, `--info`, and recording files of replay/resume/debug/recording without `--record` match the immediately preceding version (`96f646e`). Usage text gained two lines for this option and three description lines. |
| Accepted combinations | Valid only for `--debug` replay (terminal or editor, including `--sources-from` and `--input`, v1/v2) of an interrupted recording carrying a stop site. Replay without `--debug` (silent, `--engine`) or completed/multi-revision-completed recordings are rejected before reading sources/input with `replay --record requires --debug and an interrupted recording that records where it ended`, usage text, and exit code 2. Combining with `--info` or repeating gives `invalid or repeated replay option`. |
| Destination, key, and publishing | Same as `debug --record`. Destination is checked before program effects and external input reads; if it already exists (including the original recording itself), exits 2 with `recording already exists; choose a new filename` without starting. Key presence is checked during destination check (usually already present since the original recording was opened; created like `debug --record` if absent) and re-read at publish time (if externally rotated mid-session, the new recording uses the new key while the original opens only with the old key). Published at session end via a private temp file (`.salus-rec-*`) in the same directory and a non-overwriting link; a force-kill midway never exposes an incomplete destination though a temp file may remain. The original recording, key, and `--sources-from` store are read-only; pointing `--keep-sources` at the same store appends sources there. |
| Session end kinds | Normal return after resuming produces a completed recording with the result (replayable silently or with `--debug`); `E_RUNTIME` panic produces a completed recording with that file/line/column (replays with the same diagnostic and exit code 1). `q`, command EOF, or editor command-channel EOF produces an interrupted recording with the first stop site after resuming (`site`, panic stop, data-change stop, input wait, or before program start) under the same rules as `debug --record`, allowing chained replay-and-resume. Stopping immediately at the same site after resuming produces plaintext identical to the original recording (when the entry source's absolute path matches; passing a moved `--source` updates only that path). |
| Input | The new recording's input digest and byte count cover total bytes consumed across the entire session (prefix consumed up to the end site plus bytes read after resuming). If the original used external input, so does the new recording (requiring matching `--input` on replay). If the original embedded input (`--embed-input`), the new recording also embeds consumed bytes so it remains replayable without `--input`: post-resume reads without `--input` see EOF (embedding the same bytes as the original), while supplying `--input` also embeds additional bytes read from the remainder. For recordings ended at an input wait, even when one read spans the seam, every byte received by that read is recorded once. |
| Input boundaries | If the program observed EOF at the end of the recorded prefix and then read additional bytes after resuming, the recording stores that prefix byte count and the number of reads started up to resume. Replay delivers EOF at that position and supplies the next bytes on the first post-resume read. Prior boundaries are also carried over. If no new bytes are consumed, the observed EOF position is not stored separately. Earlier CLIs reject recordings with boundaries with `invalid or unsupported recording` (exit code 2). |
| When not published | Sessions ending without resuming (`q`/EOF before or at the end site, editor `go` without `resume` or channel EOF, `resume` sent only before the end site) save no file and append the unsaved notice line above to stderr, leaving exit code, stdout, and other stderr identical to replay without `--record`. Mismatches before the end site also exit 2 with their usual diagnostics followed by that final line (exact table below). |
| Multi-revision | The new recording preserves the original's swap points (sequence, revision, hash). Adding `--keep-sources DIR` copies verified sources of revision 1 and all replayed revisions into `DIR` upon resuming and appends new swap points for post-resume reloads. If existing revisions cannot be stored, it exits 2 with a diagnostic without publishing the new recording; if a new source cannot be stored, that reload is not applied. Multi-revision recordings saved this way replay with `replay NEW.salrec --sources-from DIR`. Omitting `--keep-sources` disallows post-resume reloads while inherited swap points replay from the existing store. |
| Editor | VS Code extension 0.38.0 passes this option via `resumeRecordFile` (alongside `resumeAfterEnd`) in replay configurations; stopping after resuming closes only the command channel to publish an interrupted recording. From 0.38.1, save status is reported based on the toolchain's exit code (notifying failure if another process creates the destination mid-session, or uncertainty if the toolchain terminates by signal after resume). [VS Code recording replay](../editors/vscode/README.md#recording-a-resumed-session-to-a-new-file) |
| Out of scope | Resuming silent replay, resuming completed recordings, native recordings, AST engine, and store key authentication. Windows builds do not support recording. Store cleanup is handled by [`salus sources`](#cleaning-up-the-source-store) below. |

Whether the unsaved notice (`salus: no recording was saved: the replay did not resume past the end of the interrupted recording`) is appended when a `--record` replay fails is listed below. When present, it is the last line of stderr, and all other bytes and exit codes match the same replay without `--record`:

| Failure | Notice line |
|---|---|
| Option usage error (missing `--debug`, completed recording, combined with `--info`, repeated) | No (usage error message) |
| Unreadable recording file, earlier interrupted recording without stop site | No (before accepting recording kind) |
| Destination already exists, destination directory unwritable | No (that message is the reason) |
| Entry source or imported module changed (`replay source has changed`), unreadable `--source` manifest | Yes |
| `--sources-from` is not a directory or mismatches recording, revision cannot be rebuilt | Yes |
| Input changed, unreadable, or required `--input` missing | Yes |
| Key preparation failure | Yes (untested; could not be reproduced since the key that opened the original recording exists) |
| Mismatch before end site (schedule, input, location, revision, early program exit) | Yes |
| Ended without resuming (exit code 0) | Yes |
| Post-resume publish failure (recording size or input-boundary cap, destination collision, etc.) | No (that message is the reason) |

#### Sessions Where Input Grew After Observing EOF

Using `"$GO/twice.sal"` from the example above, record a session that reads an unterminated `alpha` and stops, append a line `beta` to the same input file, and save the resumed session as a new recording:

```sh
printf 'alpha' > "$GO/eof-input.txt"
printf 'b 12\nc\nc\nq\n' | "$SALUS" debug --record "$GO/eof-stopped.salrec" --input "$GO/eof-input.txt" "$GO/twice.sal"
printf 'beta\n' >> "$GO/eof-input.txt"
printf 'c\nresume\nc\n' | "$SALUS" replay "$GO/eof-stopped.salrec" --input "$GO/eof-input.txt" --debug --record "$GO/eof-whole.salrec"
"$SALUS" replay "$GO/eof-whole.salrec" --info
"$SALUS" replay "$GO/eof-whole.salrec" --input "$GO/eof-input.txt"
```

Both the recording run and the final replay receive `alpha` on the first read and `beta` (with its newline) on the second read, printing `alpha\nbeta\n\n6\n` to stdout and exiting 0. `--info` outputs:

```json
{"version":1,"engine":"mir","input":"external","events":0,"inputBoundaries":1}
```

External-input replay reads only up to the bytes consumed by the recording. To store input inside the recording, add `--embed-input` to the recording `debug` command; pass the grown file via `--input` when resuming, and `--input` may be omitted when replaying the new recording. The boundary limit is 65,535. Terminal resume still prints the single `[resumed]` line and editor reply is `{"event":"resumed"}` (with `"hotReload":true` if hot reload was negotiated). Input devices producing new data after EOF during plain `debug --record` are outside the scope of this feature.

### Authenticating Source Stores with the Recording Key

Initialize an authenticated store on a new or empty directory with `--authenticate-sources`, using the same local `record.key` as execution recording encryption. Reusing an existing authenticated store with `--keep-sources` preserves authentication even if the flag is omitted. To switch an existing unauthenticated store that already contains sources to authenticated mode, record into a new directory.

```sh
printf 'c\n' | salus debug --record session.salrec --keep-sources kept-auth --authenticate-sources app.sal
salus replay session.salrec --info
salus replay session.salrec --sources-from kept-auth
salus sources kept-auth --keep session.salrec --require-source-auth
```

`.salus-source-auth` in an authenticated store holds a random store ID and an authentication tag. Each `DIR/<SHA-256>` file stores both an authentication tag and plaintext source; the filename is the source's SHA-256, and reading verifies both tag and hash. Tags use a subkey derived from the recording key, binding the source hash to the store ID. Any user who can read the store can still view plaintext sources and hashes, and file deletion or rollback to another valid store copy is outside the protection scope. A copy with the same ID and key can be opened at a different path.

A session writing to an authenticated store embeds that store ID inside the execution recording, and `--info` reports `"authenticatedSources":true`. Even non-reloaded recordings must open that store via `replay --sources-from DIR`, reading all sources from the authenticated store; even if original-path files remain intact, execution refuses to proceed without authenticated sources. You can also enforce store authentication for older recordings lacking a store ID via `--require-source-auth`. Missing store markers, invalid tags, or mismatched store IDs are rejected. When neither the flag, a recording store ID, nor a store marker is present, standard unauthenticated store rules apply. Earlier Salus versions cannot open recordings containing a store ID.

When resuming an interrupted recording via `replay --debug --record NEW.salrec` with `--keep-sources`, the output store receives both prior revisions and post-resume revisions. If the input store is authenticated, the output store must also be authenticated (either reusing the same store or creating a new authenticated store), and the new recording embeds the output store's ID. Omitting the output store writes a new recording bound to the existing authenticated store, while applying new revisions during the resumed session requires an output `--keep-sources`. If any required revision's sources cannot be stored, no authenticated new recording is written. On Linux, an input store with search-only permissions can be replayed, whereas reusing it for a new recording requires read permission on the directory for locking; to keep the input store's permissions unchanged, specify a separate readable/writable output store with `--keep-sources`.

In VS Code launch configurations, combine `keepSources` or `resumeKeepSources` with `authenticateSources: true` to create an authenticated store; replay can require authentication with `sourcesFrom` and `requireSourceAuth: true`. **Replay Execution Recording** automatically prompts for the store folder on recordings containing authentication metadata. The `salus.sources.requireAuthentication` setting requires authenticated stores for all previews and prunes of the cleanup command. [VS Code usage](../editors/vscode/README.md#pruning-a-per-revision-source-store)

### Cleaning Up the Source Store

Because per-revision source stores (`--keep-sources DIR`) are content-addressed, multiple recordings share sources and entries only accumulate across sessions. `salus sources DIR --keep R.salrec [--keep R2.salrec]… [--require-source-auth] [--prune]` takes one or more recordings to keep and outputs a single-line JSON report showing which sources those recordings can read via `replay --sources-from DIR` and which stored sources are unneeded by any of them. By default nothing is deleted; adding `--prune` deletes only the reported unneeded candidates. Reusing `"$SALUS"`, `"$WORK"`, `kept.salrec`, and `"$WORK/kept"` from the [per-revision store section](#storing-per-revision-sources-and-replaying-multi-revision-recordings):

```sh
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec"
printf 'module extra;\nfn main() {\n    io::println(7);\n}\n' > "$WORK/extra.sal"
printf 'c\n' | "$SALUS" debug --record "$WORK/extra.salrec" --keep-sources "$WORK/kept" "$WORK/extra.sal"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --keep "$WORK/extra.salrec"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec"
printf 'notes\n' > "$WORK/kept/README"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --prune
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --prune
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept"
```

The first command reports nothing to remove because `kept.salrec` uses all five sources (three from revision 1, `left.sal` from revision 2, `right.sal` from revision 3) and exits 0:

```json
{"recordings":[{"needed":5,"missing":[]}],"stored":5,"unneeded":[],"ignored":[]}
```

The second and third commands record an additional single-source program into the same store. Keeping both recordings gives `"stored":6`, `"unneeded":[]`; keeping only `kept.salrec` lists `extra.sal`'s source (named by `shasum -a 256 "$WORK/extra.sal"`) under `"unneeded"` without modifying the store. After placing `README`, `--prune` deletes only that candidate, lists it in `"removed"`, and leaves `README` untouched as `"ignored":[{"name":"README","reason":"name"}]`. Running `--prune` again yields `"unneeded":[]`, `"removed":[]` (idempotent). The final replay prints `2`, `2`, `20`, `200` with exit code 0 just as before cleanup.

| Case | Behavior |
|---|---|
| Needed sources | Every hash that replaying the recording with `--sources-from` may read from the store: all files of revision 1 (including entry source, read from the store if original files disappear) plus all files of each swap point's revision. Applies identically to v1/v2, completed/interrupted, and resumed recordings (`replay --record`). Even though non-multi-revision recordings (non-reloaded completed/interrupted recordings, `run --record`, built-executable recordings) do not read the store during replay, their revision 1 hashes are still counted as needed rather than 0, since keeping a recording should preserve its program's sources and revision 1 may be shared with multi-revision recordings. |
| Report | Single-line JSON on stdout. `recordings` (in `--keep` order) lists each recording's needed source count (`needed`) and any hashes missing from the store (`missing`). `stored` is the count of entries recognized as store-managed sources, `unneeded` lists hashes among them unneeded by any kept recording (deletion candidates, sorted by name), and `ignored` lists untouched entries with name and reason (non-printable-ASCII names use hex `nameHex` instead of `name`). With `--prune`, appends deleted hashes in `removed`. Paths and module names are never emitted. |
| Store-managed sources | In an unauthenticated store, only entries whose name is 64 lowercase hex digits, whose non-symlink-following type is a regular file, and whose content SHA-256 matches the name. All other entries are preserved with reason `name` (non-hash name, including `.salus-src-*` and `.salus-prune-*` temp files), `link`, `directory`, `special` (FIFO, socket, etc.), `content` (hash mismatch), or `unreadable`. Entries sharing device and inode with any kept recording or the recording key (including hard links) are excluded and reported as `kept-recording` or `recording-key`. |
| Source availability | In an unauthenticated store, `missing` contains only hashes for which replay cannot obtain matching bytes from the store: follows symlinks like replay while checking regular-file hashes without blocking on FIFOs. A symlink to a valid source appears only in `ignored`, whereas a mismatched file, symlink to one, or FIFO fails to satisfy the needed hash. |
| Authenticated stores | Triggered by `--require-source-auth` or any `--keep` recording carrying a store ID (multiple kept recordings with store IDs must agree). Adds `"authenticated":true` to the report, making only authenticated regular files eligible for pruning; the marker is preserved as `authentication-marker` and entries failing authentication as `authentication`. In authenticated mode, `missing` does not follow symlinks. |
| Unreadable recordings | If any `--keep` recording cannot be read (missing key, corruption, unknown format, missing file), exits 2 before opening the store with `salus: cannot determine the sources --keep recording N needs: reason; nothing was removed` (1-based index N), without creating a missing key. Older single-source multi-revision recordings lacking per-swap hashes (up through `b699fef`) report `it does not record the hashes of its reloaded revisions` in the same message since revision 2+ cannot be determined. |
| Store directory | Never created. Strips trailing `/` and opens once as a directory without following a final symlink (same as `debug --keep-sources`), performing all reads and deletions relative to that descriptor. Rejects symlinks or non-directories with `sources requires a directory that is not a symbolic link` and missing/unopenable directories with `cannot open the source store directory`, exit code 2. |
| Pruning | Under `--prune`, isolates each candidate in `unneeded` order via a non-overwriting rename to a random temp name `.salus-prune-*` in the same directory (`renameatx_np` with `RENAME_EXCL` on macOS, `renameat2` with `RENAME_NOREPLACE` on Linux), retrying up to 8 times on collision. Opens the isolated entry without following symlinks to verify it is a regular file, not the same file as a recording/key, and matches its original SHA-256, then unlinks the temp name. On verification or unlink failure, restores the original name non-destructively with `linkat` where possible and unlinks the temp name; if the original name reappeared or cleanup fails, reports the temp name in `isolated`. Any failure writes a report with `removed` (deleted so far) and `failed` (stopping entry), prints `salus: cannot remove a source from the store; "removed" lists the sources removed before it`, and exits 2. If all retries collide or the platform/filesystem does not support exclusive rename, leaves the candidate intact and reports the same way (appending `: exclusive rename is not supported` after `store` when unsupported). |
| Usage errors | Missing store or `--keep` reports `sources requires a source store directory and at least one --keep SESSION.salrec`; unknown options, missing argument after `--keep`, or repeated `--prune` report `invalid or repeated sources option` with usage text and exit code 2. There is no delete-all form. |
| Concurrency | `debug --record --keep-sources` and `replay --debug --record --keep-sources` hold a shared lock (`flock`) on the store directory from before writing sources until the new recording is published or the session ends, allowing multiple concurrent recording sessions on one store. `--prune` holds an exclusive lock from before scanning candidates (after validating `--keep` recordings) until pruning completes. The same directory shares one lock regardless of path spelling, and locks release on process exit. Contending locks do not block, exiting 2 with `source store is busy; retry after recording or pruning finishes` without emitting JSON or deleting anything. If the filesystem does not support locking, recording or pruning aborts with `cannot lock the source store directory`. |
| Reads and external changes | Preview and `replay --sources-from` do not take locks; to preserve recordings published after a preview, include them in `--keep`. Do not run pruning concurrently with older lockless Salus recording sessions or external tools that mutate names/contents regardless of locks. During isolation, the original name briefly disappears, and an interrupted prune may leave a temp file reported as `ignored` on the next run. |
| VS Code | **Salus: Clean Up Source Store** lets you select both the store and all recordings to keep (using **Select More Recordings from Another Folder…** to add more), choose **Preview** to inspect the report in the Output panel, and click **Continue Cleanup…** then **Delete Sources** to re-scan and prune unneeded sources. If the store is busy, retry after recording or pruning finishes; partial failures still display results so far and diagnostics in the Output panel. [Cleaning up in VS Code](../editors/vscode/README.md#pruning-a-per-revision-source-store) |
| Out of scope | Merging multiple stores, deleting recording files, and store authentication for native recordings. Windows builds do not support recording. |
| Existing behavior | Recording, replay, debug, `--info`, editor channel bytes, and recording files not invoking this command match the immediately preceding version (`2ad45b1`). Usage text gained one line for this command and eight description lines. |

### Execution Recording for Built Executables

Executables built with non-`--release` `salus build` (or by linking `emit-llvm` output directly with `libsalus_rt.a`) can record their own execution with `--record R.salrec` when the program does not perform `live_io` binary I/O. Binaries built with `--release` strip recording machinery (`CL-01`), enforce `RLIMIT_CORE=0` and fail-closed `Phi::reveal` audit logging (`SALUS_AUDIT_LOG`), and exit with code 2 if `--record` or `--embed-input` is passed (pass `--anti-attach` with `--release` to opt into non-dumpable / anti-attach hardening per `ADR-001` / B10). Recordable executables neither invoke an interpreter nor simulate execution; no compiler or source files are required, and the executable records the exact input it consumed, the task schedule and virtual clock chosen by the scheduler, and the outcome (return value or panic file/line/column) in the same format as `run --record`. Run from the repository root (using a fresh `mktemp -d` directory each time since existing recordings are never overwritten):

```sh
SALUS=./compiler/prototype/build/salus
WORK="$(mktemp -d)"
printf 'ACK\r\n\nBUSY\nSTOP\nOK\n' > "$WORK/replies.txt"
"$SALUS" build -o "$WORK/replies" examples/loops.sal
"$WORK/replies" --record "$WORK/replies.salrec" --input "$WORK/replies.txt" --embed-input
"$SALUS" replay "$WORK/replies.salrec" --info
"$SALUS" replay "$WORK/replies.salrec" --engine ast
"$SALUS" build -o "$WORK/infusion" examples/modules/infusion.salproj
"$WORK/infusion" --job-workers 2 --record "$WORK/infusion.salrec" < /dev/null
"$SALUS" replay "$WORK/infusion.salrec" --info --debug-sources 1
printf 'c\n' | "$SALUS" replay "$WORK/infusion.salrec" --debug
```

`replies` prints `accepted`, `retry`, `done` and exits 0 just as when not recording. `--info` outputs `{"version":1,"engine":"native","input":"embedded","events":0}`. Replay defaults to the MIR interpreter executing the same MIR and also accepts `--engine ast`, `--engine mir`, and `--debug`. The linked program `infusion` runs on 2 real CPU workers to produce a v2 recording, whose negotiated query outputs `{"version":2,"engine":"native","input":"empty","events":3,"sources":6,"debugger":true}` (an unnegotiated `--info` outputs `"debugger":false` like other v2 recordings). Debugger replay prints the same output followed by `[program finished]` and exits 0. Examples covering return values, panics, input modes, tasks, multiple modules, and rejections follow in the [subsections below](#recording-and-replaying-return-values-and-panics).

| Executable option | Meaning |
|---|---|
| `--record R.salrec` | Prepares the destination (must not exist, including symlinks, in a writable directory) and key before program effects, and publishes the completed recording via a non-overwriting link on exit. Stdout, audits, diagnostics, and exit code match an unrecorded run. |
| `--input FILE` | Program input file; reads stdin if omitted. In either case, records only the exact bytes actually read by the program (including CRLF and an unterminated final line) without blocking ahead for EOF. |
| `--embed-input` | Encrypts and embeds consumed plaintext (for synthetic data). Passing it without `--record` exits 2. |
| `--schedule ORDER` | Named schedule, defaulting to the `--schedule` passed at build time. |
| `--job-workers 0`/`N`/`auto`, `--job-worker-order …`, `--job-stats` | Same rules as standard task executables. Runs on the requested physical workers while recording the logical schedule, clock, and outcome (including the panic of the first logically scheduled job) regardless of worker count. |

The default entry source path (absolute), combined fingerprint of the loaded file bundle, and v2 per-file logical names and SHA-256 hashes come from metadata embedded in the executable at build time without embedding source text. Thus recording works even after moving or deleting sources after building, and replay accepts a matching tree via `--source newpath.sal` or `--source project.salproj`; if sources changed since building, replay exits 2 with `replay source has changed`. Panic columns are counted in Unicode scalar values just like other diagnostics: `/` in `    /* 한😀 */ 60 / n` <!-- doccheck-allow: hangul --> is column 17 (22 in UTF-8 bytes, 18 in VS Code's UTF-16 code units, converted only at the editor boundary). Failures at the same line and column in same-named modules (`west/common.sal`, `east/common.sal`) are distinguished by file index. On a double panic during destructor unwinding, only the second location is recorded once after the effects emitted by the first unwind, exiting with code 1.

| Case | Result |
|---|---|
| Normal return (including `unit`, 0, negative values) or language panic (`E_RUNTIME`, including deadlock, double panic, and cancellation cleanup) | Publishes the recording. Exit codes match unrecorded runs (0 or 1). |
| Existing destination, unwritable directory, unreadable input file, unsafe key directory, or invalid/repeated options | Exits 2 with no program output, creating no recording and leaving existing files untouched. |
| Combined with `--schedule-path` or `--expect-replay` fixed at build or run time | `--record requires an ordinary run with an optional named schedule`, exit code 2 (such runs are reproduced by exploration reports). |
| Native CPU worker pool limits (priority class accepted by no worker, 256 pending/running jobs, 64 MiB capture, pool startup failure) | Not replayable because reference executors (AST, MIR, `--job-workers 0`) lack these limits. Keeps the original diagnostic and exit code 1, appends `salus: no recording was saved: the native CPU worker pool stopped this run at a limit that replay does not have; the same run with --job-workers 0 does not use the pool`, and does not publish a recording. Running with `--job-workers 0` bypasses the pool and avoids these limits. |
| Worker-count-independent host failures (e.g., failing to start a task thread) | Keeps the original diagnostic and exit code, appends `salus: no recording was saved: this run stopped at a limit or failure of the host that replay cannot reproduce` (without promising `--job-workers 0` fixes it), and saves no recording. |
| Exceeding 16 MiB consumed input or 1,000,000 events, or publish race | Same errors and exit code 2 as `run --record`. |
| Running or building without recording options | Creates neither key nor recording file. Task-free executables do not parse arguments, as before. |

Recording files use the same `SALREC01` (single source) and `SALREC02` (linked) containers as `run --record`, setting native-producer flag 64 in the encrypted payload's flag byte. This flag never combines with MIR (4), reload (16), or interrupted (32) flags; such combinations and unknown flag (128) report `invalid or unsupported recording`. CLIs predating native recording reject this flag with the same message rather than misreading it as another kind. Interpreter recordings (`run --record`, `debug --record`) and their `--info` output remain byte-identical to before. IR emitted by earlier versions linked against this runtime keeps its old entry wrapper and does not accept `--record` (usage error on task executables; arguments ignored on scalar executables). VS Code's **Replay Execution Recording** opens native v1 in the debugger and opens native v2 like other v2 recordings according to query results (negotiated `"debugger":true` in the debugger, unnegotiated `"debugger":false` without). Editor menus to start executable recording, multi-revision executable recordings, and executable hot reload are deferred to later work. [VS Code recording replay](../editors/vscode/README.md#recording-and-replaying-real-executions)

#### Recording and Replaying Return Values and Panics

`examples/reply_balance.sal` reads device replies until an `END` line or EOF and returns `(ACK count - NAK count) * 100 / reply count` as `i32`. If there are zero replies, `balance`'s precondition `pre(count >= 1)` fails. The commands below reuse `"$SALUS"` and `"$WORK"` from above and embed synthetic input with `--embed-input`. [Reply balance example](../examples/reply_balance.sal)

```sh
"$SALUS" build --trace-result -o "$WORK/balance" examples/reply_balance.sal
printf 'ACK\r\nNAK\nNAK\nEND\nACK\n' > "$WORK/negative.txt"
printf 'ACK\nNAK\nEND\n' > "$WORK/zero.txt"
printf 'END\n' > "$WORK/none.txt"
"$WORK/balance" --record "$WORK/negative.salrec" --input "$WORK/negative.txt" --embed-input
"$WORK/balance" --record "$WORK/zero.salrec" --input "$WORK/zero.txt" --embed-input
"$WORK/balance" --record "$WORK/none.salrec" --input "$WORK/none.txt" --embed-input   # exit code 1
"$SALUS" replay "$WORK/negative.salrec" --info
"$SALUS" replay "$WORK/negative.salrec" --trace-result
"$SALUS" replay "$WORK/zero.salrec" --trace-result
"$SALUS" replay "$WORK/replies.salrec" --trace-result
"$SALUS" replay "$WORK/none.salrec" --engine ast   # exit code 1
```

An executable built with `--trace-result` writes a successful `main`'s return value to stderr. Because the return value is not the process exit code, even returning a negative number exits with code 0. All three recorded runs match unrecorded runs:

| Input file | stdout | stderr | Exit code |
|---|---|---|---|
| `negative.txt` | `replies 3, total -1` | `result i32:-33` | 0 |
| `zero.txt` | `replies 2, total 0` | `result i32:0` | 0 |
| `none.txt` | `replies 0, total 0` | ``examples/reply_balance.sal:29:5: [E_RUNTIME] precondition failed in `balance` `` | 1 |

All three recordings report `{"version":1,"engine":"native","input":"embedded","events":0}` in `--info`; return values and panic locations are omitted from `--info` and verified at the end of replay. `replay --trace-result` emits `result i32:-33` and `result i32:0` matching the recorded executables, and `replies.salrec` from above (whose `main` returns `void`) emits `result unit`. Panic recordings produce the same output, diagnostic, and exit code 1 across AST, MIR, and `--debug`. Because the replayer opens the recorded absolute entry path, the replayed diagnostic shows `…/examples/reply_balance.sal:29:5` rather than the build-time relative path. The precondition fails at `pre` on line 29, column 5: blanking line 29 removes the contract so the same input fails with `i32 division by zero` at `/` on line 31, column 17 (or line 30, column 17 if line 29 is deleted). The `ACK` after `END` in `negative.txt` is unread and therefore excluded from the recording.

Double panics—where a destructor fails while unwinding—are recorded the same way. `examples/cleanup_panic.sal` uses the input line count as the night shift's patient count; with 0 patients, the assertion on line 46 fails, and during unwinding `night`'s destructor divides by 0 for a second panic. [Cleanup panic example](../examples/cleanup_panic.sal)

```sh
"$SALUS" build -o "$WORK/shift" examples/cleanup_panic.sal
printf 'bed 1\nbed 2\n' | "$WORK/shift" 2>&1
"$WORK/shift" --record "$WORK/shift.salrec" < /dev/null 2>&1   # exit code 1
"$SALUS" replay "$WORK/shift.salrec" --info
"$SALUS" replay "$WORK/shift.salrec" 2>&1   # exit code 1
```

The first run prints `night patients 2` followed by `audit:close night`, `audit:night checks per patient 6`, `audit:close day`, `audit:day checks per patient 4` (starting from the later-created `night`) and exits 0. The empty-input recorded run prints `night patients 0`, `audit:close night`, and `examples/cleanup_panic.sal:25:30: [E_RUNTIME] double panic while unwinding: i32 division by zero` with exit code 1: the first panic (assertion on line 46) appears in neither diagnostic nor recording, only the second location is recorded once, and `day`'s destructor does not run. Because the program read only EOF, `--info` reports `{"version":1,"engine":"native","input":"empty","events":0}` and replay needs no `--input`, reproducing identical output, audits, absolute-path diagnostic, and exit code 1. Removing the assertion on line 46 makes the destructor's failure the first panic so unwinding continues through both `day` audit lines and exits with plain `i32 division by zero` rather than a double panic.

#### Choosing How to Record Input

`replies` (`examples/loops.sal`) from above ends its loop on `STOP` without reading the final `OK` line. Record the same executable from stdin and from `--input` and observe how replay reacts to different inputs:

```sh
"$WORK/replies" --record "$WORK/stdin.salrec" < "$WORK/replies.txt"
"$WORK/replies" --record "$WORK/file.salrec" --input "$WORK/replies.txt"
"$SALUS" replay "$WORK/stdin.salrec" --info
"$SALUS" replay "$WORK/stdin.salrec"   # exit code 2
"$SALUS" replay "$WORK/stdin.salrec" --input "$WORK/replies.txt"
printf 'ACK\r\n\nBUSY\nSTOP\n' > "$WORK/no-tail.txt"
printf 'ACK\n\nBUSY\nSTOP\nOK\n' > "$WORK/lf.txt"
"$SALUS" replay "$WORK/file.salrec" --input "$WORK/no-tail.txt"
"$SALUS" replay "$WORK/file.salrec" --input "$WORK/lf.txt"   # exit code 2
"$SALUS" replay "$WORK/replies.salrec" --input "$WORK/lf.txt"   # exit code 2
```

Both recording runs print `accepted`, `retry`, `done`, and both report `{"version":1,"engine":"native","input":"external","events":0}` in `--info`. Because external-input recordings store only the length and hash of consumed bytes, replaying without `--input` exits 2 with `salus: replay requires --input FILE with the original consumed bytes`. Supplying the original file—or `no-tail.txt` with the unread `OK` removed—replays the same three lines. `lf.txt`, which changed the first line's CRLF to LF, differs in the consumed prefix and exits 2 with `salus: replay input has changed` before any program output. Recordings with embedded input (`replies.salrec` above) replay without `--input`, and if `--input` is given, compare it against the embedded bytes and report the same error on mismatch.

| When recording | `input` in `--info` | When replaying |
|---|---|---|
| `--record R`, input via stdin (redirection, pipe, terminal) | `external` | `replay R --input same-bytes.txt`. If typed into the terminal, create a file with the exact same bytes. |
| `--record R --input FILE` | `external` | `replay R --input FILE` |
| Adding `--embed-input` to either mode above | `embedded` | `replay R`. Original input file is not needed. Reports `embedded` even if 0 bytes were read. |
| Recorded without `--embed-input` and read no input or only EOF (`cpu_jobs`, empty-input `cleanup_panic`) | `empty` | `replay R` |

#### Schedules and Worker Counts for Task Executables

`examples/cpu_jobs.sal` runs one channel task and two CPU jobs of different priorities in a single scope. Record the same executable across different named schedules and worker counts. [Tile sum example](../examples/cpu_jobs.sal)

```sh
"$SALUS" build -o "$WORK/tiles" examples/cpu_jobs.sal
"$WORK/tiles" --record "$WORK/tiles.salrec"
"$WORK/tiles" --schedule sender-first --job-workers 0 --record "$WORK/tiles-0.salrec"
"$WORK/tiles" --schedule sender-first --job-workers 2 --record "$WORK/tiles-2.salrec"
"$WORK/tiles" --schedule sender-first --job-workers auto --record "$WORK/tiles-auto.salrec"
"$SALUS" replay "$WORK/tiles-2.salrec" --info
"$SALUS" replay "$WORK/tiles.salrec" --engine mir --trace-tasks 2>&1 | grep job-start
"$SALUS" replay "$WORK/tiles-2.salrec" --engine mir --trace-tasks 2>&1 | grep job-start
```

All four runs print `tiles 10, 100, adjusted 115` and exit 0. The default-schedule (`receiver-first`) recording reports `"events":2`, while all three `sender-first` recordings report `{"version":1,"engine":"native","input":"empty","events":4}` regardless of worker count (0, 2, or auto). Although the program executes on physical workers, the recording captures logical scheduling, virtual clock, and results, so it is invariant to worker count. Replay follows the recorded schedule without passing `--schedule` again: the default-schedule trace shows `task=3 job-start priority=High` then `task=2 job-start priority=Low`, whereas the `sender-first` trace starts each job before the next submission (`task=2 job-start priority=Low` then `task=3 job-start priority=High`).

Programs whose return value depends on scheduling record that run's value. `examples/atomic.sal` returns 0 or 1 depending on whether the reader loads before the writer stores. [Atomic example](../examples/atomic.sal)

```sh
"$SALUS" build --trace-result -o "$WORK/atomic" examples/atomic.sal
"$WORK/atomic" --schedule store-first --record "$WORK/store.salrec"
"$WORK/atomic" --schedule load-first --record "$WORK/load.salrec"
"$SALUS" replay "$WORK/store.salrec" --trace-result
"$SALUS" replay "$WORK/load.salrec" --trace-result
```

The two recording runs write `result i32:1` and `result i32:0` to stderr and exit 0. Both report `"events":1` in `--info`, and replay reproduces each value without `--schedule`.

Runs stopped by a native CPU worker pool limit are not published. A priority class accepted by no worker can be reproduced with a single option:

```sh
"$WORK/tiles" --job-worker-order High --record "$WORK/limited.salrec"   # exit code 1, no recording saved
"$WORK/tiles" --job-workers 0 --record "$WORK/limited.salrec"
```

Because the first command runs one worker accepting only High jobs, no worker accepts the Low tile. It prints `examples/cpu_jobs.sal:20:11: [E_RUNTIME] no native worker accepts CPU job priority Low` (matching an unrecorded run) followed by `salus: no recording was saved: the native CPU worker pool stopped this run at a limit that replay does not have; the same run with --job-workers 0 does not use the pool`, exits 1, and does not create `limited.salrec`. Running to the same destination with `--job-workers 0` bypasses the pool and publishes the recording (`"events":2`). Combining both flags gives `salus: --job-workers must match the number of --job-worker-order lists` (exit code 2). The 256-job and 64 MiB capture limits emit the same notice. [Cross-engine comparison tests](../tests/g2/test_engines.py)

#### Replaying a Panic in an Imported Module in the Debugger

`examples/bag_timer/` is a three-file project that prints remaining infusion time for a 400 mL bag for each pump state line. The loader numbers entry source `main.sal` as 0, `pump/settings.sal` as 1, and `pump/bag.sal` as 2. `PAUSE` (rate 0) panics on division in file 2. [Project file](../examples/bag_timer/bag_timer.salproj)

```sh
"$SALUS" build -o "$WORK/bag" examples/bag_timer/bag_timer.salproj
printf 'RUN\r\nPAUSE\nFAST\n' > "$WORK/states.txt"
"$WORK/bag" --record "$WORK/bag.salrec" --input "$WORK/states.txt"   # exit code 1
"$SALUS" replay "$WORK/bag.salrec" --info --debug-sources 1
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --engine ast   # exit code 1
printf 'sources\npanic on\nc\nbt\nlocals\nc\n' |
  "$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --debug
```

The recording run prints `RUN 240 min` followed by `…/examples/bag_timer/pump/bag.sal:8:23: [E_RUNTIME] i32 division by zero` and exits 1 (executables built from `.salproj` use absolute paths in diagnostics). The v2 recording records the failure at file index 2, line 8, column 23; `FAST` after the panic is unread. The negotiated query reports `{"version":2,"engine":"native","input":"external","events":0,"sources":3,"debugger":true}`, and AST replay matches output, diagnostic, and exit code. In debugger replay, `sources` lists all three numbered files, `c` after `panic on` stops at `[panic] [E_RUNTIME] division pump.bag::minutes_left at …/pump/bag.sal:8:23`, `bt` shows `#0 pump.bag::minutes_left at …/pump/bag.sal:8:23` and `#1 main at …/main.sal:25:23`, and `locals` shows `remaining_ml: i32 = 400` and `rate_ml_per_hour: i32 = 0`. The final `c` emits the recorded diagnostic and exits 1. Setting a conditional breakpoint `b 2:8 if rate_ml_per_hour == 0` instead of `panic on` skips the `RUN` call and stops at line 8, column 5 on `PAUSE`.

#### Replaying After Moving or Modifying Sources

Built executables contain no source text. The replayer reads the recorded absolute entry path or `--source` and verifies that every file loaded by the loader matches its build-time bytes:

```sh
MOVED_BAG="$WORK/moved-bag"
cp -R examples/bag_timer "$MOVED_BAG"
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --source "$MOVED_BAG/bag_timer.salproj"   # exit code 1
printf '\n' >> "$MOVED_BAG/pump/settings.sal"
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --source "$MOVED_BAG/bag_timer.salproj"   # exit code 2
mkdir "$WORK/src"
cp examples/reply_balance.sal "$WORK/src/"
"$SALUS" build -o "$WORK/shipped" "$WORK/src/reply_balance.sal"
rm "$WORK/src/reply_balance.sal"
"$WORK/shipped" --record "$WORK/shipped.salrec" --input "$WORK/zero.txt"
"$SALUS" replay "$WORK/shipped.salrec" --input "$WORK/zero.txt"   # exit code 2
"$SALUS" replay "$WORK/shipped.salrec" --input "$WORK/zero.txt" --source examples/reply_balance.sal
```

The first replay against the moved copy emits the same output followed by `…/moved-bag/pump/bag.sal:8:23` (using the copy's path) and exits 1 for the recorded panic. Appending a blank line to file 1 (`pump/settings.sal`) exits 2 with `salus: replay source has changed` before reading program input—even for a non-panicking file or whitespace-only edit. The subsequent commands simulate a binary shipped without sources: `shipped` prints `replies 2, total 0` and records even after deleting its source. Replaying without `--source` exits 2 with `salus: cannot read recorded source; use --source FILE`, while passing the byte-identical repository file via `--source` replays with identical output and exit code 0.

#### Cases Where Recording Is Rejected

The commands below reuse the executables built above and the existing `replies.salrec`. The path for `examples/lost_update.sal` is the failing path found by [schedule exploration](#exploring-task-schedules-and-reproducing-failures):

```sh
"$WORK/replies" --record "$WORK/replies.salrec" --input "$WORK/replies.txt"
"$WORK/replies" --embed-input --input "$WORK/replies.txt"
"$WORK/replies" --input --record "$WORK/value.salrec"
"$SALUS" build -o "$WORK/lost" examples/lost_update.sal
"$WORK/lost" --schedule-path 'v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2' --record "$WORK/lost.salrec"
```

All four executable invocations exit 2 with no program output, creating no recording file and leaving existing files untouched:

| Command | stderr |
|---|---|
| Existing destination `replies.salrec` | `salus: recording already exists; choose a new filename` |
| `--embed-input` without `--record` | `salus: --embed-input requires --record` |
| `--record` in the value slot of `--input` | `usage: …/replies [--record SESSION.salrec [--embed-input] [--input FILE] [--schedule ORDER]]`. Task executables (`tiles`) print their own usage (`… [--record SESSION.salrec [--embed-input]]`). |
| Run pinned with `--schedule-path` | `salus: --record requires an ordinary run with an optional named schedule`. Running the same path without `--record` reproduces `examples/lost_update.sal:17:5: [E_RUNTIME] assertion failed` (exit code 1). Pinned-path runs are reproduced by exploration reports and `--expect-replay`, so they are not recorded. |

#### Linking `emit-llvm` Output Directly

An executable linked manually from `emit-llvm` output and the runtime archive records identically to `build`. IR emitted with `--no-salus-runtime` (linked without the archive) cannot record:

```sh
"$SALUS" emit-llvm examples/reply_balance.sal > "$WORK/balance.ll"
clang++ -pthread -Wno-override-module "$WORK/balance.ll" compiler/prototype/build/libsalus_rt.a -o "$WORK/balance-direct"
"$WORK/balance-direct" --record "$WORK/direct.salrec" --input "$WORK/negative.txt"
"$SALUS" replay "$WORK/direct.salrec" --input "$WORK/negative.txt" --trace-result
"$SALUS" emit-llvm --no-salus-runtime examples/reply_balance.sal   # exit code 2
printf 'module quiet;\nfn main() -> i32 { -12 }\n' > "$WORK/quiet.sal"
"$SALUS" emit-llvm --no-salus-runtime "$WORK/quiet.sal" > "$WORK/quiet.ll"
clang++ -Wno-override-module "$WORK/quiet.ll" -o "$WORK/quiet"
"$WORK/quiet" --record "$WORK/quiet.salrec"   # exit code 2
```

Directly linked `balance-direct` prints `replies 3, total -1` and records. Because `--trace-result` was not passed at build time, no `result` line appears; `--info` reports `{"version":1,"engine":"native","input":"external","events":0}`, and `replay --trace-result` prints `result i32:-33`. Passing `--no-salus-runtime` on `reply_balance` (which uses I/O) emits no IR and exits 2 with `salus: --no-salus-runtime: this program calls the Salus runtime; link the ordinary emit-llvm output with libsalus_rt.a or use salus build`. `quiet`, which makes no runtime calls, links without the archive; its entry point checks each argument only against `--record` and `--embed-input`, ignoring other arguments (`anything`, `--input x`) and exiting 0 when neither is present. If `--record` or `--embed-input` appears in any position, it exits 2 without creating a file, printing `salus: this executable was emitted with --no-salus-runtime and cannot record; build it with salus build, or link emit-llvm output without that option to libsalus_rt.a`. Building the same `quiet.sal` with `salus build` supports recording, and `replay --trace-result` prints `result i32:-12`.

## Additional CLI Subcommands (Scaffolding, Audits, Packaging & Evidence)

In addition to `check`, `run`, `build`, `emit-llvm`, `test`, `trace`, `verify`, `fmt`, `repl`, `debug`, `replay`, `pkg` (`verify`, `lock`, `add`, `remove`, `update`, `install`, `tree`, `list`, `vendor`), and editor helpers (`inspect`, `lsp`, `project`, `sources`), the CLI provides the following subcommands:

| Subcommand | Syntax & Purpose |
|---|---|
| `new` | `salus new [--template basic\|minimal\|service\|gateway] [--backend standalone\|kcenon] DIR` — Scaffolds a new Salus project. |
| `doc` | `salus doc [--json \| --markdown] FILE\|DIR` — Extracts documentation comments in JSON or Markdown format. |
| `lint` | `salus lint [--json] [--library] [--deny-warnings] [--include-stdlib] FILE` — Runs additional static safety and style lint checks (imported `salus.*` stdlib modules are skipped by default unless `--include-stdlib` is passed; direct linting of a stdlib file is unaffected). |
| `audit` | `salus audit [--json] [--library] [--backend standalone\|kcenon] [--safety-class A\|B\|C] FILE` — Summarizes `unsafe` blocks, `extern "C"` declarations, and plaintext markers. |
| `bindgen` | `salus bindgen [--json] HEADER.h` — Generates Salus `extern "C"` FFI binding declarations from a flat C FFI header (scalar C types, single-level pointers, file-scope `struct` forward/definition declarations, `typedef struct`, `#` preprocessor lines, `//`/`/* ... */` comments, and C11 `\`-newline splicing; unions, variadic parameters, function pointers, multi-level pointers, by-value `struct`/plain `char`, C11 trigraphs, inline C function definitions, and complex C declarators are outside the built-in scanner subset and require preprocessing or a flat C ABI header wrapper). |
| `units` | `salus units format [--kind dose\|measurement] VALUE UNIT` / `salus units parse-entry [--allow-alias a=b,...] ENTRY` — Formats and validates clinical unit expressions. |
| `coverage-matrix` | `salus coverage-matrix [--json] [--library] FILE` — Emits `salus.coverage_matrix.v1` JSON reporting per-function MIR decision points (`Op::Branch`), requirement/risk-control verification links, and `mir_digest` (`--library` omits `mir_digest`; `--json` accepted explicitly; no text/line coverage mode). |
| `sbom` | `salus sbom [--json] [--format cyclonedx\|spdx] [--backend standalone\|kcenon] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj\|FILE.sal` — Emits CycloneDX 1.5 or SPDX 2.3 SBOM output (`--kcenon-adapters`: `all\|pool\|container\|observability\|database\|network\|pacs`). |
| `provenance` | `salus provenance -b BINARY [--json] [--backend standalone\|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj\|FILE.sal` — Emits `salus.provenance.v1` JSON binding source, MIR, and binary digests. |
| `verify-binary` | `salus verify-binary --provenance PROV.json [--policy fail-closed\|degraded] BINARY` — Verifies a compiled binary digest against a `salus.provenance.v1` document. |
| `evidence` | `salus evidence --binary BIN --safety-class A\|B [--backend standalone\|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] [--usability-handoff FILE] -o OUT_DIR FILE.salproj\|FILE.sal` — Emits a `salus.evidence.v1` release verification bundle. |
| `seal` | `salus seal --consent ID [--retention 1..90] [--channel diag\|ops\|audit\|security] (--key-file FILE \| --key KEY \| SALUS_SEAL_KEY) -o BUNDLE INPUT` — Encrypts and seals a consented diagnostic bundle with AEAD. |
| `unseal` | `salus unseal (--key-file FILE \| --key KEY \| SALUS_SEAL_KEY) [--meta-only] [--now-unix SECS] BUNDLE` — Decrypts and authenticates a sealed diagnostic bundle. |

## Reading Diagnostic Locations and Fixing Examples

Diagnostics are printed to stderr in the format `file:line:column: [DIAGNOSTIC_ID] description`. Exit code 0 means success, 1 means a language diagnostic or runtime error, and 2 means a CLI argument or file read error. [Diagnostic IDs and implementation scope](../spec/diagnostics.md)

Copy the three error examples into the practice directory created earlier. First check `frame.sal` and open the line showing `5:33: [E_SPACE]`. Apply the fixes in the table below to the copies and execute each file with `run`:

```sh
cp tests/prototype/cases/*.sal "$salus_work/"
compiler/prototype/build/salus check "$salus_work/frame.sal"
```

| File, line, column | Diagnostic | Edit to make in the copy | Output after fix |
|---|---|---|---|
| [unit.sal:5:22](../tests/prototype/cases/unit.sal) | `E_UNIT` | Change `mass + elapsed` (adding mass and time) to `mass / elapsed` to compute mass per second. | `250 mg/s` |
| [frame.sal:5:33](../tests/prototype/cases/frame.sal) | `E_SPACE` | Insert `let aligned = Affine::<Ras, Lps>::flip_xy() * other;` before printing, and change the print expression to `origin.distance(aligned)`. | `0 mm` |
| [phi.sal:4:26](../tests/prototype/cases/phi.sal) | `E_PHI` | Replace the log line interpolating protected identifier `id` with `log::info("accepted");`. | `accepted` |

```sh
compiler/prototype/build/salus run "$salus_work/frame.sal"
```

## More Things to Try

- Change `name` in the first program to inspect interpolation results. [Running the greeting on all three executors](#printing-interpolated-strings-across-all-three-executors)
- After modifying the prototype, run `make -C compiler/prototype test` in an environment with Python 3 to run the CLI regression suite. Setup for the Rust comparison and diagnostics pilot is documented separately. [Regression tests](../tests/prototype/test_cli.py) · [Pilot facilitator guide](prereg/prototype-diagnostics-pilot.md#facilitator-execution-guide)
- To inspect function argument evaluation order and output right before runtime errors, build and run `python3 -IB tests/g2/test_prototype.py -v`. [G2 cases and expected results](prereg/g2-coverage.md)
- Use the radiology gateway, 4-panel viewer, and infusion rate examples along with `salus build --release` to explore the production language design. [Radiology gateway](../examples/radiology_gateway.sal) · [Viewer](../examples/viewer_4panel.sal) · [Infusion rate](../examples/infusion_rate.sal) · [Production toolchain design](../README.md#product-toolchain-design)
- If you edited examples in documentation, run `python3 -B tools/doccheck/check.py --syntax` from the repository root to verify example syntax, claim tags, and expected diagnostic markers, fixing any syntax errors at the reported original line and column. [Doccheck usage](../tools/doccheck/README.md)
