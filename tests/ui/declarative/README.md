# Declarative `.sal` Tests & Python Test Freeze Policy

This directory holds declarative compile-failure UI fixtures executed natively by `salus test` with zero Python wrapper code (see GitHub Issue `#420`). Companion 3-engine runtime fixtures live under [../../run/declarative/](../../run/declarative/).

## Supported Directives

| Directive | Placement | Behavior |
|---|---|---|
| `// expect-error: E_CODE[:COL] [in <relpath>:<line>[:<col>]] [substring]` | Inline on offending line, or standalone comment (`in <relpath>` standalone only) | Verifies compilation emits `E_CODE` (at that exact line when inline, optional exact 1-based column, or exact relative module path/line/column inside a `.case/` fixture) with optional message substring match, and fails on any unexpected diagnostic |
| `// stdin: LINE` | Standalone comment line | Appends `LINE\n` to fixture `stdin` (`stdin:` supplies a blank line; mutually exclusive with `stdin-file:`) |
| `// stdin-file: RELPATH` | Standalone comment line | Reads raw `stdin` bytes from a confined relative file under the fixture directory (rejects absolute paths and `..` traversal; mutually exclusive with `stdin:`) |
| `// expect-exit: N` | Standalone comment line | Checks process exit status (`0..255`), including `Result<void>` `Err` returning `1` (cannot combine `expect-exit: 0` with `expect-panic:`) |
| `// expect-stdout: LINE` | Standalone comment line | Appends `LINE\n` to the expected standard output buffer (`expect-stdout:` expects a blank line) |
| `// expect-stderr: LINE` | Standalone comment line | Appends `LINE\n` to expected normalized `stderr` (strips trailing harness `result ...` trace line and normalizes fixture-relative diagnostic paths) |
| `// expect-stderr-contains: SUBSTR` | Standalone comment line (repeatable) | Requires non-empty substring `SUBSTR` in normalized `stderr` |
| `// forbid-output: SUBSTR` | Standalone comment line (repeatable) | Forbids non-empty substring `SUBSTR` across `stdout` + normalized `stderr` (in run mode) or rendered diagnostics (when paired with `expect-error:`) |
| `// expect-audit: LINE` | Standalone comment line | Appends `LINE` to expected `audit:` records (without the `audit:` prefix) |
| `// expect-panic: [substring]` | Standalone comment line | Expects the program to trigger a runtime `E_RUNTIME` panic (and checks stderr substring when non-empty) |
| `// engines: ast\|mir\|native\|both\|list` | Standalone comment line | Constrains which execution engines run for run directives or `#[test]` fixtures (always intersected with CLI `--engines`, defaulting to `mir`; excluded cases report `unsupported` instead of `E_TEST_NONE`) |

Multi-file directory fixtures named `<case>.case/` (containing `main.sal` plus imported modules) are discovered as a single test case `<case>` using `<case>.case/` as the module root without executing companion modules as standalone tests.

## Running Locally (Zero Python Required)

```sh
compiler/prototype/build/salus test --engines=both tests/ui/declarative
compiler/prototype/build/salus test --engines=both tests/run/declarative
```

## Two-Engine Rule for Post-Freeze Features ([ADR-017](../../../docs/adr/adr-017-execution-engine-consolidation.md))

The AST interpreter is frozen as a bounded comparison engine (`#611`). Fixtures exercising post-freeze language features (implemented only in `typeck`, `mir_lower`, `mir_vm`, and `mir_llvm`) **must**:

1. Declare `// engines: mir, native` so `--engines=both` and `salus verify` compare MIR VM against native and report `without_ast` accurately instead of hitting `E_AST`.
2. Include **hand-derived expected output** (`// expect-stdout:`, `// expect-audit:`, `// expect-exit:`, or explicit hand-computed value assertions inside `#[test]`) because MIR-vs-native comparison alone cannot catch common-mode `mir_lower.cpp` bugs without an AST oracle.

Fixtures exercising the frozen feature set should omit `// engines: mir, native` so `--engines=both` and `salus verify` continue comparing all three engines (`ast`, `mir`, `native`).

## Python Test Freeze Policy

1. All **new** language, type, unit, ownership, diagnostic, and pure stdlib tests must be added as declarative `.sal` fixtures (`tests/ui/declarative/`, `tests/run/declarative/`, or `#[test]` modules).
2. Existing Python suites in `tests/prototype/` (such as `tests/prototype/test_cli.py`) are frozen against growth for standard language/runtime assertions and are only migrated incrementally when modifying those areas (Boy Scout rule).
3. Complex interactive pipe, debugger protocol, network/DICOM peer, and OS fault-injection tests remain in Layer 3 Python harnesses.
