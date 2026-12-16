# Declarative `.sal` Tests & Python Test Freeze Policy

This directory holds declarative compile-failure UI fixtures executed natively by `salus test` with zero Python wrapper code (see GitHub Issue `#420`). Companion 3-engine runtime fixtures live under [../../run/declarative/](../../run/declarative/).

## Supported Directives

| Directive | Placement | Behavior |
|---|---|---|
| `// expect-error: E_CODE [substring]` | Inline on offending line, or standalone comment | Verifies compilation emits `E_CODE` (at that exact line when inline) with optional message substring match, and fails if any unexpected diagnostic is emitted |
| `// expect-stdout: LINE` | Standalone comment line | Appends `LINE\n` to the expected standard output buffer (`expect-stdout:` expects a blank line) |
| `// expect-panic: [substring]` | Standalone comment line | Expects the program to trigger a runtime `E_RUNTIME` panic (and checks stderr substring when non-empty) |
| `// engines: ast\|mir\|native\|both\|list` | Standalone comment line | Constrains which execution engines run for `expect-stdout`/`expect-panic` or `#[test]` fixtures (intersected with CLI `--engines`) |

## Running Locally (Zero Python Required)

```sh
compiler/prototype/build/salus test --engines=both tests/ui/declarative
compiler/prototype/build/salus test --engines=both tests/run/declarative
```

## Python Test Freeze Policy

1. All **new** language, type, unit, ownership, diagnostic, and pure stdlib tests must be added as declarative `.sal` fixtures (`tests/ui/declarative/`, `tests/run/declarative/`, or `#[test]` modules).
2. Existing Python suites in `tests/prototype/` (such as `tests/prototype/test_cli.py`) are frozen against growth for standard language/runtime assertions and are only migrated incrementally when modifying those areas (Boy Scout rule).
3. Complex interactive pipe, debugger protocol, network/DICOM peer, and OS fault-injection tests remain in Layer 3 Python harnesses.
