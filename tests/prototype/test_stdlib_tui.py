#!/usr/bin/env python3
"""3-engine (AST, MIR, Native) regression tests for stdlib/salus/tui.sal."""
from __future__ import annotations

import fcntl
import os
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def _resolve_salus_bin() -> Path:
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        return Path(sys.argv.pop(1))
    return Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))


SALUS = _resolve_salus_bin()
ENGINES = ("ast", "mir", "native")


@unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
class StdlibTuiTests(unittest.TestCase):
    maxDiff = None

    def assert_three_engines(self, src_text: str, expected_out: str, extra_args: list[str] | None = None) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    cmd = [str(SALUS), "run", "--engine", engine, str(src)]
                    if extra_args:
                        cmd.append("--")
                        cmd.extend(extra_args)
                    res = subprocess.run(cmd, cwd=td, capture_output=True, text=True, timeout=60)
                    self.assertEqual(res.returncode, 0, f"engine={engine} stderr:\n{res.stderr}")
                    self.assertEqual(res.stdout, expected_out)

    def test_hybrid_mode_events_styles_and_cli_flags_three_engines(self) -> None:
        src = (
            "module test_tui_core;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    io::println(tui::mode_name(tui::select_mode(false, false, false)));\n"
            "    io::println(tui::mode_name(tui::select_mode(true, true, false)));\n"
            "    io::println(tui::mode_name(tui::select_mode(true, false, true)));\n"
            "    io::println(tui::mode_name(tui::select_mode(true, false, false)));\n"
            "    io::println(tui::mode_name(tui::resolve_mode(false)));\n"
            "\n"
            "    let ev_down = tui::decode_event(1011, 0, 0);\n"
            "    let ev_q = tui::decode_event(113, 0, 0);\n"
            "    let ev_esc = tui::decode_event(1002, 0, 0);\n"
            "    let ev_cc = tui::decode_event(1099, 0, 0);\n"
            "    let ev_res = tui::decode_event(2000, 96, 30);\n"
            "    let ev_bad = tui::decode_event(-999, 0, 0);\n"
            "    io::println(tui::event_name(&ev_down));\n"
            "    io::println(tui::event_name(&ev_q));\n"
            "    io::println(tui::event_name(&ev_res));\n"
            "    io::println(tui::event_name(&ev_bad));\n"
            "    io::println(tui::is_quit(&ev_q));\n"
            "    io::println(tui::is_quit(&ev_cc));\n"
            "    io::println(tui::is_cancel(&ev_esc));\n"
            "    io::println(tui::is_char(&ev_q, 113));\n"
            "    io::println(tui::is_char(&ev_down, 113));\n"
            "\n"
            "    let hi = tui::style_highlight(tui::color_black(), tui::color_cyan());\n"
            "    let sgr = tui::sgr_for_packed(tui::pack_style(&hi));\n"
            "    io::println(text::slice(sgr, 1, text::byte_len(sgr)));\n"
            "    io::println(tui::severity_badge(0));\n"
            "    io::println(tui::severity_badge(1));\n"
            "    io::println(tui::severity_badge(2));\n"
            "    io::println(tui::severity_badge(3));\n"
            "}\n"
        )
        expected = (
            "cli\ncli\ncli\ntui\ncli\n"
            "Down\nChar(113)\nResize(96x30)\nNone\n"
            "true\ntrue\ntrue\ntrue\nfalse\n"
            "[0;1;30;46m\n"
            "[OK]\n[WARN]\n[CRIT]\n[LOCKED]\n"
        )
        self.assert_three_engines(src, expected, extra_args=["--no-tui"])

    def test_display_width_truncation_and_wide_cell_buffer_three_engines(self) -> None:
        src = (
            "module test_tui_utf8;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    io::println(tui::display_width(\"hello\"));\n"
            "    io::println(tui::display_width(\"╭──╮│╰╯\"));\n"
            "    io::println(tui::display_width(\"홍길동\"));\n"
            "    io::println(tui::display_width(\"CT흉부A\"));\n"
            "    io::println(tui::truncate_width(\"김A민\", 3));\n"
            "    io::println(tui::truncate_width(\"김A민\", 2));\n"
            "    io::println(tui::truncate_width(\"김A민\", 1));\n"
            "\n"
            "    var buf = tui::buffer_new(6, 2);\n"
            "    let plain = tui::style_plain();\n"
            "    tui::buffer_draw_text(&mut buf, 0, 0, \"가나\", &plain, 6);\n"
            "    io::println(tui::buffer_row_text(&buf, 0));\n"
            "    tui::buffer_set_cell(&mut buf, 1, 0, \"X\", &plain);\n"
            "    io::println(tui::buffer_row_text(&buf, 0));\n"
            "    tui::buffer_set_cell(&mut buf, 2, 0, \"Y\", &plain);\n"
            "    io::println(tui::buffer_row_text(&buf, 0));\n"
            "\n"
            "    var esc_b = bytes::new(8);\n"
            "    bytes::push(esc_b, 111);\n"
            "    bytes::push(esc_b, 107);\n"
            "    bytes::push(esc_b, 27);\n"
            "    bytes::push(esc_b, 91);\n"
            "    bytes::push(esc_b, 65);\n"
            "    let injected = bytes::to_text(esc_b);\n"
            "    bytes::drop(esc_b);\n"
            "    tui::buffer_draw_text(&mut buf, 0, 1, injected, &plain, 6);\n"
            "    io::println(tui::buffer_row_text(&buf, 1));\n"
            "}\n"
        )
        expected = (
            "5\n7\n6\n7\n"
            "김A\n김\n\n"
            "가나  \n"
            " X나  \n"
            " XY   \n"
            "ok[A  \n"
        )
        self.assert_three_engines(src, expected)

    def test_diff_renderer_geometry_and_widgets_three_engines(self) -> None:
        src = (
            "module test_tui_widgets;\n"
            "import salus.strings;\n"
            "import salus.tui;\n"
            "fn draw_frame(scr: &mut tui::Screen, list: &tui::ListState, inp: &tui::TextInputState, ring: &tui::FocusRing) {\n"
            "    tui::screen_clear(scr);\n"
            "    let full = tui::rect_new(0, 0, scr.cols, scr.rows);\n"
            "    let ch = tui::split_chrome(&full, 1, 2);\n"
            "    let hdr = tui::style_bold(tui::color_cyan());\n"
            "    let plain = tui::style_plain();\n"
            "    let act = tui::style_reverse();\n"
            "    tui::draw_status_bar(&mut scr.back, &ch.header, \"HEAD\", f\"{scr.cols}x{scr.rows}\", &hdr);\n"
            "    let cols_split = tui::split_horizontal_pct(&ch.body, 50);\n"
            "    let inner_l = tui::draw_box(&mut scr.back, &cols_split.first, tui::BorderStyle::Round, \"List\", &hdr, &hdr);\n"
            "    let inner_r = tui::draw_box(&mut scr.back, &cols_split.second, tui::BorderStyle::Double, \"Form\", &plain, &plain);\n"
            "    var items: Vec<str> = Vec::<str>::new();\n"
            "    items.push(\"alpha\");\n"
            "    items.push(\"beta\");\n"
            "    items.push(\"gamma\");\n"
            "    items.push(\"delta\");\n"
            "    items.push(\"epsilon\");\n"
            "    tui::draw_picker(&mut scr.back, &inner_l, &items, list, &plain, &act, \"> \");\n"
            "    if inner_r.height >= 2 {\n"
            "        let f0 = tui::rect_new(inner_r.x, inner_r.y, inner_r.width, 1);\n"
            "        tui::draw_text_input(&mut scr.back, &f0, inp, &plain, &hdr, &plain);\n"
            "        let f1 = tui::rect_new(inner_r.x, inner_r.y + 1, inner_r.width, 1);\n"
            "        let ok_st = tui::style_fg(tui::color_green());\n"
            "        tui::draw_progress_bar(&mut scr.back, &f1, ring.active + 1, ring.count, \"pane\", &ok_st, &plain);\n"
            "    }\n"
            "    let ftr = tui::split_vertical(&ch.footer, 1);\n"
            "    tui::draw_status_bar(&mut scr.back, &ftr.first, \"BAR\", \"IDLE\", &plain);\n"
            "    var hints: Vec<tui::KeyHint> = Vec::<tui::KeyHint>::new();\n"
            "    hints.push(tui::key_hint(\"Tab\", \"Next\"));\n"
            "    hints.push(tui::key_hint(\"q\", \"Quit\"));\n"
            "    tui::draw_keymap_bar(&mut scr.back, &ftr.second, &hints, &hdr, &plain);\n"
            "}\n"
            "fn main() {\n"
            "    var scr = tui::screen_new(40, 9);\n"
            "    var list = tui::list_new(5);\n"
            "    var inp = tui::input_new(\"\", \"name\", 12, false);\n"
            "    var ring = tui::focus_new(2);\n"
            "\n"
            "    draw_frame(&mut scr, &list, &inp, &ring);\n"
            "    let f1 = tui::screen_commit(&mut scr);\n"
            "    io::println(scr.last_diff_cells == 360);\n"
            "    io::println(strings::contains(f1, \"[2J\"));\n"
            "    io::println(tui::screen_contains(&scr, \"╭─ List ─\"));\n"
            "    io::println(tui::screen_contains(&scr, \"╔═ Form ═\"));\n"
            "    io::println(tui::screen_contains(&scr, \"> alpha\"));\n"
            "\n"
            "    let f2 = tui::screen_commit(&mut scr);\n"
            "    io::println(f2 == \"\");\n"
            "    io::println(scr.last_diff_cells == 0);\n"
            "\n"
            "    var q = tui::test_input_new();\n"
            "    tui::push_down(&mut q);\n"
            "    tui::push_down(&mut q);\n"
            "    tui::push_down(&mut q);\n"
            "    tui::push_tab(&mut q);\n"
            "    tui::push_text(&mut q, \"ok!\");\n"
            "    tui::push_backspace(&mut q);\n"
            "    io::println(tui::test_remaining(&q));\n"
            "    while tui::test_remaining(&q) > 0 {\n"
            "        let ev = tui::test_next_event(&mut q);\n"
            "        if tui::focus_handle_tab(&mut ring, &ev) {\n"
            "            inp.focused = tui::focus_is(&ring, 1);\n"
            "        } else if tui::focus_is(&ring, 0) {\n"
            "            let _ = tui::list_handle_event(&mut list, &ev, 3);\n"
            "        } else {\n"
            "            let _ = tui::input_handle_event(&mut inp, &ev);\n"
            "        }\n"
            "    }\n"
            "    io::println(list.selected);\n"
            "    io::println(list.scroll_offset);\n"
            "    io::println(inp.value);\n"
            "    draw_frame(&mut scr, &list, &inp, &ring);\n"
            "    let f3 = tui::screen_commit(&mut scr);\n"
            "    io::println(!strings::contains(f3, \"[2J\"));\n"
            "    io::println(scr.last_diff_cells > 0 && scr.last_diff_cells < 100);\n"
            "    io::println(tui::screen_contains(&scr, \"> delta\"));\n"
            "    io::println(tui::screen_contains(&scr, \"> ok_\"));\n"
            "    io::println(tui::screen_contains(&scr, \"100% pane\"));\n"
            "    io::println(tui::screen_contains(&scr, \"[Tab] Next  [q] Quit\"));\n"
            "\n"
            "    tui::screen_resize(&mut scr, 44, 9);\n"
            "    draw_frame(&mut scr, &list, &inp, &ring);\n"
            "    let f4 = tui::screen_commit(&mut scr);\n"
            "    io::println(strings::contains(f4, \"[2J\"));\n"
            "    io::println(tui::screen_contains(&scr, \"44x9\"));\n"
            "}\n"
        )
        expected = (
            "true\ntrue\ntrue\ntrue\ntrue\n"
            "true\ntrue\n"
            "8\n"
            "3\n1\nok\n"
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n"
            "true\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_caps_colors_sync_and_hyperlinks_three_engines(self) -> None:
        src = (
            "module test_tui_caps;\n"
            "import salus.strings;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let wez = tui::caps_from_env(\"xterm-256color\", \"truecolor\", \"WezTerm\", \"\", \"\", false);\n"
            "    let tmux = tui::caps_from_env(\"tmux-256color\", \"\", \"WezTerm\", \"/tmp/t,1,0\", \"pts/0\", false);\n"
            "    let dumb = tui::caps_from_env(\"dumb\", \"truecolor\", \"WezTerm\", \"\", \"\", false);\n"
            "    let nocolor = tui::caps_from_env(\"xterm-256color\", \"truecolor\", \"WezTerm\", \"\", \"\", true);\n"
            "    let vt = tui::caps_from_env(\"vt100\", \"\", \"\", \"\", \"\", false);\n"
            "    io::println(f\"{wez.color_depth} {wez.unicode_box} {wez.sync_output} {wez.hyperlinks} {wez.in_tmux}\");\n"
            "    io::println(f\"{tmux.color_depth} {tmux.in_tmux} {tmux.over_ssh} {tmux.sync_output} {tmux.hyperlinks}\");\n"
            "    io::println(f\"{dumb.color_depth} {dumb.unicode_box} {dumb.sync_output} {vt.color_depth} {vt.unicode_box}\");\n"
            "\n"
            "    io::println(tui::rgb_to_256(255, 128, 0) == 208);\n"
            "    io::println(tui::rgb_to_ansi16(255, 128, 0) == tui::color_bright_yellow());\n"
            "    io::println(tui::ansi256_to_ansi16(208) == tui::color_bright_yellow());\n"
            "    io::println(tui::downsample_color(tui::color_rgb(255, 128, 0), tui::color_depth_256()) == tui::color_256(208));\n"
            "    io::println(tui::downsample_color(tui::color_rgb(255, 128, 0), tui::color_depth_16()) == tui::color_bright_yellow());\n"
            "    io::println(tui::downsample_color(tui::color_rgb(255, 128, 0), tui::color_depth_mono()) == tui::color_default());\n"
            "\n"
            "    let rgb_st = tui::Style {\n"
            "        fg: tui::color_rgb(255, 128, 0),\n"
            "        bg: tui::color_default(),\n"
            "        bold: false,\n"
            "        dim: false,\n"
            "        italic: true,\n"
            "        underline: false,\n"
            "        reverse: false,\n"
            "        strikethrough: true,\n"
            "    };\n"
            "    let it_st = tui::style_italic(tui::color_bright_cyan());\n"
            "    let st_rgb_h = tui::style_rgb(10, 20, 30);\n"
            "    let st_256_h = tui::style_256(196);\n"
            "    io::println(strings::contains(tui::sgr_for_style(&it_st, &wez), \"[0;3;96m\"));\n"
            "    io::println(strings::contains(tui::sgr_for_style(&st_rgb_h, &wez), \";38;2;10;20;30m\"));\n"
            "    io::println(strings::contains(tui::sgr_for_style(&st_256_h, &tmux), \";38;5;196m\"));\n"
            "\n"
            "    let s3 = tui::sgr_for_style(&rgb_st, &wez);\n"
            "    let s2 = tui::sgr_for_style(&rgb_st, &tmux);\n"
            "    let s1 = tui::sgr_for_style(&rgb_st, &vt);\n"
            "    let s0 = tui::sgr_for_style(&rgb_st, &nocolor);\n"
            "    io::println(text::slice(s3, 1, text::byte_len(s3)));\n"
            "    io::println(strings::contains(s2, \";38;5;208m\"));\n"
            "    io::println(strings::contains(s1, \";93m\"));\n"
            "    io::println(s0 == \"\");\n"
            "\n"
            "    var b0 = tui::buffer_new(10, 2);\n"
            "    var b1 = tui::buffer_new(10, 2);\n"
            "    tui::buffer_draw_text(&mut b1, 0, 0, \"Hi\", &rgb_st, 10);\n"
            "    let full_wez = tui::render_full_ansi_caps(&b1, &wez);\n"
            "    let diff_wez = tui::render_diff_ansi_caps(&b0, &b1, &wez);\n"
            "    let diff_tmux = tui::render_diff_ansi_caps(&b0, &b1, &tmux);\n"
            "    let diff_same = tui::render_diff_ansi_caps(&b1, &b1, &wez);\n"
            "    io::println(strings::contains(full_wez, \"[?2026h\") && strings::contains(full_wez, \"[2J\"));\n"
            "    io::println(strings::contains(diff_wez, \"[?2026h\") && strings::contains(diff_wez, \"[?2026l\"));\n"
            "    io::println(strings::contains(diff_wez, \";38;2;255;128;0m\"));\n"
            "    io::println(!strings::contains(diff_tmux, \"[?2026h\"));\n"
            "    io::println(diff_same == \"\");\n"
            "    io::println(strings::contains(tui::sync_begin(), \"[?2026h\") && strings::contains(tui::sync_end(), \"[?2026l\"));\n"
            "\n"
            "    var scr = tui::screen_new(10, 2);\n"
            "    tui::screen_set_caps(&mut scr, &nocolor);\n"
            "    tui::buffer_draw_text(&mut scr.back, 0, 0, \"Mono\", &rgb_st, 10);\n"
            "    let mono_out = tui::screen_commit(&mut scr);\n"
            "    io::println(!strings::contains(mono_out, \";38;\") && strings::contains(mono_out, \"Mono\"));\n"
            "\n"
            "    var bad_url = bytes::new(32);\n"
            "    bytes::push(bad_url, 104); bytes::push(bad_url, 116); bytes::push(bad_url, 116);\n"
            "    bytes::push(bad_url, 112); bytes::push(bad_url, 115); bytes::push(bad_url, 58);\n"
            "    bytes::push(bad_url, 47);  bytes::push(bad_url, 47);  bytes::push(bad_url, 101);\n"
            "    bytes::push(bad_url, 27);  bytes::push(bad_url, 91);  bytes::push(bad_url, 51);\n"
            "    bytes::push(bad_url, 49);  bytes::push(bad_url, 109); bytes::push(bad_url, 120);\n"
            "    let raw_url = bytes::to_text(bad_url);\n"
            "    bytes::drop(bad_url);\n"
            "    let osc = tui::format_hyperlink(raw_url, \"Docs\", &wez);\n"
            "    let plain_link = tui::format_hyperlink(raw_url, \"Docs\", &tmux);\n"
            "    var esc_b = bytes::new(8);\n"
            "    bytes::push(esc_b, 27); bytes::push(esc_b, 91); bytes::push(esc_b, 51);\n"
            "    bytes::push(esc_b, 49); bytes::push(esc_b, 109);\n"
            "    let esc_sgr = bytes::to_text(esc_b);\n"
            "    bytes::drop(esc_b);\n"
            "    io::println(strings::contains(osc, \"]8;;https://e[31mx\"));\n"
            "    io::println(!strings::contains(osc, esc_sgr) && strings::contains(osc, \"Docs\"));\n"
            "    io::println(plain_link == \"Docs\");\n"
            "}\n"
        )
        expected = (
            "3 true true true false\n"
            "2 true true false false\n"
            "0 false false 1 false\n"
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n"
            "true\ntrue\ntrue\n"
            "[0;3;9;38;2;255;128;0m\n"
            "true\n"
            "true\n"
            "true\n"
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n"
            "true\n"
            "true\ntrue\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_responsive_layout_and_gist_widgets_three_engines(self) -> None:
        src = (
            "module test_tui_gist_widgets;\n"
            "import salus.strings;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    io::println(tui::breakpoint_name(tui::layout_breakpoint(48)));\n"
            "    io::println(tui::breakpoint_name(tui::layout_breakpoint(80)));\n"
            "    io::println(tui::breakpoint_name(tui::layout_breakpoint(120)));\n"
            "    let r_narrow = tui::rect_new(0, 0, 48, 12);\n"
            "    let r_wide = tui::rect_new(0, 0, 80, 12);\n"
            "    let sp_n = tui::split_responsive(&r_narrow, 50, 60);\n"
            "    let sp_w = tui::split_responsive(&r_wide, 50, 60);\n"
            "    io::println(sp_n.first.y == 0 && sp_n.second.y == 6 && sp_n.first.width == 48);\n"
            "    io::println(sp_w.first.x == 0 && sp_w.second.x == 40 && sp_w.second.y == 0);\n"
            "\n"
            "    var buf = tui::buffer_new(40, 14);\n"
            "    let plain = tui::style_plain();\n"
            "    let bold = tui::style_bold(tui::color_cyan());\n"
            "    let rev = tui::style_reverse();\n"
            "    let dumb = tui::caps_from_env(\"dumb\", \"\", \"\", \"\", \"\", false);\n"
            "    let ascii_border = tui::border_for_caps(tui::BorderStyle::Round, &dumb);\n"
            "\n"
            "    var tabs: Vec<str> = Vec::<str>::new();\n"
            "    tabs.push(\"Overview\");\n"
            "    tabs.push(\"Metrics\");\n"
            "    let tab_r = tui::rect_new(0, 0, 38, 1);\n"
            "    tui::draw_tabs(&mut buf, &tab_r, &tabs, 0, &plain, &bold);\n"
            "\n"
            "    var hdrs: Vec<str> = Vec::<str>::new();\n"
            "    hdrs.push(\"Bed\"); hdrs.push(\"St\");\n"
            "    var widths: Vec<i32> = Vec::<i32>::new();\n"
            "    widths.push(6); widths.push(8);\n"
            "    var rows: Vec<str> = Vec::<str>::new();\n"
            "    rows.push(\"ICU-1|[OK]\");\n"
            "    rows.push(\"ICU-2|[CRIT]\");\n"
            "    let tbl_r = tui::rect_new(0, 1, 20, 4);\n"
            "    tui::draw_table(&mut buf, &tbl_r, &hdrs, &rows, &widths, 1, 0, &bold, &plain, &rev);\n"
            "\n"
            "    var series: Vec<i32> = Vec::<i32>::new();\n"
            "    series.push(0); series.push(14); series.push(28); series.push(42);\n"
            "    series.push(56); series.push(70); series.push(84); series.push(98);\n"
            "    let sp_uni = tui::rect_new(0, 5, 10, 1);\n"
            "    let sp_asc = tui::rect_new(12, 5, 10, 1);\n"
            "    tui::draw_sparkline(&mut buf, &sp_uni, &series, &plain, true);\n"
            "    tui::draw_sparkline(&mut buf, &sp_asc, &series, &plain, false);\n"
            "\n"
            "    let g_r = tui::rect_new(0, 6, 20, 1);\n"
            "    tui::draw_gauge(&mut buf, &g_r, 1, 2, \"cpu\", &bold, &plain, true);\n"
            "\n"
            "    let p_r = tui::rect_new(0, 7, 12, 4);\n"
            "    let wrapped_rows = tui::draw_paragraph(&mut buf, &p_r, \"alpha beta gamma\\nline two\", &plain);\n"
            "    io::println(wrapped_rows);\n"
            "\n"
            "    let sb_u = tui::rect_new(38, 1, 1, 6);\n"
            "    let sb_a = tui::rect_new(39, 1, 1, 6);\n"
            "    tui::draw_scrollbar(&mut buf, &sb_u, 20, 10, 5, &plain, true);\n"
            "    tui::draw_scrollbar(&mut buf, &sb_a, 20, 10, 5, &plain, false);\n"
            "\n"
            "    let full = tui::rect_new(0, 0, 40, 14);\n"
            "    var modal_buf = tui::buffer_new(40, 14);\n"
            "    let inner = tui::draw_dialog(&mut modal_buf, &full, \"Confirm\", \"Restart node\", \"[y/n]\", ascii_border, &plain, &plain);\n"
            "    io::println(inner.width > 20 && inner.height >= 4);\n"
            "\n"
            "    let txt = tui::buffer_plain_text(&buf);\n"
            "    let mtxt = tui::buffer_plain_text(&modal_buf);\n"
            "    io::println(strings::contains(txt, \"[Overview]  Metrics\"));\n"
            "    io::println(strings::contains(txt, \"ICU-2  [CRIT]\"));\n"
            "    io::println(strings::contains(txt, \"▁▂▃▄▅▆▇█\"));\n"
            "    io::println(strings::contains(txt, \"._-=+*#@\"));\n"
            "    io::println(strings::contains(txt, \"50% cpu\") && strings::contains(txt, \"█\"));\n"
            "    io::println(strings::contains(txt, \"alpha beta\") && strings::contains(txt, \"gamma\") && strings::contains(txt, \"line two\"));\n"
            "    io::println(strings::contains(txt, \"┃\") && strings::contains(txt, \"│\"));\n"
            "    io::println(strings::contains(txt, \"#\") && strings::contains(txt, \"|\"));\n"
            "    io::println(strings::contains(mtxt, \"+- Confirm -\") && strings::contains(mtxt, \"Restart node\") && strings::contains(mtxt, \"[y/n]\"));\n"
            "}\n"
        )
        expected = (
            "compact\nmedium\nwide\n"
            "true\ntrue\n"
            "3\n"
            "true\n"
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_draw_box_preserves_top_right_corner_on_max_and_overlong_titles_three_engines(self) -> None:
        src = (
            "module test_tui_box_corners;\n"
            "import salus.strings;\n"
            "import salus.tui;\n"
            "fn check_title(w: i32, title: str, border: tui::BorderStyle, tl: str, tr: str, bl: str, br: str) {\n"
            "    var buf = tui::buffer_new(w + 4, 4);\n"
            "    let st = tui::style_plain();\n"
            "    let box_r = tui::rect_new(2, 1, w, 3);\n"
            "    let inner = tui::draw_box(&mut buf, &box_r, border, title, &st, &st);\n"
            "    io::println(inner.x == 3 && inner.y == 2 && inner.width == w - 2 && inner.height == 1);\n"
            "    let top = tui::buffer_row_text(&buf, 1);\n"
            "    let bot = tui::buffer_row_text(&buf, 3);\n"
            "    io::println(strings::starts_with(top, f\"  {tl}\") && strings::ends_with(top, f\"{tr}  \"));\n"
            "    io::println(strings::starts_with(bot, f\"  {bl}\") && strings::ends_with(bot, f\"{br}  \"));\n"
            "    io::println(tui::display_width(top) == w + 4);\n"
            "}\n"
            "fn main() {\n"
            "    check_title(8, \"ABCD\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    check_title(8, \"ABCDEFGHIJ\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    check_title(6, \"AB\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    check_title(6, \"A\", tui::BorderStyle::Ascii, \"+\", \"+\", \"+\", \"+\");\n"
            "    check_title(5, \"X\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    check_title(9, \"김A민\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    check_title(10, \"김A민XY\", tui::BorderStyle::Round, \"╭\", \"╮\", \"╰\", \"╯\");\n"
            "    var b8 = tui::buffer_new(8, 3);\n"
            "    let st = tui::style_plain();\n"
            "    let r8 = tui::rect_new(0, 0, 8, 3);\n"
            "    let _ = tui::draw_box(&mut b8, &r8, tui::BorderStyle::Round, \"ABCD\", &st, &st);\n"
            "    io::println(tui::buffer_row_text(&b8, 0));\n"
            "}\n"
        )
        expected = ("true\ntrue\ntrue\ntrue\n" * 7) + "╭─ ABC ╮\n"
        self.assert_three_engines(src, expected)

    def test_unicode_scalar_display_width_combining_emoji_halfwidth_three_engines(self) -> None:
        src = (
            "module test_tui_unicode_widths;\n"
            "import salus.strings;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    io::println(tui::display_width(\"e\\u{0301}\"));\n"
            "    io::println(tui::display_width(\"a\\u{0300}\\u{036f}b\"));\n"
            "    io::println(tui::display_width(\"A\\u{200d}B\"));\n"
            "    io::println(tui::display_width(\"*\\u{fe0f}\"));\n"
            "    io::println(tui::display_width(\"\\u{2705}\\u{274c}\\u{2b50}\"));\n"
            "    io::println(tui::display_width(\"\\u{ff61}\\u{ff71}\\u{ffdc}\"));\n"
            "    io::println(tui::display_width(\"\\u{ff21}\\u{ff22}\"));\n"
            "    io::println(tui::display_width(\"\\u{1100}\\u{1161}\\u{11a8}\"));\n"
            "    io::println(tui::display_width(\"╭─▁█░\\u{fffd}\"));\n"
            "    io::println(tui::truncate_width(\"e\\u{0301}x\", 1) == \"e\\u{0301}\");\n"
            "    io::println(tui::truncate_width(\"\\u{2705}\\u{274c}\", 3) == \"\\u{2705}\");\n"
            "    io::println(tui::codepoint_width(tui::decode_utf8_scalar(\"\\u{2705}\", 0)));\n"
            "    io::println(tui::codepoint_width(tui::decode_utf8_scalar(\"\\u{ff71}\", 0)));\n"
            "    io::println(tui::decode_utf8_scalar(\"A\", 5));\n"
            "\n"
            "    let plain = tui::style_plain();\n"
            "    let caps = tui::caps_default();\n"
            "    var b0 = tui::buffer_new(8, 1);\n"
            "    var b1 = tui::buffer_new(8, 1);\n"
            "    tui::buffer_draw_text(&mut b1, 0, 0, \"\\u{2705}X\\u{ff71}Y\", &plain, 8);\n"
            "    let diff1 = tui::render_diff_ansi_caps(&b0, &b1, &caps);\n"
            "    io::println(strings::contains(diff1, \"[1;1H\\u{2705}X\\u{ff71}Y\"));\n"
            "    io::println(!strings::contains(diff1, \"[1;2H\") && !strings::contains(diff1, \"[1;3H\"));\n"
            "\n"
            "    var b2 = tui::buffer_new(8, 1);\n"
            "    tui::buffer_draw_text(&mut b2, 0, 0, \"\\u{2705}Z\\u{ff71}W\", &plain, 8);\n"
            "    let diff2 = tui::render_diff_ansi_caps(&b1, &b2, &caps);\n"
            "    io::println(strings::contains(diff2, \"[1;3HZ\") && strings::contains(diff2, \"[1;5HW\"));\n"
            "}\n"
        )
        expected = (
            "1\n2\n2\n1\n6\n3\n4\n2\n6\n"
            "true\ntrue\n"
            "2\n1\n-1\n"
            "true\ntrue\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_extended_events_delete_home_end_and_utf8_input_three_engines(self) -> None:
        src = (
            "module test_tui_extended_events;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let ev_del = tui::decode_event(1005, 0, 0);\n"
            "    let ev_home = tui::decode_event(1022, 0, 0);\n"
            "    let ev_end = tui::decode_event(1023, 0, 0);\n"
            "    let ev_ko = tui::decode_event(16777216 + 0xac00, 0, 0);\n"
            "    let ev_cyr = tui::decode_event(16777216 + 1099, 0, 0);\n"
            "    let ev_cc = tui::decode_event(1099, 0, 0);\n"
            "    let ev_c1 = tui::decode_event(16777216 + 0x0085, 0, 0);\n"
            "    let ev_surr = tui::decode_event(16777216 + 0xd800, 0, 0);\n"
            "    io::println(tui::event_name(&ev_del));\n"
            "    io::println(tui::event_name(&ev_home));\n"
            "    io::println(tui::event_name(&ev_end));\n"
            "    io::println(tui::event_name(&ev_ko));\n"
            "    io::println(tui::event_name(&ev_cyr));\n"
            "    io::println(tui::is_quit(&ev_cyr));\n"
            "    io::println(tui::is_cancel(&ev_cyr));\n"
            "    io::println(tui::is_char(&ev_cyr, 1099));\n"
            "    io::println(tui::is_quit(&ev_cc));\n"
            "    io::println(tui::event_name(&ev_c1));\n"
            "    io::println(tui::event_name(&ev_surr));\n"
            "\n"
            "    var list = tui::list_new(5);\n"
            "    let _ = tui::list_handle_event(&mut list, &ev_end, 3);\n"
            "    io::println(list.selected);\n"
            "    let _ = tui::list_handle_event(&mut list, &ev_home, 3);\n"
            "    io::println(list.selected);\n"
            "\n"
            "    var q = tui::test_input_new();\n"
            "    tui::push_home(&mut q);\n"
            "    tui::push_delete(&mut q);\n"
            "    tui::push_end(&mut q);\n"
            "    tui::push_text(&mut q, \"가\\u{044b}a\");\n"
            "    tui::push_backspace(&mut q);\n"
            "    tui::push_char(&mut q, 98);\n"
            "    var inp = tui::input_new(\"\", \"note\", 16, true);\n"
            "    var names = \"\";\n"
            "    while tui::test_remaining(&q) > 0 {\n"
            "        let ev = tui::test_next_event(&mut q);\n"
            "        let nm = tui::event_name(&ev);\n"
            "        names = f\"{names}{nm},\";\n"
            "        let _ = tui::input_handle_event(&mut inp, &ev);\n"
            "    }\n"
            "    io::println(names);\n"
            "    io::println(inp.value);\n"
            "}\n"
        )
        expected = (
            "Delete\nHome\nEnd\n"
            "Char(44032)\nChar(1099)\nfalse\nfalse\ntrue\ntrue\nNone\nNone\n"
            "4\n0\n"
            "Home,Delete,End,Char(44032),Char(1099),Char(97),Backspace,Char(98),\n"
            "가ыb\n"
        )
        self.assert_three_engines(src, expected)

    def test_screen_commit_single_pass_parity_and_wide_diff_three_engines(self) -> None:
        src = (
            "module test_tui_single_pass_commit;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let caps = tui::caps_from_env(\"xterm-256color\", \"truecolor\", \"WezTerm\", \"\", \"\", false);\n"
            "    var scr = tui::screen_new_with_caps(6, 2, &caps);\n"
            "    var front_ref = tui::buffer_new(6, 2);\n"
            "    let plain = tui::style_plain();\n"
            "    let hi = tui::style_bold(tui::color_cyan());\n"
            "\n"
            "    tui::buffer_draw_text(&mut scr.back, 0, 0, \"AB\", &plain, 6);\n"
            "    let a1 = tui::screen_commit(&mut scr);\n"
            "    let r1 = tui::render_full_ansi_caps(&scr.back, &caps);\n"
            "    io::println(a1 == r1 && scr.last_diff_cells == 12);\n"
            "    tui::buffer_copy_from(&mut front_ref, &scr.back);\n"
            "\n"
            "    let a2 = tui::screen_commit(&mut scr);\n"
            "    io::println(a2 == \"\" && scr.last_diff_cells == 0 && scr.last_ansi_bytes == 0);\n"
            "\n"
            "    tui::buffer_draw_text(&mut scr.back, 1, 0, \"Z\", &plain, 1);\n"
            "    let a3 = tui::screen_commit(&mut scr);\n"
            "    let d3 = tui::render_diff_ansi_caps(&front_ref, &scr.back, &caps);\n"
            "    let c3 = tui::buffer_diff_count(&front_ref, &scr.back);\n"
            "    io::println(a3 == d3 && scr.last_diff_cells == c3 && c3 == 1);\n"
            "    tui::buffer_copy_from(&mut front_ref, &scr.back);\n"
            "\n"
            "    tui::buffer_draw_text(&mut scr.back, 0, 0, \"가\", &hi, 6);\n"
            "    let a4 = tui::screen_commit(&mut scr);\n"
            "    let d4 = tui::render_diff_ansi_caps(&front_ref, &scr.back, &caps);\n"
            "    let c4 = tui::buffer_diff_count(&front_ref, &scr.back);\n"
            "    io::println(a4 == d4 && scr.last_diff_cells == c4 && c4 == 2);\n"
            "    tui::buffer_copy_from(&mut front_ref, &scr.back);\n"
            "\n"
            "    tui::buffer_set_cell(&mut scr.back, 1, 0, \"X\", &plain);\n"
            "    let a5 = tui::screen_commit(&mut scr);\n"
            "    let d5 = tui::render_diff_ansi_caps(&front_ref, &scr.back, &caps);\n"
            "    let c5 = tui::buffer_diff_count(&front_ref, &scr.back);\n"
            "    io::println(a5 == d5 && scr.last_diff_cells == c5 && c5 == 2);\n"
            "    tui::buffer_copy_from(&mut front_ref, &scr.back);\n"
            "\n"
            "    tui::screen_resize(&mut scr, 4, 2);\n"
            "    let a6 = tui::screen_commit(&mut scr);\n"
            "    let r6 = tui::render_full_ansi_caps(&scr.back, &caps);\n"
            "    io::println(a6 == r6 && scr.last_diff_cells == 8);\n"
            "}\n"
        )
        self.assert_three_engines(src, "true\n" * 6)

    @staticmethod
    def _drain_pty_until(fd: int, buf: bytearray, marker: bytes, start: int = 0, timeout: float = 5.0) -> bytes:
        deadline = time.monotonic() + timeout
        while marker not in buf[start:]:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise AssertionError(f"timed out waiting for {marker!r}; tail={bytes(buf[start:])!r}")
            ready, _, _ = select.select([fd], [], [], rem)
            if not ready:
                raise AssertionError(f"PTY idle waiting for {marker!r}; tail={bytes(buf[start:])!r}")
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
        if marker not in buf[start:]:
            raise AssertionError(f"PTY closed before {marker!r}; tail={bytes(buf[start:])!r}")
        return bytes(buf[start:])

    @unittest.skipIf(os.name == "nt", "POSIX PTY test")
    def test_term_read_event_pty_csi_hygiene_utf8_keys_sigwinch_and_singleton(self) -> None:
        probe_src = (
            "module probe_term_pty;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let t = term::open();\n"
            "    while true {\n"
            "        let ev = term::read_event(t, 500);\n"
            "        if ev == 113 || ev == -1 || ev == 1099 {\n"
            "            let _ = tui::write_raw(t, f\"E:{ev}|\");\n"
            "            break;\n"
            "        }\n"
            "        if ev == 87 {\n"
            "            let _ = tui::write_raw(t, \"WAIT|\");\n"
            "            let r = term::read_event(t, 5000);\n"
            "            let c = term::cols(t);\n"
            "            let rs = term::rows(t);\n"
            "            let _ = tui::write_raw(t, f\"E:{r}:SZ={c}x{rs}|\");\n"
            "            continue;\n"
            "        }\n"
            "        if ev != 0 {\n"
            "            let _ = tui::write_raw(t, f\"E:{ev}|\");\n"
            "        } else {\n"
            "            let _ = tui::write_raw(t, \"Z|\");\n"
            "        }\n"
            "    }\n"
            "    term::close(t);\n"
            "}\n"
        )
        singleton_src = (
            "module probe_term_singleton;\n"
            "fn main() {\n"
            "    let t1 = term::open();\n"
            "    let t2 = term::open();\n"
            "    term::close(t2);\n"
            "    term::close(t1);\n"
            "}\n"
        )
        reopen_src = (
            "module probe_term_reopen;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let t1 = term::open();\n"
            "    let _ = tui::write_raw(t1, \"FIRST|\");\n"
            "    term::close(t1);\n"
            "    let t2 = term::open();\n"
            "    let _ = tui::write_raw(t2, \"SECOND|\");\n"
            "    let ev = term::read_event(t2, 2000);\n"
            "    term::close(t2);\n"
            "    io::println(f\"AFTER={ev}\");\n"
            "}\n"
        )

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            probe_sal = td_path / "probe.sal"
            probe_exe = td_path / "probe"
            singleton_sal = td_path / "singleton.sal"
            reopen_sal = td_path / "reopen.sal"
            probe_sal.write_text(probe_src, encoding="utf-8")
            singleton_sal.write_text(singleton_src, encoding="utf-8")
            reopen_sal.write_text(reopen_src, encoding="utf-8")

            cache_dir = td_path / "cache"
            cache_dir.mkdir(parents=True, mode=0o700)
            env = dict(os.environ, SALUS_CACHE_DIR=str(cache_dir), XDG_STATE_HOME=str(td_path / "state"))
            bld = subprocess.run(
                [str(SALUS), "build", "-o", str(probe_exe), str(probe_sal)],
                cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=env, timeout=120,
            )
            self.assertEqual(bld.returncode, 0, bld.stderr)

            # 1. Live PTY input sequence decoding, CSI/SS3 drain hygiene, UTF-8, and SIGWINCH self-pipe wake
            master_fd, slave_fd = pty.openpty()
            proc = None
            buf = bytearray()
            try:
                fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
                proc = subprocess.Popen(
                    [str(probe_exe)], cwd=ROOT, stdin=slave_fd, stdout=slave_fd, stderr=slave_fd,
                    close_fds=True, env=env,
                )
                os.close(slave_fd)
                slave_fd = -1

                self._drain_pty_until(master_fd, buf, b"\x1b[?1049h")

                checks: tuple[tuple[bytes, bytes, tuple[bytes, ...]], ...] = (
                    (b"\x1b[3~", b"E:1005|", (b"E:1002|",)),
                    (b"\x1b[15~a", b"E:97|", (b"E:1002|", b"E:53|", b"E:126|")),
                    (b"\x1b[1;5Cb", b"E:98|", (b"E:1002|", b"E:59|", b"E:53|", b"E:67|")),
                    (b"\x1bOPc", b"E:99|", (b"E:1002|", b"E:79|", b"E:80|")),
                    (b"\x1b[H", b"E:1022|", ()),
                    (b"\x1bOH", b"E:1022|", ()),
                    (b"\x1b[1~", b"E:1022|", ()),
                    (b"\x1b[F", b"E:1023|", ()),
                    (b"\x1bOF", b"E:1023|", ()),
                    (b"\x1b[4~", b"E:1023|", ()),
                    ("가".encode("utf-8"), f"E:{16777216 + 0xac00}|".encode("ascii"), ()),
                    ("한".encode("utf-8"), f"E:{16777216 + 0xd55c}|".encode("ascii"), ()),
                    ("\u044b".encode("utf-8"), f"E:{16777216 + 0x044b}|".encode("ascii"), (b"E:1099|",)),
                    ("\u2705".encode("utf-8"), f"E:{16777216 + 0x2705}|".encode("ascii"), ()),
                    ("\U0001f600".encode("utf-8"), f"E:{16777216 + 0x1f600}|".encode("ascii"), ()),
                    (b"\x1b", b"E:1002|", ()),
                )
                for payload, expected_marker, forbidden in checks:
                    mark = len(buf)
                    os.write(master_fd, payload)
                    slice_bytes = self._drain_pty_until(master_fd, buf, expected_marker, start=mark)
                    for bad in forbidden:
                        self.assertNotIn(bad, slice_bytes, f"leaked/misdecoded {bad!r} after {payload!r}: {slice_bytes!r}")

                mark = len(buf)
                os.write(master_fd, b"W")
                self._drain_pty_until(master_fd, buf, b"WAIT|", start=mark)
                t0 = time.monotonic()
                fcntl.ioctl(master_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 110, 0, 0))
                assert proc is not None
                os.kill(proc.pid, signal.SIGWINCH)
                self._drain_pty_until(master_fd, buf, b"E:2000:SZ=110x40|", start=mark)
                elapsed = time.monotonic() - t0
                self.assertLess(elapsed, 2.0, f"SIGWINCH did not wake poll promptly: {elapsed:.2f}s")

                mark = len(buf)
                os.write(master_fd, b"q")
                self._drain_pty_until(master_fd, buf, b"\x1b[?1049l", start=mark)
                self.assertEqual(proc.wait(timeout=5), 0)
            finally:
                if slave_fd >= 0:
                    os.close(slave_fd)
                os.close(master_fd)
                if proc is not None and proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=3)

            # 2. Singleton session guard across runtime engines (rejects nested open, restores first session)
            singleton_exe = td_path / "singleton"
            bld_s = subprocess.run(
                [str(SALUS), "build", "-o", str(singleton_exe), str(singleton_sal)],
                cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=env, timeout=120,
            )
            self.assertEqual(bld_s.returncode, 0, bld_s.stderr)
            for label, cmd in (
                ("native", [str(singleton_exe)]),
                ("mir", [str(SALUS), "run", "--engine", "mir", str(singleton_sal)]),
            ):
                with self.subTest(singleton=label):
                    mfd, sfd = pty.openpty()
                    sproc = None
                    out = bytearray()
                    try:
                        sproc = subprocess.Popen(
                            cmd, cwd=ROOT, stdin=sfd, stdout=sfd, stderr=sfd,
                            close_fds=True, env=env,
                        )
                        os.close(sfd)
                        sfd = -1
                        self._drain_pty_until(mfd, out, b"\x1b[?1049l")
                        tail_deadline = time.monotonic() + 2.0
                        while time.monotonic() < tail_deadline:
                            ready, _, _ = select.select([mfd], [], [], 0.05)
                            if not ready:
                                if sproc.poll() is not None:
                                    break
                                continue
                            try:
                                chunk = os.read(mfd, 4096)
                            except OSError:
                                break
                            if not chunk:
                                break
                            out.extend(chunk)
                        rc = sproc.wait(timeout=5)
                        self.assertNotEqual(rc, 0)
                        text_out = out.decode("utf-8", errors="replace")
                        self.assertIn("a terminal session is already active", text_out)
                        self.assertIn(b"\x1b[?1049h", bytes(out))
                        self.assertIn(b"\x1b[?1049l", bytes(out))
                    finally:
                        if sfd >= 0:
                            os.close(sfd)
                        os.close(mfd)
                        if sproc is not None and sproc.poll() is None:
                            sproc.kill()
                            sproc.wait(timeout=3)

            # 3. Sequential term::open -> term::close -> term::open succeeds cleanly
            reopen_exe = td_path / "reopen"
            bld_r = subprocess.run(
                [str(SALUS), "build", "-o", str(reopen_exe), str(reopen_sal)],
                cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=env, timeout=120,
            )
            self.assertEqual(bld_r.returncode, 0, bld_r.stderr)
            mfd, sfd = pty.openpty()
            rproc = None
            rout = bytearray()
            try:
                rproc = subprocess.Popen(
                    [str(reopen_exe)], cwd=ROOT, stdin=sfd, stdout=sfd, stderr=sfd,
                    close_fds=True, env=env,
                )
                os.close(sfd)
                sfd = -1
                self._drain_pty_until(mfd, rout, b"SECOND|")
                os.write(mfd, b"x")
                self._drain_pty_until(mfd, rout, b"AFTER=120")
                self.assertEqual(rproc.wait(timeout=5), 0)
            finally:
                if sfd >= 0:
                    os.close(sfd)
                os.close(mfd)
                if rproc is not None and rproc.poll() is None:
                    rproc.kill()
                    rproc.wait(timeout=3)

    def test_buffer_draw_text_combining_jamo_and_control_stripping_three_engines(self) -> None:
        src = (
            "module test_tui_combining;\n"
            "import salus.tui;\n"
            "fn main() {\n"
            "    let st = tui::style_plain();\n"
            "\n"
            "    var b1 = tui::buffer_new(6, 1);\n"
            '    tui::buffer_draw_text(&mut b1, 0, 0, "e\\u{0301}x", &st, 6);\n'
            '    let r1a = tui::buffer_row_text(&b1, 0);\n'
            '    tui::buffer_set_cell(&mut b1, 1, 0, "Y", &st);\n'
            '    let r1b = tui::buffer_row_text(&b1, 0);\n'
            '    io::println(f"C1|{r1a}|{r1b}");\n'
            "\n"
            "    var b2 = tui::buffer_new(6, 1);\n"
            '    tui::buffer_draw_text(&mut b2, 0, 0, "\\u{1100}\\u{1161}\\u{11a8}!", &st, 6);\n'
            '    let r2a = tui::buffer_row_text(&b2, 0);\n'
            '    tui::buffer_set_cell(&mut b2, 2, 0, "Z", &st);\n'
            '    let r2b = tui::buffer_row_text(&b2, 0);\n'
            '    io::println(f"J1|{r2a}|{r2b}");\n'
            "\n"
            "    var b3 = tui::buffer_new(2, 1);\n"
            '    tui::buffer_draw_text(&mut b3, 0, 0, "e\\u{0301}z", &st, 1);\n'
            '    io::println(f"END1|{tui::buffer_row_text(&b3, 0)}");\n'
            "\n"
            "    var b4 = tui::buffer_new(2, 1);\n"
            '    tui::buffer_draw_text(&mut b4, 0, 0, "\\u{1100}\\u{1161}\\u{11a8}X", &st, 2);\n'
            '    io::println(f"END2|{tui::buffer_row_text(&b4, 0)}");\n'
            "\n"
            "    var b5 = tui::buffer_new(6, 1);\n"
            '    tui::buffer_draw_text(&mut b5, 0, 0, "A\\u{0007}\\u{200f}\\u{202e}\\u{feff}B", &st, 6);\n'
            '    io::println(f"CTL|{tui::buffer_row_text(&b5, 0)}");\n'
            "\n"
            '    var many = "a";\n'
            "    var i: i32 = 0;\n"
            "    while i < 20 {\n"
            '        many = f"{many}\\u{0301}";\n'
            "        i += 1;\n"
            "    }\n"
            "    var b6 = tui::buffer_new(2, 1);\n"
            "    tui::buffer_draw_text(&mut b6, 0, 0, many, &st, 2);\n"
            "    let row6 = tui::buffer_row_text(&b6, 0);\n"
            '    io::println(f"CAP|{text::byte_len(row6) <= 33}|{text::byte_len(row6)}");\n'
            "}\n"
        )
        expected = (
            "C1|e\u0301x    |e\u0301Y    \n"
            "J1|\u1100\u1161\u11a8!   |\u1100\u1161\u11a8Z   \n"
            "END1|e\u0301 \n"
            "END2|\u1100\u1161\u11a8\n"
            "CTL|AB    \n"
            "CAP|true|32\n"
        )
        self.assert_three_engines(src, expected)


if __name__ == "__main__":
    unittest.main(verbosity=2)
