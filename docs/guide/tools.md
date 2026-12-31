# Using the Tools

> **Language**: **English** | [한국어](tools.ko.md)

A single `salus` command handles checking, running, testing, traceability, formatting, and building. This document covers the commands used in everyday work. The debugger and execution recordings are covered separately in [Debugging and Execution Recording](debugging.md). All options are listed in `salus --help` and [Usage](../usage.md).

![Salus Developer & Verification Workflow](../images/diagrams/dev-workflow-lifecycle.svg)

## Command Overview

| Command | What it does |
|---|---|
| `salus new DIR` | Creates a starter Salus project (`--template basic\|minimal\|service\|gateway`, `--backend standalone\|kcenon`) |
| `salus check FILE` | Runs static checks only. Exits 0 with no output on success |
| `salus run FILE` | Checks and runs `main`. Use `--engine mir` to select the MIR interpreter |
| `salus build -o OUT FILE` | Builds a native executable (`--release` enables `-O3`, PIE, stack-protector, symbol stripping, and blocks trace/record hooks; requires `clang++`) |
| `salus emit-llvm FILE` | Emits LLVM IR lowered from checked MIR (`--release` strips debug/trace/record hooks per `CL-01`; `--no-salus-runtime` for runtime-free code) |
| `salus pkg SUBCMD` | Manages package dependencies, `salus.lock`, and vendoring (`verify`, `lock`, `add`, `remove`, `update`, `install`, `tree`, `list`, `vendor`, e.g., `salus pkg verify FILE.salproj`) |
| `salus test [FILE\|DIR]` | Runs `#[test]` functions |
| `salus trace [FILE\|DIR]` | Checks links between requirement IDs, implementations, and tests |
| `salus verify FILE.salproj` | Runs check + trace + three-engine tests in one step |
| `salus coverage-matrix FILE` | Emits `salus.coverage_matrix.v1` JSON with per-function MIR decision points (`Op::Branch`), verified requirement/risk-control links, and `mir_digest` (`--library` omits `mir_digest`; `--json` accepted explicitly; no text/line coverage mode) |
| `salus fmt FILE` | Prints formatted source code (`--write` edits in place; `--check` exits 1 if unformatted) |
| `salus doc FILE\|DIR` | Extracts documentation comments (`--json` \| `--markdown`) |
| `salus lint FILE` | Runs extra static safety/style lints (`--json`, `--deny-warnings`) |
| `salus audit FILE` | Audits `unsafe` blocks, `extern "C"` declarations, and plaintext markers (`--safety-class A\|B\|C`) |
| `salus bindgen HEADER.h` | Generates Salus `extern "C"` FFI binding declarations from a flat C FFI header (scalar types, single-level pointers, `struct`/`typedef struct`, `#` directives, comments, and `\`-newline splicing; preprocess headers using unsupported C extensions or inline definitions) |
| `salus units [SUBCMD]` | Formats and checks clinical unit inputs (`units format`, `units parse-entry`) |
| `salus repl [FILE]` | Evaluates expressions interactively |
| `salus debug FILE` | Launches the MIR source debugger |
| `salus replay REC.salrec` | Replays a recorded execution |
| `salus sources DIR --keep REC.salrec` | Finds source files in a replay source store not needed by any recording (deletes only when `--prune` is passed) |
| `salus inspect FILE` | Emits symbol, type, and reference information as JSON for editors |
| `salus lsp [--stdio]` | Starts the Language Server Protocol (LSP) stdio server for editors |
| `salus project FILE.salproj` | Emits resolved entry source, check scope, and requirements paths as JSON |
| `salus sbom FILE` | Generates CycloneDX 1.5 or SPDX 2.3 SBOM (`--format`, `--backend`, `--kcenon-adapters`, `--kcenon-lock`) |
| `salus provenance -b BIN FILE` | Generates `salus.provenance.v1` JSON binding source, MIR, and binary digests |
| `salus verify-binary --provenance PROV BIN` | Verifies a built binary against its provenance digest (`fail-closed` / `degraded`) |
| `salus evidence --binary BIN ...` | Generates release qualification evidence manifest (`salus.evidence.v1`, Class `A\|B`) |
| `salus seal ... -o BUNDLE INPUT` | Encrypts and seals a consented diagnostic bundle (AEAD) |
| `salus unseal ... BUNDLE` | Decrypts and verifies a sealed diagnostic bundle (`--meta-only` inspects header) |

Run `salus --help` to see all options.

The `FILE` argument accepts either a `.sal` source file or a `.salproj` project file.

Exit codes have consistent meanings across commands:

| Code | Meaning |
|---|---|
| 0 | Success |
| 1 | Source diagnostic, failed test, or runtime panic |
| 2 | Tool or environment problem such as invalid options, unreadable files, or replay mismatch |
| 3 | Schedule exploration hit its limit before finishing |

## Checking

```sh
salus check app.sal                     # Report only the first error
salus check --max-errors 50 app.sal     # Report up to 50 independent errors
salus check --library units.sal         # Check a library module without main()
```

`run`, `build`, `test`, and `debug` all run the same static checks first. A program that fails checking does not execute.

## Formatting and reading quantities

`salus units format 30.0400 mg` prints `30.04 mg`. Use `--kind measurement` before the value to retain the fractional digits, including trailing zeros. The default is `dose`. Specify the kind at most once.

`salus units parse-entry '30.0400 mg'` returns JSON with `dose_display`, `measurement_display` and `unit`. Supply one line with a value and an explicit unit. Spaces around operators are allowed. Attach an exponent to its symbol, as in `kg/m2`. Empty units and detached exponents such as `mg 5` produce `E_UNIT` and exit 1.

`--allow-alias` selects whole-unit spellings before parsing. For example, `salus units parse-entry --allow-alias 'ml=mL,mmHg=mm[Hg]' '10.0 ml'` uses `mL`. The only supported pairs are `ml=mL`, `mmHg=mm[Hg]` and `mcg=ug`. The parser already recognizes `mcg`. Selecting the last pair also changes its output spelling to `ug`.

**Compatibility change.** Earlier versions allowed arbitrary replacements, including changing a recognized unit without converting the value. Unsupported, repeated or malformed pairs now exit 2, even if the entry uses another unit. For scale changes use an explicit conversion in [Salus source](safety.md).

## Choosing an Execution Mode

```sh
salus run app.sal                       # MIR interpreter (default)
salus run --engine ast app.sal          # AST interpreter
salus run --input data.txt app.sal      # Read from file instead of stdin
salus run --trace-tasks app.sal         # Log task schedule events to stderr
salus run --trace-result app.sal        # Log main() return value to stderr
salus build -o app app.sal && ./app
```

You can override the compiler used for native builds with the `SALUS_CLANGXX` environment variable. `salus build --sanitize-native` builds an executable with ASan and UBSan enabled (first run `make -C compiler/prototype all sanitized-runtime`).

## Testing

Mark a zero-argument function with `#[test]` to define a test. Both synchronous and asynchronous functions are supported. Returning normally passes; panicking on an assertion or contract fails. A file containing only tests does not need a `main` function.

```sh
salus test examples/logic.sal                                   # Run on MIR (default)
salus test --engines=both examples/logic.sal                    # Cross-check AST, MIR, and native
salus test --list examples/logic.sal                            # List test names and locations
salus test --filter zero_groups_skip_division examples/logic.sal
salus test --json examples                                      # Run entire directory and emit JSON
```

```text
passed zero_groups_skip_division (examples/logic.sal:16)
passed group_size_boundary (examples/logic.sal:21)
2 passed, 0 failed, 0 errors
```

`--engines=both` runs each test separately on all three engines and compares standard output, audit logs, return values, and panic locations byte-for-byte. Any mismatch reports `E_TEST_DIFF`. Because this verifies that behavior observed in the interpreter matches the compiled binary, running with this option before committing is recommended.

Each test starts with empty input and a fresh schedule. Pass `--input FILE` if a test requires input.

## Requirements Traceability

Annotating source code with requirement and risk-control IDs lets the tool locate which functions implement them and which tests verify them.

```salus
module batch;

#[req("REQ-BATCH-SIZE")]
#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]
export fn accepts_count(count: i32) -> bool {
    count >= 1 && count <= 8
}

fn main() {
    io::println(accepts_count(8));
}

#[test]
#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]
fn accepts_endpoints() {
    assert(accepts_count(1));
    assert(accepts_count(8));
}

#[test]
#[verifies("RC-CAPACITY")]
fn rejects_outside_range() {
    assert(!accepts_count(0));
    assert(!accepts_count(9));
}
```

```text
true
```

| Attribute | Target | Meaning |
|---|---|---|
| `#[req("ID")]` | Implementation function | This function implements the requirement |
| `#[risk_control("ID", hazard = "HZ-...")]` | Implementation function | This function implements the risk control for the named `hazard` |
| `#[test]` / `#[test("TEST-ID")]` | Test function | Marks a test function and optionally assigns a unique test case ID |
| `#[verifies("ID", ...)]` | `#[test]` function | This test verifies the listed IDs |

```sh
salus trace examples/traceability.sal                                        # Show impl and test locations per ID
salus trace --requirements ids.txt examples/traceability.sal                 # Verify all listed IDs are implemented and tested
salus trace --evidence e2e.json examples/traceability.sal                    # Include external E2E/CI evidence (salusEvidence: 1)
salus test --verifies RC-CAPACITY --engines=both examples/traceability.sal   # Run tests verifying a specific ID
salus test --test-id UT-01 --engines=both examples/traceability.sal          # Run the test carrying #[test("UT-01")]
```

```text
RC-CAPACITY [risk_control, hazard=HZ-OVERFLOW]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
  test examples/traceability.sal:22:4 rejects_outside_range
REQ-BATCH-SIZE [requirement]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
2 IDs, 0 issues (static links)
```

A requirements list file is a UTF-8 text file with one ID per line; `#` comments and inline metadata (`# group=F-01,F-02`, `# parent=ID`, `# kind=external|requirement`) are supported. If a listed ID has no implementation (and is not `kind=external`), `E_TRACE_IMPLEMENTATION` is reported; if it has neither a `#[test]` nor a passing `--evidence` entry, `E_TRACE_TEST` is reported, and the exit code is 1. Duplicate `#[test("ID")]` or evidence test IDs emit `E_TRACE_DUPLICATE_TEST_ID`, unknown IDs in `--evidence` emit `E_TRACE_EVIDENCE_UNKNOWN_ID`, malformed evidence JSON emits `E_TRACE_EVIDENCE`, and failed external evidence emits `E_TRACE_EVIDENCE_FAILED`.

`trace` only verifies that **static links exist**. Determining whether a test adequately verifies its requirement remains a human judgment.

### Finding Tests to Rerun After Code Changes

```sh
salus trace --impact 970f286..b6912f6 examples/traceability.sal
```

This reports functions modified between two Git commits, the IDs linked to them, and the tests that should be rerun. It follows call relationships (including contracts and destructors) and ignores functions with only comment or whitespace changes. Uncommitted edits are not compared. Range notations `REV`, `BASE..TIP`, and `BASE...TIP` are supported.

## Project Files (.salproj)

Use a `.salproj` file to share the entry file and verification scope across your team, CI, and editor.

```salproj
entry "app.sal";                        // Required: entry source file
checks ".";                             // Files/dirs scanned by test and trace (defaults to entry)
requirements "requirements.txt";        // List of requirement IDs to implement and verify
report "dist/report";                   // Optional: emit build/verification report bundle into DIR
report_format "both";                   // Optional: "json", "markdown", "html", "both" (json+md, default), or "all"
```

Paths are resolved relative to the directory containing the `.salproj` file. The directory containing `entry` becomes the module root.

```sh
salus run examples/traceability.salproj                                 # Execute the project entry source
salus build --release -o dist/app examples/traceability.salproj         # Build native binary (+ report when report is set)
salus build --report dist/report --report-format all examples/traceability.salproj  # Emit build-report.{json,md,html} + companions
salus verify examples/traceability.salproj                              # Check + trace + three-engine tests
salus verify --evidence e2e.json examples/traceability.salproj          # Check + trace with external evidence + tests
salus verify --report dist/vrep --report-format all --binary dist/app examples/traceability.salproj  # Emit verification-report.{json,md,html}
salus project examples/traceability.salproj                             # Emit resolved manifest paths as JSON
```

When `report` is configured in `.salproj` or passed via `--report DIR`, `salus build` emits `build-report.json`, `build-report.md`, and/or self-contained offline `build-report.html` (according to `report_format`: `"json"`, `"markdown"`, `"html"`, `"both"` [default JSON+Markdown], or `"all"`) alongside companion `audit.json`, `sbom.cdx.json`, `provenance.json`, and `trace.json` files. All primary and companion artifacts use portable relative and `stdlib/salus/...` paths with project-vs-stdlib audit counts (`--no-report` disables generation, `--verify-reproducible` runs a host `--release` comparison, and `--strict-report` fails the build on traceability or reproducibility errors). Passing `--report DIR` to `salus verify` emits `verification-report.{json,md,html}` plus `tests.json` and the same companion artifacts, recording the exact engines that ran per test case and how many cases ran without AST comparison. `verify` is convenient as a single-line CI check. It checks the entry source, verifies traceability links when `requirements` is set, and compares test results across each case's supported engines (AST, MIR, and native by default). If no tests are found, it fails with `E_TEST_NONE`.

## Formatting

```sh
salus fmt app.sal                       # Print formatted source to stdout
salus fmt --write app.sal               # Format and overwrite in place
salus fmt --check app.sal               # Exit 1 if formatting differs (for CI)
salus fmt --indent-width 2 --stdin < app.sal
```

The default indentation is 4 spaces. Use `--indent-width 1` through `16` or `--use-tabs` to customize it. Use `--write` to update the file cleanly in place, or omit it to inspect formatted output on stdout.

## Interactive Interpreter (REPL)

```sh
salus repl examples/prototype.sal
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

| Input | Action |
|---|---|
| Expression, `let name = expr` | Evaluates and keeps bindings. Adding a trailing `;` suppresses printing the result |
| `:type expr` | Shows the type without executing |
| `:own name` | Shows ownership state (`copy`, `owned`, `moved`, `partially moved`) |
| `:load path` | Checks a module and opens a fresh scope |
| `:reset` | Clears bindings and restarts in the same module |
| `:{` ... `:}` | Multi-line input block |
| `:trace on` / `:trace off` | Toggles task schedule event output |
| `:help`, `:quit` | Shows help or exits |

By default `salus repl` runs on the persistent MIR VM (`--engine mir`); pass `--engine ast` to use the frozen AST comparison interpreter. Inputs with type or ownership errors are not executed. String and protected-value results are displayed as `<masked>` (and `Secret<T>` as `<secret>`). `salus repl --engine native module.sal` compiles functions to native code before calling them and lets you replace function bodies with `:reload`. [Native REPL hot reload](../usage.md#hot-reloading-function-bodies-in-the-native-repl)

## Delegating Code to AI

When asking an AI to write a Salus function, provide three things:

1. The module declaration for the first line (for example, `module study;`)
2. The function signature: parameter and return types and units
3. Boundary conditions: whether endpoints are inclusive and how empty input should be handled

Check the generated code first with `salus check --library`, then add `#[test]` cases covering boundary values and run `salus test --engines=both`. Prompt examples and measured results are in [Usage](../usage.md#delegating-salus-function-authoring-to-ai).
