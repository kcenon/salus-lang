# 4-Panel Image Viewer Deterministic State Model TUI (`viewer_state_tui`)

> **Language**: **English** | [한국어](README.ko.md)

A fullscreen 4-panel image viewer (3 MPR planes + 3D) TUI based on [ADR-011 (TUI Architecture)](../../docs/tui-architecture.md). It implements the **deterministic UI model (Display List)** from the long-term GUI design example ([viewer_4panel.sal](../viewer_4panel.sal)) with in-place refresh over a fixed 4-quadrant layout (`tui_app.sal`).

## Screenshot (Live TTY Fullscreen)

![viewer_state_tui screenshot](../../docs/images/tui/viewer_state_tui.svg)

## Safety & UI Design Highlights

- **Explicit LPS/RAS Coordinate Transform (`RC-VWR-FRAME-EXPLICIT`)**: Explicitly converts the crosshair shared across all 4 panels (`Point3<Lps>`) via `Affine::<Lps, Ras>::flip_xy()`, preventing left-right flip errors at compile time.
- **Window/Level Presets**: Deterministically handles `lung` (W1500/L-600), `bone` (W2000/L300), `brain` (W80/L40), and `soft` (W400/L40) preset switching as well as axial slice stepping (`z+`/`z-`).
- **Immediate Blanking on Patient Context Switch (`RC-VWR-CONTEXT-BLANK`)**: When `switch` changes the patient context, `context_verified = false` immediately blanks all clinical coordinates and presets, renders only the `[BLANKED]` banner, and blocks viewport manipulation until `verify` is issued.

## Files

- `viewer_state_tui.salproj` / `viewer_state_tui.requirements.txt` — Project definition and traced requirements (`REQ-VWR-001`–`003`)
- `view/viewport.sal` — Shared crosshair, LPS↔RAS transform, presets, and patient-context blanking state machine
- `view/display_list.sal` — Fixed 4-quadrant fullscreen 2D Display List renderer
- `tui_app.sal` — Real-time fullscreen TTY entry point built on `term::*` (`1/2/3/4`, `Up/Down`, `s/v/q`)
- `main.sal` — Non-TTY command-loop entry point for automated verification and 3 unit tests

## Running and Verification

```sh
# 1. Run fullscreen interactive 4-panel TUI in a real terminal
compiler/prototype/build/salus run --engine mir examples/viewer_state_tui/tui_app.sal

# 2. Run non-TTY piped simulation
printf 'lung\nz+\nswitch\nverify\nq\n' | compiler/prototype/build/salus run examples/viewer_state_tui/main.sal

# 3. Full 3-engine verification (AST / MIR / LLVM native)
compiler/prototype/build/salus verify examples/viewer_state_tui/viewer_state_tui.salproj
```
