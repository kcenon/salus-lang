# Pure-Salus Hybrid CLI + TUI Example (`hybrid_tui`)

> **Language**: **English** | [한국어](README.ko.md)

A canonical hybrid CLI + TUI application implemented **100% in pure Salus** using [`salus.tui`](../../stdlib/salus/tui.sal) and [`salus.cli`](../../stdlib/salus/cli.sal), demonstrating the `tui-vs-cli` model without any external terminal libraries:

- **CLI Mode (`UiMode::Cli`)**: Automatically selected whenever a positional target (`production`), `--no-tui` / `--cli`, or a non-interactive pipe/CI stream (`term::is_tty() == 0`) is used. Prints a single deterministic deploy summary line and exits cleanly.
- **TUI Mode (`UiMode::Tui`)**: Automatically selected in an interactive TTY with no positional target or override flag. Probes terminal capabilities (`tui::detect_caps()` for `NO_COLOR`, `TERM=dumb` ASCII fallback, and `DECSET 2026` synchronized updates), enters the alternate screen (`\x1b[?1049h`) via linear `Terminal` RAII ownership, renders responsive `tui::split_responsive` split panels (`tui::border_for_caps` with `BorderStyle::Round` or `BorderStyle::Ascii` fallback, target picker, `TextInputState`, `draw_gauge`, `draw_sparkline`, and on-screen keymap hints) with a double-buffered **cell-diff renderer** (`tui::Screen`), reflows on terminal resize (`SIGWINCH`), restores the terminal cleanly via `term::close`, and prints the final action to normal stdout.
- **Headless 3-Engine Testing (`tui::TestInput`)**: Verifies hybrid mode selection, multi-pane `Tab` focus switching, text editing, `Resize` reflow, compact vertical stacking with `NO_COLOR`/`TERM=dumb` ASCII fallback (`run_headless_with_caps`), incremental cell-diff bounds, and `Esc`/`Ctrl-C` cancellation across all three Salus engines (`AST`, `MIR`, and `LLVM Native`) without needing a TTY.

## Screenshot (Live TTY Fullscreen)

![hybrid_tui screenshot](../../docs/images/tui/hybrid_tui.svg)

### Capability Probing, Widgets & Compact ASCII Fallback

![salus.tui capabilities and TERM=dumb NO_COLOR fallback](../../docs/images/tui/salus_tui_capabilities.svg)

## Files

- `hybrid_tui.salproj` / `hybrid_tui.requirements.txt` — Project configuration and traced requirements (`REQ-HYBRID-TUI-001`–`003`)
- `app/deploy.sal` — Shared UI state, capability-aware `tui::Screen` layout/renderer (`split_responsive`, `draw_gauge`, `draw_sparkline`), `step_deploy`, and headless `run_headless` / `run_headless_with_caps` drivers
- `main.sal` — Hybrid CLI/TUI entry point (`tui::resolve_mode`, `tui::detect_caps`) and 4 unit tests
- [`stdlib/salus/tui.sal`](../../stdlib/salus/tui.sal) — Pure-Salus TUI standard library (`Buffer`, `Screen`, `Rect`, `Event`, widgets, `TestInput`)

## Running and Verification

```sh
# 1. Interactive fullscreen TUI in a real terminal (Up/Down/Tab/type/Enter/Esc/q)
compiler/prototype/build/salus run --engine mir examples/hybrid_tui/main.sal

# 2. One-shot CLI / scripted invocations (same binary)
compiler/prototype/build/salus run examples/hybrid_tui/main.sal -- production --note=rel1
compiler/prototype/build/salus run examples/hybrid_tui/main.sal -- --no-tui

# 3. Full 3-engine verification (AST / MIR / LLVM Native)
compiler/prototype/build/salus verify examples/hybrid_tui/hybrid_tui.salproj
```
