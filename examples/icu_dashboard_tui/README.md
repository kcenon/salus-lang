# ICU Multi-Bed Vital Monitor Dashboard TUI (`icu_dashboard_tui`)

> **Language**: **English** | [한국어](README.ko.md)

A fullscreen Intensive Care Unit (ICU) multi-bed vital monitor TUI built on [ADR-011 (TUI Architecture)](../../docs/tui-architecture.md). It implements vital-sign severity levels (`CRITICAL`/`WARN`/`NORMAL`) across three beds, re-alarm reset after acknowledgment, Hangul (CJK) display-width calculation, and fixed-layout in-place screen updates (`tui_app.sal`).

## Screenshot (Live TTY Fullscreen)

![icu_dashboard_tui screenshot](../../docs/images/tui/icu_dashboard_tui.svg)

## Safety & UI Design Highlights

- **Re-alarm guarantee (`RC-ICU-REALARM`)**: Even if a bed's alarm has already been acknowledged (`ack`), a new acute deterioration (`worsen`) resets `acked` to `false` so it surfaces again as an unacknowledged critical alarm.
- **Hangul (CJK) display-width calculation**: `display_width()` in `dash/layout.sal` distinguishes UTF-8 byte length from terminal cell width (1 cell for ASCII, 2 cells for Hangul).
- **Color + text redundancy**: Always renders `[CRIT]`, `[WARN]`, `[OK]` and `(NEW)`/`(ACK)` text markers alongside ANSI color codes.

## Files

- `icu_dashboard_tui.salproj` / `icu_dashboard_tui.requirements.txt` — Project configuration and traced requirements (`REQ-ICU-001`~`003`)
- `dash/beds.sal` — 3-bed state model, severity evaluation, and acknowledge/re-alarm transitions
- `dash/layout.sal` — UTF-8/CJK display-width calculation and fixed-layout 2D fullscreen ANSI renderer
- `tui_app.sal` — Real-time fullscreen TTY entry point based on `term::*` (single-key controls `1/2/3/a/w/q`)
- `main.sal` — Non-TTY command-loop entry point for automated verification and 3 unit tests

## Running and Verification

```sh
# 1. Run fullscreen interactive TUI in a real terminal (1/2/3, a, w, q)
compiler/prototype/build/salus run --engine mir examples/icu_dashboard_tui/tui_app.sal

# 2. Run non-TTY piped simulation
printf 'ack\nworsen\nq\n' | compiler/prototype/build/salus run examples/icu_dashboard_tui/main.sal

# 3. Full 3-engine verification (AST / MIR / LLVM native)
compiler/prototype/build/salus verify examples/icu_dashboard_tui/icu_dashboard_tui.salproj
```
