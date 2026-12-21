# `med.ops` Quarantined Imaging & Alert Reconciliation Dashboard TUI (`med_ops_tui`)

> **Language**: **English** | [한국어](README.ko.md)

A fullscreen TUI for `med.ops` quarantined imaging and alert reconciliation based on [ADR-011 (TUI Architecture)](../../docs/tui-architecture.md). It separates a **pure Salus deterministic UI state machine** from a **fixed-layout 2D ANSI frame renderer**, updating in place with an alternate screen and single-key input on an interactive TTY (`tui_app.sal`), while verifying 3-engine equivalence in non-TTY mode (`main.sal`).

## Screenshot (Live TTY Fullscreen)

![med_ops_tui screenshot](../../docs/images/tui/med_ops_tui.svg)

## Safety & UI Design Highlights

- **PHI Boundary**: Raw patient text is isolated in `Phi<str>`, and only surrogate identifiers (`IMG-ACC-101`, `ORD-ACC-101`) are shown on screen and in audit logs.
- **Hazardous Action Confirmation Gate**: Pressing `a` (assign) does not apply immediately; it enters `CONFIRM_ASSIGN`, displays the left and right identifiers side by side, and requires explicit `y`/`n` confirmation.
- **No Wildcards**: Bulk operations such as `a *` or `release *` are immediately rejected with `WILDCARD_FORBIDDEN`.
- **Idle Session Lock**: Entering `idle` immediately switches to `LOCKED` mode and hides all image and order identifiers.
- **No Color-Only Encoding**: Text indicators (`[OK ASSIGNED]`, `[WARN QUARANTINE]`, `[CONFIRM y/n]`, `[LOCKED]`) are always rendered alongside ANSI SGR color codes.

## Files

- `med_ops_tui.salproj` / `med_ops_tui.requirements.txt` — Project definition and traced requirements (`REQ-MOPS-001`–`003`)
- `tui/model.sal` — Deterministic UI state machine, `Phi<str>` masking, confirmation gate, and idle lock
- `tui/render.sal` — Fixed-layout 2D fullscreen ANSI frame renderer built on linear `Bytes`
- `tui_app.sal` — Real-time fullscreen TTY entry point built on `term::*` (alternate screen, single-key input, in-place refresh)
- `main.sal` — Non-TTY command-loop entry point for automated verification and 4 unit tests

## Running and Verification

```sh
# 1. Run fullscreen interactive TUI in a real terminal (Up/Down/j/k/a/y/n/l/u/q)
compiler/prototype/build/salus run --engine mir examples/med_ops_tui/tui_app.sal

# 2. Run non-TTY piped command stream
printf 'a\ny\nidle\nunlock\nq\n' | compiler/prototype/build/salus run examples/med_ops_tui/main.sal

# 3. Full 3-engine verification (AST / MIR / LLVM native)
compiler/prototype/build/salus verify examples/med_ops_tui/med_ops_tui.salproj
```
