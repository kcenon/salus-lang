# Salus TUI Architecture and `term::*` API Specification (ADR-011)

> **Language**: **English** | [한국어](tui-architecture.ko.md)

> Before embarking on the GUI foundation ([08 §8.14](08-roadmap.md#814-gui-support-plan)), this document defines a **deterministic UI model (Display List)** and a **Zero-SOUP terminal runtime (`term::*`)** as a bridge between the v1 reconciliation CLI (`med.ops`) and the long-term GUI.

## 1. Purpose and Design Scope

[08 §8.14](08-roadmap.md#814-gui-support-plan) specifies that v1 product UIs are built outside Salus, while operator interfaces provided directly by Salus (the `med.ops` reconciliation CLI) must adhere to IEC 62304, IEC 62366-1, and PHI display policies. Meanwhile, the long-term GUI foundation requires managing SOUP scope, IME/accessibility/HiDPI, and recording/replaying deterministic Display Lists and input event streams.

The TUI (Terminal User Interface) is the minimal precursor stage between these two:

1. **Zero-SOUP**: Built exclusively with POSIX OS native APIs (`termios`, `poll`, `ioctl(TIOCGWINSZ)`) and ANSI/VT100 escape sequences, without external terminal libraries such as `ncurses` (POSIX-only per [ADR-013](adr/adr-013-posix-v1-platform-policy.md); native Windows targets are out of scope).
2. **Deterministic 3-Engine Verification**: Separates UI state transitions and frame rendering (`State -> Bytes`) into pure Salus modules so byte-for-byte equivalence across AST, MIR, and LLVM native can be verified with `salus verify`.
3. **Linear-Ownership Safe Recovery**: Treats the terminal handle (`Terminal`) as a linear resource identical to `TcpListener`, `TcpStream`, and `Bytes`, guaranteeing raw-mode exit, alternate-screen leave, and cursor restoration even on panic or unwind.
4. **Early Validation of Medical UI Safety Rules**: Validates `Phi<T>` display boundaries, side-by-side identifier comparison, confirmation steps, idle session lock, and Hangul display-width calculation before GUI work begins.

## 2. Two-Layer Architecture

The Salus TUI strictly separates the **deterministic UI model layer** from the **thin terminal backend layer**.

![Two-Layer TUI Architecture & Terminal Safety Contract](images/diagrams/tui-two-layer.svg)

| Layer | Responsibility & State | Verification Method |
|---|---|---|
| **Layer 1 (Tier 0): UI Model & Framebuffer** | Pure Salus (`AppState + UiEvent -> AppState`), `render_frame`, `Phi<T>` masking, Hangul width, non-color `[CRIT]`/`[WARN]` tags | Byte-identical 3-engine equivalence (`salus verify` across AST, MIR, Native) |
| **Layer 2 (Tier 1): Runtime `term::*` Driver** | `Terminal` linear RAII resource, alternate screen (`\x1b[?1049h`), raw `termios`, non-blocking `poll` events (`0`/`1099`/`2000`) | Static check/lint + virtual PTY integration & panic `restore()` contract tests |

Under this separation:

- The **model layer** is covered by 3-engine equivalence verification via `salus verify` and `tests/prototype/test_examples.py`.
- The **terminal backend entry point** is managed under the `network` role (automated static checking and formatting, with dedicated smoke tests for real TTY execution), just like the real-socket entry points in `examples/dicom/` and `examples/mllp_bridge/`.

## 3. Staged Composition: Tier 0 vs Tier 1

### 3.1 Tier 0 — Line-Driven TUI Runnable Immediately on the Current Compiler

Even on the current prototype compiler, ANSI/VT100 escape strings (`ESC[...]`) can be constructed with `bytes::push(buf, 27)` and `bytes::to_text(buf)`, printed via `io::println`, and driven by command-line input via `io::read_line()`.

- **What is possible**: Deterministic 2D frame/row buffer generation, ANSI SGR colors and emphasis, `med.ops` side-by-side identifier comparison screens, ICU multi-bed dashboards, and a 4-panel imaging viewer state model (LPS crosshair, Window/Level, patient context masking).
- **Limitations**: Immediate single-key input without Enter, live window-size queries (`TIOCGWINSZ`), and partial updates without newlines require Tier 1.

### 3.2 Tier 1 — Interactive TUI Built on Minimal `salus::live_io` Extension (`term::*`)

Adds 1 linear resource (`Terminal`) and 7 built-in operations to `salus::live_io::Op` and `Kind` in `compiler/prototype/runtime/live_io.hpp`. Because it shares the `live_io` layer, it connects with a consistent ABI across all three executors: AST (`typeck/engine.cpp`), MIR (`mir/mir_vm.cpp`), and LLVM native (`codegen/mir_llvm.cpp` + `runtime/native_live_io.cpp`).

## 4. `term::*` Built-in API Specification

### 4.1 Types and Linear Ownership Rules

- **`Terminal`**: A linearly owned (move-only) opaque resource type (`live_io::Kind::Terminal`), identical in ownership semantics to `TcpListener`, `TcpStream`, and `Bytes`.
- Borrowed into functions as `&mut Terminal` and automatically released via RAII (`LiveDrop` / `~TerminalResource()`) when the linear `Terminal` value goes out of scope.
- Even if a panic, early return, or unwind occurs while active, the C++ destructor (`~TerminalResource()`) restores the cursor, main screen, and saved `termios`.

### 4.2 Operations

| Function Signature | `live_io::Op` | Blocking | Behavior and Return Value |
|---|---|---|---|
| `term::is_tty() -> i32` | `TermIsTty` | No | Returns `1` if both `stdin` and `stdout` are interactive TTYs; `0` if piped or redirected. |
| `term::open() -> Terminal` | `TermOpen` | No | Saves the current `termios`, enters raw mode, enables the alternate screen (`\x1b[?1049h`), hides the cursor (`\x1b[?25l`), creates a `SIGWINCH` self-pipe, and enforces a single active `Terminal` session guard. Runtime error if not a TTY or if another session is already active. |
| `term::cols(t: &mut Terminal) -> i32` | `TermCols` | No | Current terminal width in columns (`1..=1000`, defaults to `80` if query fails). `salus.tui::Buffer` separately clamps its cell buffer to `1..=240`. |
| `term::rows(t: &mut Terminal) -> i32` | `TermRows` | No | Current terminal height in rows (`1..=500`, defaults to `24` if query fails). `salus.tui::Buffer` separately clamps its cell buffer to `1..=120`. |
| `term::write(t: &mut Terminal, buf: &mut Bytes) -> i32` | `TermWrite` | Yes (`may_block`) | Writes the bytes in `buf` to `stdout` without a trailing newline and flushes immediately. Returns bytes written, or a negative error code on failure. |
| `term::read_event(t: &mut Terminal, timeout_ms: i32) -> i32` | `TermReadEvent` | Yes (`may_block`) | Waits via `poll` for up to `timeout_ms` milliseconds for input or resize and returns a normalized event code (`i32`). |
| `term::close(t: Terminal) -> void` | `TermClose` | No | Consumes linear ownership of `Terminal` to explicitly close it and immediately restore cursor, main screen, and saved `termios`. |

In addition to explicit `term::close`, deterministic RAII teardown (`LiveDrop` / `~TerminalResource()`) restores the cursor (`\x1b[?25h`), main screen (`\x1b[?1049l`), and saved `termios` on scope exit, early return, or unwind.

### 4.3 `term::read_event` Normalized Event Codes

A single `i32` return value absorbs platform-specific escape-sequence differences, keeping `match` branches in the UI model layer simple and deterministic.

| Code Range / Value | Meaning | Notes |
|---|---|---|
| `-1` | EOF or fatal read error | Loop termination signal |
| `0` | Timeout (`timeout_ms` elapsed) | Used for periodic refresh and idle-timer checks |
| `32..=126` | Printable ASCII character | e.g., `113` = `'q'`, `106` = `'j'`, `107` = `'k'` |
| `1001` | Enter (`\r` / `\n`) | Confirm / select |
| `1002` | Escape (`0x1B` alone) | Cancel / previous screen |
| `1003` | Tab (`0x09`) | Move panel/field focus |
| `1004` | Backspace (`0x7F` / `0x08`) | Delete backward |
| `1005` | Delete (`ESC[3~`) | Forward delete key |
| `1010` / `1011` / `1012` / `1013` | Arrow keys Up / Down / Left / Right | Decoded from `ESC[A`–`ESC[D` and `ESCOA`–`ESCOD` |
| `1020` / `1021` | PageUp / PageDown | `ESC[5~`, `ESC[6~` |
| `1022` / `1023` | Home / End | `ESC[H`, `ESCOH`, `ESC[1~`, `ESC[7~` / `ESC[F`, `ESCOF`, `ESC[4~`, `ESC[8~` |
| `1099` | Ctrl-C (`0x03`) | Safe graceful exit request |
| `2000` | Terminal window resized (`SIGWINCH`) | Self-pipe wake interrupts `poll` reliably; re-query `term::cols`/`term::rows` afterward |
| `16777216 + cp` | Printable UTF-8 Unicode scalar (`cp >= 0xA0`, excluding surrogates) | Avoids collisions between non-ASCII code points (e.g., `U+044B == 1099`) and special event codes |

Complete unrecognized CSI (`ESC[...]`), SS3 (`ESCO...`), and OSC/DCS sequences are drained completely before returning `0` so trailing bytes never leak into subsequent reads or trigger spurious `Esc` (`1002`) events.

### 4.4 Terminal Restoration and Crash-Safety Contract

1. **Mandatory Alternate Screen**: `term::open()` always enters the alternate screen (`\x1b[?1049h`) so the original shell screen is preserved on exit and main scrollback pollution is minimized.
2. **Dual Restoration Path**: Both normal exit (`term::close`) and exception/panic unwind (`~TerminalResource`) execute the same idempotent `restore()` path.
3. **Signal Safety**: On `SIGINT` or `SIGTERM`, an async-signal-safe flag is set so `read_event` immediately returns `1099` (exit request), or saved `termios` is restored right before abnormal termination.
4. **Record/Replay Compatibility**: Initially, direct `term::*` calls are rejected under `--record`/`--replay` (`salus_live_task_options`), matching existing `live_io` binary I/O; later, `read_event` sequences will be wired into the external input event stream slot of `.salrec` ([04 §4.4](04-dual-execution.md#445-record-and-replay)) to extend deterministic UI replay.

## 5. Medical Safety, PHI, and Usability Boundaries

The `med.ops` reconciliation CLI rules in [08 §8.14](08-roadmap.md#814-gui-support-plan) apply directly to the TUI design:

1. **PHI Display Boundary**: Screen rendering functions accept `Phi<T>` (or explicitly de-identified/masked summary types) rather than plain text, and audit logs (`trace::audit`) and status bars record only surrogate keys (Accession/Study surrogate IDs).
2. **Idle Session Lock**: Accumulates timeout (`0`) ticks from `term::read_event`; once idle time exceeds the threshold, immediately clears the entire screen (`\x1b[2J\x1b[H`) and displays only a lock banner.
3. **Hazardous-Task Confirmation**: Clinically impactful operations such as order assignment, release, and correction display identifiers side by side, require an explicit confirmation step, and forbid wildcard bulk release.
4. **UTF-8 and Hangul Display Width**: Because `text::byte_len()` returns UTF-8 byte length (1 Hangul character = 3 bytes), border and column alignment uses a dedicated display-width helper in the UI utility module that distinguishes ASCII (1 column) from CJK (2 columns).
5. **No Color-Only Reliance**: Alarm severities (CRITICAL/WARN/NORMAL) always output text tags (`[CRIT]`, `[WARN]`, `[OK]`) alongside ANSI colors.

## 6. Phased Implementation Roadmap

| Phase | Scope of Work | Verification Criteria |
|---|---|---|
| **Phase 1 (Tier 0)** | Write 3 pure-Salus + ANSI frame-buffer TUI examples without compiler changes (`med_ops_tui`, `icu_dashboard_tui`, `viewer_state_tui`) | `salus verify`, `test_examples.py` 3-engine equivalence, `doccheck --syntax` |
| **Phase 2 (Tier 1 Runtime)** | Add the 7 `term::*` operations and the `Terminal` linear resource to `compiler/prototype/runtime/live_io.{hpp,cpp}`, `typeck/engine.cpp`, `mir/mir_vm.cpp`, `codegen/mir_llvm.cpp`, `runtime/native_live_io.cpp` | AST/MIR/native unit and contract tests, terminal restoration verification on panic |
| **Phase 3 (Interactive TUI)** | Add `term::*`-based full-screen interactive TUI samples (`med_ops_tui` extension, real-time monitoring dashboard) and TTY smoke tests | `salus verify` + virtual PTY (`pty.openpty`) integration tests |

## 7. Full-Screen Fixed-Layout TUI Screenshots

These full-screen TUI screenshots were captured from actual virtual PTY sessions rendered in place through the [`salus.tui`](../stdlib/salus/tui.sal) double-buffered cell-diff engine (`tui::Screen` / `tui::present`) on top of `term::open()` (alternate screen + raw mode).

### 7.1 `med.ops` Quarantined Imaging & Alarm Reconciliation TUI ([examples/med_ops_tui](../examples/med_ops_tui/README.md))

![med_ops_tui full-screen TUI screenshot](images/tui/med_ops_tui.svg)

### 7.2 ICU Multi-Bed Vital Monitor TUI ([examples/icu_dashboard_tui](../examples/icu_dashboard_tui/README.md))

![icu_dashboard_tui full-screen TUI screenshot](images/tui/icu_dashboard_tui.svg)

### 7.3 4-Panel Imaging Viewer Deterministic State Model TUI ([examples/viewer_state_tui](../examples/viewer_state_tui/README.md))

![viewer_state_tui full-screen TUI screenshot](images/tui/viewer_state_tui.svg)

### 7.4 Hybrid CLI + TUI Deploy Example ([examples/hybrid_tui](../examples/hybrid_tui/README.md))

![hybrid_tui full-screen TUI screenshot](images/tui/hybrid_tui.svg)

## 8. Pure-Salus TUI Standard Library (`stdlib/salus/tui.sal`) & Hybrid CLI/TUI Pattern

Building directly on the seven built-in `term::*` primitives without adding external terminal dependencies, C/C++ shims, or FFI calls, [`salus.tui`](../stdlib/salus/tui.sal) provides a complete pure-Salus TUI toolkit verified across all three engines:

![salus.tui capability probing, TrueColor widgets, and compact ASCII fallback](images/tui/salus_tui_capabilities.svg)

| Capability | Pure-Salus API in `salus.tui` | Guarantee |
|---|---|---|
| **Hybrid CLI vs TUI Resolution** | `UiMode`, `select_mode`, `resolve_mode(has_cli_override)` | Runs one-shot scriptable CLI when positional args, `--no-tui`/`--cli`, or non-TTY pipes/CI are active; launches interactive TUI only on real TTYs. |
| **Terminal Capability Probing** | `TerminalCaps`, `caps_default`, `caps_from_env`, `detect_caps`, `border_for_caps` | Probes `NO_COLOR`, `TERM`, `COLORTERM`, `TERM_PROGRAM`, `TMUX`, and `SSH_TTY` conservatively (`dumb`/`vt100` -> `BorderStyle::Ascii`, `TMUX` disables direct sync/hyperlinks). |
| **4-Tier Color & SGR Styling** | `color_rgb`, `color_256`, `rgb_to_256`, `rgb_to_ansi16`, `downsample_color`, `Style` (`italic`, `strikethrough`), `sgr_for_style` | Downsamples TrueColor/256-color to `TrueColor`/`256`/`16`/`Mono` and omits color SGR sequences completely when `NO_COLOR` or `Mono` is active. |
| **Double-Buffered Cell-Diff Screen & Sync Output** | `Buffer`, `Screen`, `screen_new_with_caps`, `render_full_ansi_caps`, `render_diff_ansi_caps`, `screen_commit`, `present`, `sync_begin`/`sync_end` | Performs a fused single-pass diff and front-buffer update in `screen_commit`, wraps non-empty frames in `DECSET 2026` (`\x1b[?2026h`..`\x1b[?2026l`) when supported, and emits only changed cells without per-escape `Bytes` allocations. |
| **Typed Events, Titles & Hyperlinks** | `Event`, `EventKind`, `event_kind`, `poll_event`, `set_title`, `format_hyperlink`, `is_quit`, `is_cancel` | Decodes ASCII/UTF-8 `Char(cp)`, arrows, `Delete`, `Home`/`End`, `PageUp`/`PageDown`, `CtrlC`, and `SIGWINCH` resize cleanly via `&Event`, strips control bytes in `OSC 0` titles and `OSC 8` hyperlinks, and degrades links to plain labels when unsupported. |
| **UTF-8 / CJK Display Width** | `decode_utf8_scalar`, `codepoint_width`, `display_width`, `truncate_width`, `utf8_char_width`, `buffer_draw_text` | Uses full RFC 3629 UTF-8 scalar decoding and Unicode East Asian Width / combining tables (`0` for combining marks, ZWJ, variation selectors; `1` for ASCII, box-drawing, block elements, halfwidth Katakana, `U+FFFD`; `2` for Hangul, CJK, wide symbols/emoji). `buffer_draw_text` attaches non-control combining marks, decomposed Hangul Jamo V/T (`U+1160..U+11FF`), and variation selectors onto the preceding cell (bounded at `<= 32` bytes/cell, including after `x_limit`) while stripping C0/C1/bidi-format controls (`U+200B..U+200F`, `U+202A..U+202E`, `U+2060..U+206F`, `U+FEFF`), maintaining wide-cell invariants on overwrite. |
| **Responsive Layout & Widgets** | `LayoutBreakpoint`, `split_chrome`, `split_responsive`, `centered_rect`, `BorderStyle::Ascii`, `draw_box`, `ListState`/`draw_picker`, `TextInputState`, `FocusRing`, `KeyHint`/`draw_keymap_bar`, `draw_status_bar`, `draw_gauge`, `draw_sparkline`, `draw_paragraph`, `draw_tabs`, `draw_table`, `draw_dialog`, `draw_scrollbar` | Switches side-by-side splits to vertical stacking on compact terminals (`SIGWINCH`), displays keyboard shortcuts on screen, filters control characters, and falls back to ASCII gauges/sparklines/scrollbars/borders when Unicode box drawing is unavailable. |
| **Headless 3-Engine UI Testing** | `TestInput`, `push_*`, `test_next_event`, `screen_plain_text`, `screen_contains` | Tests navigation, `Tab` focus changes, text editing, resize reflow, capability degradation, and cancellation deterministically across AST, MIR, and LLVM Native without a TTY. |

> **Scope Boundary (Pure-Salus Stdlib)**: Input decoding is constrained to the normalized key and `SIGWINCH` integers returned by runtime `term::read_event`. Mouse tracking (`SGR 1006`), bracketed paste (`DECSET 2004`), Kitty keyboard protocol sequences, and terminal image protocols (`Sixel`/Kitty graphics) remain out of scope until corresponding `term::*` runtime primitives are introduced.

See [examples/hybrid_tui](../examples/hybrid_tui/README.md) for the canonical hybrid `deploy` CLI + TUI example, [tests/prototype/test_stdlib_tui.py](../tests/prototype/test_stdlib_tui.py) for the 3-engine stdlib suite, and [Clinical Standard Library Boundaries](../spec/clinical-stdlib-boundaries.md) for text attachment and clinical stdlib scope limits.

