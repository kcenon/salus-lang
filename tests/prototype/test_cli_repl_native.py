"""Salus prototype CLI regression suite (test_cli_repl_native)."""
import hashlib
import itertools
import json
import operator
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import contextmanager
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import cli_test_harness  # noqa: E402
from cli_test_harness import (  # noqa: E402
    BINARY,
    FIXTURE_KEY,
    GUARDS,
    LINKED_ORDER,
    RECORDING_CASES,
    ROOT,
    SANITIZE_NATIVE_REPL,
    EditorChannel,
    PrototypeCLIBase,
    dynamic_asan_runtime,
    invoke,
    linked_digest,
    linked_sources,
    program,
    record_field,
    record_payload,
    revision_tail,
    run_cli_unittest,
    sha_hex,
)


class PrototypeCLIReplNative(PrototypeCLIBase):

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_session_commands_match_ast(self):
        self.write("module start; fn version() -> i32 { 1 }")
        replacement = self.source.with_name("모듈 replacement.sal")
        replacement.write_text("module replacement; fn version() -> i32 { 2 }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"first\nsecond\nthird\n")
        commands = f'''var state = [11[mg], 22[mg]];
:own state
:{{
{{ let grams = state[1] as f64[g];
grams }}
:}}
:load {replacement.with_name("missing module.sal")}
state[0]
text::byte_len(io::read_line())
:reset
:own state
version()
text::byte_len(io::read_line())
:load {replacement}
version()
text::byte_len(io::read_line())
:{{
{{ io::println("not-submitted");
'''
        commands = commands.replace("\n", "\r\n")
        args = ("--input", fixture, self.source)
        ast = self.repl(commands, *args)
        native = self.repl(commands, "--engine", "native", *args)
        self.assertEqual((native.returncode, native.stdout, native.stderr),
                         (0, "state : [f64[mg]; 2]\nstate : [f64[mg]; 2] (copy)\n0.022 g\n11 mg\n6\n1\n7\n2\n6\n",
                          "cannot read module file; previous session kept\n"
                          "cell:1:1: [E_NAME] unknown or duplicate name\n"
                          "unterminated multiline cell discarded\n"))
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr),
                         (native.returncode, native.stdout, native.stderr))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_load_is_atomic_and_reset_preserves_breakpoint_and_revision(self):
        original = "module sample; fn leaf() -> i32 { 11 } fn run() -> i32 { leaf() }"
        self.write(original)
        project = self.source.with_name("새 project.salproj")
        folder = self.source.with_name("linked files")
        folder.mkdir()
        project.write_text(f'entry "{folder.name}/entry.sal";\n')
        entry = folder / "entry.sal"
        entry.write_text("module sample; import worker; fn leaf() -> i32 { worker::value() } "
                         "fn run() -> i32 { leaf() }")
        worker = folder / "worker.sal"
        worker.write_text("module worker; export fn value() -> i32 { 33 }")
        malformed = self.source.with_name("bad project.salproj")
        malformed.write_text('entry "@@PRIVATE-CANDIDATE@@"; extra;')
        broken = self.source.with_name("broken module.sal")
        broken.write_text('module broken; fn leak() { log::info("PRIVATE-CANDIDATE"); let value = ; }')
        unchecked = self.source.with_name("unchecked module.sal")
        unchecked.write_text('module unchecked; fn leak() { log::info(Phi::new("PRIVATE-CANDIDATE")); }')
        unlinked = self.source.with_name("unlinked module.sal")
        unlinked.write_text('module unlinked; import missing; fn probe() {}')
        with self.live_native_repl(self.source) as (child, console, mode, log):
            console('var state = [[f"heap-{1}"; 2]; 2];\n', "state : [[str; 2]; 2]")
            console(":own state\n", "state : [[str; 2]; 2] (copy)")
            self.native_repl_diagnostic(child, ":break leaf\n", b"Native breakpoint set: sample::leaf")
            for candidate, error in ((malformed, b"E_PROJECT"), (broken, b"[E_SYNTAX]"),
                                     (unchecked, b"[E_PHI]"), (unlinked, b"[E_MODULE_NOT_FOUND]")):
                failure = self.native_repl_diagnostic(child, f":load {candidate}\n", b"previous session kept")
                self.assertIn(error, failure)
                self.assertNotIn(b"PRIVATE-CANDIDATE", failure)
            for failed_mode, message in (("cell-fail", b"native compilation or linking failed"),
                                         ("missing", b"missing its panic entry point")):
                mode.write_text(failed_mode)
                failure = self.native_repl_diagnostic(child, f":load {project}\n", b"previous session kept")
                self.assertIn(message, failure)
                self.assertNotIn(b"PRIVATE-DRIVER-CANARY", failure)
            mode.unlink()

            console('state[0][0] == "heap-1"\n', "true")
            self.native_pause(child, "{ state = [[\"staged\"; 2]; 2]; run() }\n", "sample::leaf", 2)
            for command in (f":load {project}", ":reset", ":own state", ":{", ":}"):
                self.native_repl_diagnostic(child, command + "\n", b"invalid paused command")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console('state[0][0] == "heap-1"\n', "true")

            # 디스크의 바이트가 바뀌어도 초기화에 영향을 주지 않으며 기존 중단점도 유지한다.
            self.write(original.replace("11", "22"))
            compilations = len(log.read_text().splitlines())
            self.native_repl_diagnostic(child, ":reset\n:own state\n", b"[E_NAME]")
            self.assertEqual(len(log.read_text().splitlines()), compilations)
            self.native_pause(child, "run()\n", "sample::leaf", 2)
            console(":continue\n", "11")
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_pause(child, "run()\n", "sample::leaf", 2)
            console(":continue\n", "22")

            console('let forgotten = [Phi::new("private"), Phi::new("private")];\n', "forgotten : [Phi<str>; 2]")
            # 두 소스에 지역 leaf가 있으므로 중단점을 지우지 않았다면 여기서 또 멈춘다.
            console(f":load {project}\nrun()\n", "33")
            self.native_repl_diagnostic(child, ":own forgotten\n", b"[E_NAME]")
            worker.write_text(worker.read_text().replace("33", "44"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("run()\n", "44")
            # 새로 불러오면 일반 리로드가 거부하는 다른 진입점도 받아들일 수 있다.
            next_entry = folder / "new entry.sal"
            next_entry.write_text("module other; fn run() -> i32 { 55 }")
            project.write_text(f'entry "{folder.name}/{next_entry.name}";\n')
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"project entry changed", refused)
            console("run()\n", "44")
            console(f":load {project}\nrun()\n", "55")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_multiline_cells_keep_positions_and_transaction_boundaries(self):
        self.write("module sample; fn marker() -> i32 { 79 }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"unread\n")
        commands = '''var state = [3[mg], 4[mg]];
:{
let batch = [
    7[mg],
    8[mg]
];
:}
:{
{
    state = batch;
    io::println(712);
    state[-1]
}
:}
state[0]
:{
{
    io::read_line();
    :reset
}
:}
:own state
:{
{
    state = batch;
    state[1]
}
:}
state[0]
text::byte_len(io::read_line())
:{
io::println(999)
'''
        run = self.repl(commands, "--engine", "native", "--input", fixture, self.source)
        self.assertEqual((run.returncode, run.stdout),
                         (0, "state : [f64[mg]; 2]\nbatch : [f64[mg]; 2]\n712\n3 mg\n"
                          "state : [f64[mg]; 2] (copy)\n8 mg\n7 mg\n7\n"), run.stderr)
        self.assertEqual(run.stderr, "cell:4:10: [E_RUNTIME] array index out of bounds\n"
                                     "cell:3:5: [E_SYNTAX] invalid Salus syntax\n"
                                     "unterminated multiline cell discarded\n")

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_session_commands_show_interactive_prompts(self):
        self.write("module sample; fn version() -> i32 { 1 }")
        master, terminal = os.openpty()
        try:
            with subprocess.Popen(self.repl_command("--engine", "native", self.source),
                                  stdin=terminal, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                try:
                    os.write(master, f":help\n:{{\nversion()\n:}}\n:reset\n:load {self.source}\n:quit\n".encode())
                    out, err = child.communicate(timeout=12)
                finally:
                    if child.poll() is None:
                        child.kill()
        finally:
            os.close(terminal)
            os.close(master)
        self.assertEqual((child.returncode, out), (0, b"1\n"), err)
        for command in (b":own NAME", b":load PATH", b":reset", b":{ ... :}"):
            self.assertIn(command, err)
        self.assertIn(b"salus>   ...>   ...> salus> Bindings cleared.\nsalus> Module loaded.\nsalus> ", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_swaps_complete_generations_and_retains_the_last_good_module(self):
        self.source = self.source.with_name("native module 한국어.sal")
        def declarations(functions):
            return "module live;\n" + "\n".join(functions) + "\n"
        original = declarations(self.NATIVE_REPL_FUNCTIONS)
        new = declarations(reversed(self.NATIVE_REPL_FUNCTIONS)).replace("n + 10", "n * 10")
        self.write(original)
        with self.live_native_repl(self.source) as (child, console, mode, log):
            console("sum(2,true)\n", "12")
            console("sum(-2147483648, false)\n", "-2147483648")
            console(":type quotient(2, 0)\n", "i32")
            console(":type checked(-1)\n", "unit")
            console("checked(0)\nseries(4)\n", "10")
            console("quotient(2,0)\nsum(3,true)\n", "13")
            console("sum(2147483647,true)\nsum(3,false)\n", "3")
            console("checked(-1)\nrecurse(0)\nnegate(true)\n", "false")
            console("sum(true,false)\nsum(2 + true,true)\nlet _ = sum(2,true);\nmissing()\nnegate(false)\n", "true")
            console(":reload\nsum(2,true)\n", "12")
            for bad in (
                original.replace("n + 10", "n + ;"),
                original.replace("n + 10", "undefined"),
                original.replace("fn adjust(n: i32)", "fn adjust(n: bool)"),
                original.replace("n + 10", "io::println(1..3); n + 1"),
            ):
                self.write(bad)
                console(":reload\nsum(2,true)\n", "12")
            self.source.unlink()
            console(":reload\nsum(2,true)\n", "12")
            self.write(new)
            for failure in ("fail", "unloadable", "missing"):
                mode.write_text(failure)
                console(":reload\nsum(2,true)\n", "12")
            mode.unlink()
            console(":reload\nsum(2,true)\n", "20")
            console("sum(2,true);\nnegate(true)\n", "false")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertEqual(err.count(b"[E_RUNTIME]"), 4, err)
        for message in (b"i32 division by zero", b"i32 overflow", b"precondition failed", b"recursion limit",
                        b"module interface changed", b"cannot read module file", b"native compilation or linking failed",
                        b"cannot load the native REPL module: ", b"missing its panic entry point",
                        b"native REPL output requires an unprotected displayable value", b"Native module unchanged",
                        b"Native module reloaded"):
            self.assertIn(message, err)
        self.assertEqual(err.count(b"previous native module kept"), 8, err)
        self.assertEqual(len(log.read_text().splitlines()), 5)
        self.assertEqual(list(self.source.with_name("build temp").iterdir()), [])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_links_project_qualifiers_and_reexports_and_rolls_back_failed_reloads(self):
        src = self.source.parent / "모듈 sources"
        lib = src / "lib"
        lib.mkdir(parents=True)
        manifest = self.source.with_name("sample project.salproj")
        entry, east, west, bridge, facade = src / "entry.sal", *(lib / (name + ".sal")
                                 for name in ("east", "west", "bridge", "facade"))
        original_manifest = f'entry "{src.name}/entry.sal";\n'
        original_entry = """module project;
import lib.east as left;
import lib.west as right;
import lib.facade as front;
fn adjust(n: i32) -> i32 { n + 1 }
fn both(n: i32) -> i32 { left::adjust(n) + right::adjust(n) }
"""
        original_east = """module lib.east;
export fn adjust(n: i32) -> i32 { n + 10 }
export fn alternate(n: i32) -> i32 { n + 40 }
export fn checked(n: i32) -> i32 { 10 / n }
fn secret() -> i32 { 9 }
"""
        original_bridge = ("module lib.bridge;\n"
                           "export import lib.east.{adjust as step, checked as checked_again};\n")
        original_facade = ("module lib.facade;\n"
                           "export import lib.bridge.{step as revised, checked_again as verify};\n")
        for file, text in ((manifest, original_manifest), (entry, original_entry), (east, original_east),
                           (west, "module lib.west; export fn adjust(n: i32) -> i32 { n + 100 }"),
                           (bridge, original_bridge), (facade, original_facade)):
            file.write_text(text)

        with self.live_native_repl(manifest) as (child, console, mode, log):
            for call, result in (("adjust(2)", "3"), ("left::adjust(2)", "12"), ("right::adjust(2)", "102"),
                                 ("both(2)", "114"), ("front::revised(2)", "12"), (":type front::verify(0)", "i32")):
                console(call + "\n", result)
            console("left::secret()\nsecret()\nbridge::step(2)\nlib::east::adjust(2)\nrevised(2)\n"
                    'left::adjust("synthetic-cell-literal")\n'
                    "front::verify(0)\nleft::adjust(2)\n", "12")
            console(":reload\nleft::adjust(2)\n", "12")

            def reject(path, bad):
                original = path.read_bytes()
                path.write_text(bad)
                console(":reload\nboth(2)\n", "114")
                path.write_bytes(original)

            reject(manifest, 'entry "broken.sal"')
            reject(manifest, f'entry "{src.name}/another.sal";')
            reject(entry, original_entry.replace("lib.east as left", "lib.east as renamed"))
            reject(entry, original_entry.replace("import lib.east as left;", "import lib.missing as left;"))
            reject(entry, original_entry.replace("import lib.east as left;\nimport lib.west as right;",
                                                "import lib.west as right;\nimport lib.east as left;"))
            reject(bridge, original_bridge.replace("adjust as step", "alternate as step"))
            reject(east, original_east.replace("n + 10", "n + ;"))
            reject(east, original_east.replace("n + 10", "unknown"))
            reject(west, "module lib.west; export fn adjust(n: i32, extra: i32) -> i32 { n + extra }")
            reject(east, original_east.replace("export fn adjust", "fn adjust").replace("n + 10", "n + 50"))
            # 런타임 판독기는 읽을 수 없는 FIFO에서 기다리거나 검사하지 못한 후보를 일부 적용해서는 안 된다.
            for blocked_path in (manifest, west):
                original = blocked_path.read_bytes()
                blocked_path.unlink()
                os.mkfifo(blocked_path)
                console(":reload\nfront::revised(2)\n", "12")
                blocked_path.unlink()
                blocked_path.write_bytes(original)
            # 편집기가 소스 파일을 원자적으로 교체하면 논리적 식별은 같아도 inode가 바뀔 수 있다.
            candidate = east.with_suffix(".tmp")
            candidate.write_text(original_east.replace("n + 10", "n * 10").replace("export fn checked", "\nexport fn checked"))
            candidate.replace(east)
            for failure in ("fail", "unloadable"):
                mode.write_text(failure)
                console(":reload\nfront::revised(2)\n", "12")
            mode.unlink()
            console(":reload\nfront::revised(2)\n", "20")
            console("both(2)\n", "122")
            console("front::verify(0)\nfront::verify(5)\n", "2")
            out, err = child.communicate(input=b":quit\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        report = err.decode()
        self.assertNotIn("synthetic-cell-literal", report)
        self.assertIn(f"{east}:4:39: [E_RUNTIME] i32 division by zero", report)
        self.assertIn(f"{east}:5:39: [E_RUNTIME] i32 division by zero", report)
        self.assertIn(f"{east}:2:", report)
        self.assertIn(f"{manifest}:1:", report)
        self.assertEqual(report.count("[E_MODULE_PRIVATE]"), 2, report)
        self.assertEqual(report.count("cell:1:1: [E_NAME]"), 4, report)
        for message in ("module graph changed", "project entry changed", f"interface changed; use :load at the prompt ({west})",
                        "[E_PROJECT_IO]", "[E_MODULE_NOT_FOUND]",
                        "[E_SYNTAX]", "native compilation or linking failed", "cannot load the native REPL module",
                        "Native module unchanged", "Native module reloaded"):
            self.assertIn(message, report)
        self.assertEqual(report.count("previous native module kept"), 14, report)
        self.assertEqual(len(log.read_text().splitlines()), 4)

        # .sal 파일을 직접 주면 매니페스트 없이도 진입 소스 디렉터리를 기준으로 같은 모듈 그래프를 읽는다.
        direct = self.repl("front::revised(2)\nboth(2)\n", "--engine", "native", entry)
        self.assertEqual((direct.returncode, direct.stdout, direct.stderr), (0, "20\n122\n", ""))
        failed = self.repl("", "--engine", "native", manifest.with_name("missing.salproj"))
        self.assertEqual(failed.returncode, 2)
        self.assertIn("[E_PROJECT_IO]", failed.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_manages_multiple_breakpoints_across_modules_and_reload(self):
        self.write("""module demo;
import left as first;
import right as left;
import facade;
fn run() -> i32 { first::value() + left::value() + first::value() }
""")
        left = self.source.with_name("left.sal")
        right = self.source.with_name("right.sal")
        left.write_text("module left; export fn value() -> i32 { 1 }")
        right.write_text("module right; export fn value() -> i32 { 20 }")
        self.source.with_name("facade.sal").write_text("module facade; export import left.{value as forwarded};")
        listing = (b"Native breakpoints:\n  left::value (clear with first::value)\n"
                   b"  right::value (clear with left::value)\n")

        with self.live_native_repl(self.source) as (child, console, _, _):
            self.native_repl_diagnostic(child, ":breaks\n", b"No native breakpoints set.\n")
            first = self.native_pause(child, ":break left::value\n:break first::value\n"
                                      ":break facade::forwarded\n:reset\n:breaks\nrun()\n", "left::value", 2)
            self.assertIn(listing, first)
            second = self.native_pause(child, ":clear facade::forwarded\n:breaks\n:continue\n", "right::value", 2)
            self.assertIn(b"Native breakpoint cleared: left::value.\n", second)
            self.assertIn(b"Native breakpoints:\n  right::value (clear with left::value)\n", second)

            left.write_text(left.read_text().replace("{ 1 }", "{ 10 }"))
            right.write_text(right.read_text().replace("{ 20 }", "{ 200 }"))
            reloaded = self.native_repl_diagnostic(child, ":break first::value\n:reload\n:breaks\n", listing)
            self.assertIn(b"Native module reloaded.\n", reloaded)
            third = self.native_pause(child, ":clear left::value\n:clear left::value\n:continue\n", "left::value", 2)
            self.assertIn(b"Native breakpoint cleared: right::value.\n", third)
            self.assertIn(b"No native breakpoint set: right::value.\n", third)
            console(":clear\n:continue\n", "211")
            cleared = self.native_repl_diagnostic(child, ":breaks\n", b"No native breakpoints set.\n")
            self.assertIn(b"Native breakpoint cleared.\n", cleared)
            console("run()\n", "220")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_reloads_at_nested_call_without_replacing_active_frames(self):

        entry = self.source
        model, twin, facade = (entry.with_name(name + ".sal") for name in ("model", "twin", "facade"))
        caller = """module entry;
import model as left;
import twin as right;
import facade as front;
fn run(n: i32) -> i32 { body(n) }
fn body(n: i32) -> i32 {
    let r = right::work(n, true);
    let a = front::revised(n, true);
    let kept = 1000 + n;
    let b = left::work(n, false);
    marker();
    kept + (r + a) * 10 + b
}
fn marker() {}
fn recurse(n: i32) -> i32 { if n == 0 { 0 } else { recurse(n - 1) + 1 } }
"""
        original = """module model;
export fn work(n: i32, first: bool) -> i32 {
    if gate(first) { n + 1 } else { n + 2 }
}
fn secret() -> i32 { 9 }
fn gate(value: bool) -> bool { value }
"""
        entry.write_text(caller)
        model.write_text(original)
        twin.write_text("module twin; export fn work(n: i32, first: bool) -> i32 { n + 100 }")
        facade.write_text("module facade; export import model.{work as revised};")
        transcript = bytearray()
        snapshot = entry.with_name("generated LLVM.ll")
        with self.live_native_repl(entry, ir_snapshot=snapshot) as (child, console, mode, log):
            def pause(commands, target="model::work", depth=3):
                transcript.extend(self.native_pause(child, commands, target, depth))

            pause(":break front::revised\n:break left::secret\n:break indirect::work\nrun(2)\n")
            pause(":continue\n")
            for path, bad in (
                (model, original.replace("n + 1", "n + ;")),
                (model, original.replace("fn work(", "fn renamed(")),
                (model, "\n".join(original.splitlines()[0:1] + original.splitlines()[4:])),
                (model, original.replace("first: bool", "first: i32")),
                (entry, caller.replace("import model as left;\nimport twin as right;",
                                       "import twin as right;\nimport model as left;")),
            ):
                old = path.read_bytes()
                path.write_text(bad)
                transcript.extend(self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n"))
                path.write_bytes(old)
            console(":continue\n", "2056")

            # 이전 호출자의 첫 피호출자와 지역 계산은 교체 뒤에도 이어진다. 대기 중인 호출은 판 2에 진입한다.
            pause("run(2)\n")
            pause(":continue\n")
            model.write_text(original.replace("n + 1", "n + 10").replace("n + 2", "n + 20"))
            entry.write_text(caller.replace("1000 + n", "2000 + n"))
            mode.write_text("unloadable")
            console(":reload\n:continue\n", "2056")
            mode.unlink()
            pause("run(2)\n")
            pause(":continue\n")
            console(":reload\n:continue\n", "2074")

            # 새 호출자는 지역값과 두 호출 모두에 판 2를 쓴다.
            pause("run(2)\n")
            pause(":continue\n")
            console(":continue\n", "3164")

            # 취소는 실행 중인 호출을 되감되 이미 승인된 리로드는 유지한다. 직접 호출은 중단하지 않는다.
            pause("run(2)\n")
            model.write_text(original.replace("n + 1", "n + 100").replace("n + 2", "n + 200")
                             .replace("    if gate(first)", "    if n == 0 { 1 / n } else if gate(first)"))
            console(":reload\n:cancel\nfront::revised(2,false)\n", "202")
            pause("run(0)\n")
            console(":continue\nfront::revised(2,true)\n", "102")

            pause(":clear front::revised\n:break recurse\nrecurse(2)\n", "entry::recurse", 2)
            pause(":continue\n", "entry::recurse", 3)
            console(":continue\n", "2")
            console(":clear\nrecurse(300)\nrecurse(0)\n", "0")
            out, err = child.communicate(timeout=10)
        report = (transcript + err).decode()
        self.assertEqual((child.returncode, out), (0, b""), report)
        self.assertEqual(report.count("Native module reloaded."), 2, report)
        self.assertEqual(report.count("previous native module kept"), 6, report)
        self.assertEqual(report.count("Native call cancelled."), 1, report)
        self.assertEqual(report.count("Paused before native call: model::work (depth 3)."), 10, report)
        self.assertIn(f"{model}:3:19: [E_RUNTIME] i32 division by zero", report)
        self.assertIn("recursion limit of 256", report)
        self.assertIn("[E_MODULE_PRIVATE]", report)
        self.assertIn("[E_NAME]", report)
        generations = log.read_text().splitlines()
        self.assertEqual(len(generations), 4)
        for generation in generations:
            self.assertEqual("-fsanitize=address,undefined" in generation.split(), SANITIZE_NATIVE_REPL)

        ir = snapshot.read_text().splitlines()
        functions = [line for line in ir if line.startswith("define ")]
        for name in ("@salus.fn.", "@salus_repl_call_", "@salus_repl_set_dispatch(", "@salus_read_line(", "@salus_fail("):
            self.assertTrue(any(name in definition for definition in functions), name)
        for definition in functions:
            self.assertEqual(" sanitize_address " in definition, SANITIZE_NATIVE_REPL, definition)
        pooled_bytes = [line for line in ir if line.startswith("@.str.")]
        self.assertTrue(pooled_bytes)
        for constant in pooled_bytes:
            self.assertEqual('section "__DATA_CONST,__salus_const"' in constant,
                             SANITIZE_NATIVE_REPL and sys.platform == "darwin", constant)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_keeps_multiple_active_generations_until_unwind(self):
        def version(caller, next_step, base):
            return ("module live;\n"
                    f"fn run() -> i32 {{ {caller} + step(1) }}\n"
                    f"fn step(n: i32) -> i32 {{ if n == 0 {{ {base} }} else {{ {next_step} + step(n - 1) }} }}")

        self.write(version(100, 10, 1))
        with self.live_native_repl(self.source) as (child, console, _, log):
            first = self.native_pause(child, ":break step\nrun()\n", "live::step", 2)
            self.write(version(200, 20, 2))
            second = self.native_pause(child, ":reload\n:continue\n", "live::step", 3)
            self.write(version(300, 30, 7))
            console(":reload\n:continue\n", "127")
            console(":clear\nrun()\n", "337")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertEqual((first + second + err).count(b"Native module reloaded."), 2)
        self.assertEqual(len(log.read_text().splitlines()), 3)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_pause_quit_or_eof_unwinds_without_entering_pending_call(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write("module entry; fn panic(n: i32) -> i32 { 1 / n } fn outer() -> i32 { panic(0) }")
        for ending in ("", ":quit\n", "panic(0)\n:help\n"):
            result = self.repl(":break panic\nouter()\n" + ending, "--engine", "native", self.source)
            self.assertEqual((result.returncode, result.stdout), (0, ""), result.stderr)
            self.assertEqual(result.stderr.count("Paused before native call: entry::panic (depth 2)."), 1, result.stderr)
            self.assertNotIn("[E_RUNTIME]", result.stderr)
            if ending.startswith("panic"):
                self.assertIn("invalid paused command", result.stderr)
                self.assertIn(":continue", result.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_output_matches_mir_and_built_program_bytes(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write(r'''module sample;
fn emit(n: i32, yes: bool) {
    io::println(n);
    io::println(yes);
    io::println("한\0글 😀\r\nline");
    io::println("");
}
fn main() { emit(-2147483648, true); emit(2147483647, false); }
''')
        binary = self.source.with_name("native")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        expected = ("-2147483648\ntrue\n한\0글 😀\r\nline\n\n"
                    "2147483647\nfalse\n한\0글 😀\r\nline\n\n").encode()
        for args, stdin, prefix in (
            ([BINARY, "run", "--engine", "mir", self.source], b"", b""),
            ([binary], b"", b""),
            (self.repl_command("--engine", "native", self.source), b":type main()\nmain()\n", b"unit\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, prefix + expected, b""), args)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_flushes_output_before_pause_and_never_repeats_it_on_reload_or_unwind(self):
        import select

        old = r'''module live;
fn emit(n: i32, boom: bool) -> i32 {
    io::println("판1\0leaf");
    io::println(n);
    io::println(boom);
    if boom { assert(false); }
    n
}
fn run(boom: bool) -> i32 {
    io::println("caller-old");
    let first = emit(1, false);
    let last = emit(2, boom);
    io::println("tail-old");
    first + last
}
'''
        new = old.replace("판1", "판2").replace("caller-old", "caller-new").replace("tail-old", "tail-new")
        self.write(old)
        with self.live_native_repl(self.source) as (child, _, mode, log):
            def got_output(expected):
                actual = b""
                while len(actual) < len(expected):
                    self.assertTrue(select.select([child.stdout], [], [], 10)[0], (expected, actual))
                    data = os.read(child.stdout.fileno(), 8192)
                    self.assertTrue(data, (expected, actual))
                    actual += data
                self.assertEqual(actual, expected)

            def send(commands):
                child.stdin.write(commands.encode())
                child.stdin.flush()

            def paused(commands, already_printed):
                self.native_pause(child, commands, "live::emit", 2)
                got_output(already_printed)

            def output(version, value, boom):
                return f"판{version}\0leaf\n{value}\n{'true' if boom else 'false'}\n".encode()

            send(":type run(false)\n")
            got_output(b"i32\n")
            paused(":break emit\nrun(false)\n", b"caller-old\n")
            paused(":continue\n", output(1, 1, False))
            self.write(new)
            mode.write_text("unloadable")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.\n")
            self.assertFalse(select.select([child.stdout], [], [], 0)[0], "loading emitted program output")
            send(":continue\n")
            got_output(output(2, 2, False) + b"tail-old\n3\n")

            paused("run(false)\n", b"caller-new\n")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.\n")
            send("emit(9,false)\n")
            got_output(output(2, 9, False) + b"9\n")

            paused("run(true)\n", b"caller-new\n")
            paused(":continue\n", output(2, 1, False))
            self.native_repl_diagnostic(child, ":continue\n", b"[E_RUNTIME]")
            got_output(output(2, 2, True))
            send(":type run(true)\n")
            got_output(b"i32\n")

            paused("run(false)\n", b"caller-new\n")
            remaining, diagnostics = child.communicate(timeout=10)
        self.assertEqual((child.returncode, remaining, diagnostics), (0, b"", b""))
        self.assertEqual(len(log.read_text().splitlines()), 3)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_output_failure_unwinds_without_waiting_at_a_breakpoint(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write('module sample; fn leaf() {} fn run() { io::println("before"); leaf(); }')
        unavailable = self.source.with_suffix(".out")
        unavailable.touch()
        with unavailable.open("rb") as read_only:
            with subprocess.Popen(self.repl_command("--engine", "native", self.source), stdin=subprocess.PIPE,
                                  stdout=read_only, stderr=subprocess.PIPE) as child:
                try:
                    child.stdin.write(b":break leaf\nrun()\n")
                    child.stdin.flush()
                    # 명령 파이프를 열어 두어 뜻밖에 멈춰도 EOF를 받지 않게 한다.
                    self.assertEqual(child.wait(timeout=10), 1)
                    _, diagnostics = child.communicate(timeout=5)
                finally:
                    if child.poll() is None:
                        child.kill()
        self.assertNotIn(b"Paused before native call", diagnostics)
        self.assertIn(b"console input/output failed", diagnostics)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_checks_module_protected_observations_and_unsupported_output(self):
        for source, status, message in (
            ('fn f() { io::println(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { io::println(f"{Phi::new(\"PRIVATE-NATIVE-SENTINEL\")}"); }', 1, "[E_PHI]"),
            ('fn f() { io::println(1..3); }', 2, "native REPL output requires an unprotected displayable value"),
            ('fn f() { text::field(Phi::new("PRIVATE-NATIVE-SENTINEL"), "|", 0); }', 1, "[E_PHI]"),
            ('fn f() { text::field_count("ok", Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { text::byte_len(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { text::contains_only("ok", Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { trace::audit(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { log::info(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
        ):
            with self.subTest(source=source):
                self.write("module sample; " + source)
                run = self.repl("f()\n", "--engine", "native", self.source)
                self.assertEqual((run.returncode, run.stdout), (status, ""), run.stderr)
                self.assertIn(message, run.stderr)
                self.assertNotIn("PRIVATE-NATIVE-SENTINEL", run.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prototype_and_masked_audit(self):
        source = ROOT / "examples/prototype.sal"
        binary = self.source.with_suffix(".native")
        built = invoke("build", "-o", binary, source)
        self.assertEqual(built.returncode, 0, built)
        expected = b"1 g\n0 mm\naccepted\n"
        for args, commands in (
            ([BINARY, "run", source], b""),
            ([BINARY, "run", "--engine", "mir", source], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", source), b"main()\n"),
        ):
            run = subprocess.run(args, input=commands, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)

        self.write('module sample; fn label() -> str { log::info(22); "PRIVATE-AUDIT-LABEL" }')
        run = subprocess.run(self.repl_command("--engine", "native", self.source),
                             input=b":type trace::audit(label())\nlog::info(11)\ntrace::audit(label())\nlog::info(33)\n",
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=12)
        self.assertEqual((run.returncode, run.stdout), (0, b"unit\n11\n22\naudit:<masked>\n33\n"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_protected_bindings_reject_observation_before_effects(self):
        self.write("""module sample;
fn wrap(label: str) -> Phi<str> { Phi::new(label) }
fn relay(value: Phi<str>) -> Phi<str> { value.clone() }
fn keep_id(value: PatientId) -> PatientId { value }
""")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"PRIVATE-INPUT\x00\r\nsecond\n")
        rejected = (
            "io::println(token)", "log::info(token)", "trace::audit(token)", 'f"{token}"',
            "token == stored", 'text::field(token, "|", 0)', 'text::field_count("|", token)',
            "text::byte_len(token)", 'text::contains_only("abc", token)',
            'match token { "PRIVATE-PATTERN" => true, _ => false, }', "token as str",
        )
        commands = ("var token = wrap(io::read_line());\nlet stored = relay(token.clone());\n"
                    ':type relay(token)\nstored\ntoken = Phi::new("PRIVATE-NEW");\ntoken\n')
        commands += "".join("{ log::info(812); io::read_line(); " + expr + " }\n" for expr in rejected)
        commands += ':type PatientId::new("PRIVATE-ID")\ntext::byte_len(io::read_line())\n'
        run = self.repl(commands, "--engine", "native", "--input", fixture, self.source)
        self.assertEqual((run.returncode, run.stdout),
                         (0, "token : Phi<str>\nstored : Phi<str>\nPhi<str>\n<masked>\n<masked>\nPatientId\n7\n"), run.stderr)
        self.assertEqual(run.stderr.count("[E_PHI]"), len(rejected), run.stderr)
        self.assertEqual(run.stderr.count("[E_NAME]"), 0, run.stderr)
        self.assertNotIn("PRIVATE-", run.stdout + run.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_protected_values_survive_linked_reload_and_cancel(self):
        self.write("""module sample;
import worker as api;
fn handoff(value: Phi<str>, literal: bool) -> Phi<str> {
    let held = value.clone();
    let next = api::pick(held, literal);
    log::info(100);
    next
}
""")
        worker = self.source.with_name("worker.sal")
        first = """module worker;
export fn pick(value: Phi<str>, literal: bool) -> Phi<str> {
    if literal { Phi::new("PRIVATE-LITERAL") } else { value.clone() }
}
"""
        worker.write_text(first)
        with self.live_native_repl(self.source) as (child, console, mode, _):
            console('var token = Phi::new(f"PRIVATE-HEAP-{7}");\n', "token : Phi<str>")
            cell = 'let saved = { token = Phi::new("PRIVATE-STAGED"); handoff(token.clone(), false) };\n'
            self.native_pause(child, ":break api::pick\n" + cell, "worker::pick", 2)
            worker.write_text(first.replace("-> Phi<str>", "-> str").replace(
                'if literal { Phi::new("PRIVATE-LITERAL") } else { value.clone() }', '"PRIVATE-CHANGED"'))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", failed)
            self.assertNotIn(b"PRIVATE-", failed)
            worker.write_text(first.replace('if literal {', 'log::info(22); if !literal {'))
            mode.write_text("cell-fail")
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"native compilation or linking failed", failed)
            self.assertNotIn(b"PRIVATE-", failed)
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            self.native_repl_diagnostic(child, "saved\n", b"[E_NAME]")
            self.native_pause(child, cell, "worker::pick", 2)
            child.stdin.write(b":continue\n:clear\nsaved\ntoken\n:quit\n")
            child.stdin.flush()
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out), (0, b"22\n100\nsaved : Phi<str>\n<masked>\n<masked>\n"), err)
        self.assertEqual(err, b"Native breakpoint cleared.\n")

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_predicates_preserve_effect_requirements_across_revisions(self):
        first = """module sample;
fn leaf() -> bool { true }
fn bridge() -> bool { true }
fn gate() -> bool { true }
fn midway() -> bool { bridge() }
fn start() -> i32 { gate(); assert(midway()); 7 }
"""
        second = first.replace("fn bridge() -> bool { true }", "fn bridge() -> bool { gate(); leaf() }").replace(
            "gate(); assert(midway()); 7", "9")
        third = second.replace("fn bridge() -> bool { gate(); leaf() }", "fn bridge() -> bool { true }").replace(
            "fn leaf() -> bool { true }", 'fn leaf() -> bool { log::info(812); trace::audit("PRIVATE"); true }')
        self.write(first)
        fixture = self.source.with_suffix(".input")
        fixture.write_text("unread\n")
        with self.live_native_repl(self.source, fixture) as (child, console, _, _):
            self.native_pause(child, ":break midway\nstart()\n", "sample::midway", 2)
            self.write(third.replace("fn midway() -> bool { bridge() }", "fn midway() -> bool { leaf() }"))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"effects required by an active native predicate", failed)
            console(":continue\n", "7")

            self.native_pause(child, ":clear midway\n:break gate\nstart()\n", "sample::gate", 2)
            self.write(second)
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_pause(child, ":continue\n", "sample::gate", 4)
            self.write(third)
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"effects required by an active native predicate", failed)
            console(":continue\n", "7")
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("start()\n", "9")

            self.write(first)
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("var n: i32 = 3;\n", "n : i32")
            self.native_pause(child, "n = start()\n", "sample::gate", 2)
            self.write(third.replace("fn midway() -> bool { bridge() }", "fn midway() -> bool { leaf() }").replace(
                'trace::audit("PRIVATE");', 'trace::audit("PRIVATE"); io::read_line();'))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":continue\n", b"predicate would call a function with effects")
            console("n\n", "3")
            console("text::byte_len(io::read_line())\n", "7")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_and_file_input_match_mir_and_built_program(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write(r'''module sample;
fn decorate(label: str, count: i32, ok: bool) -> str {
    let line = io::read_line();
    if line == "" { f"EOF:{label}:{ok}" } else { f"{label}:{count}:{ok}:{line}" }
}
fn identity(value: str) -> str { value }
fn main() {
    io::println(decorate("한\0글", 7, true));
    io::println(decorate("tail", -8, false));
    io::println(decorate("", 0, false));
    io::println(identity("😀\0"));
}
''')
        binary = self.source.with_name("native")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        contents = "line\0😀\r\nlast".encode()
        fixture = self.source.with_name("입력 test.txt")
        fixture.write_bytes(contents)
        expected = ("한\0글:7:true:line\0😀\r\n\ntail:-8:false:last\nEOF::false\n😀\0\n").encode()
        for args, stdin, prefix in (
            ([BINARY, "run", "--engine", "mir", self.source], contents, b""),
            ([binary], contents, b""),
            (self.repl_command("--engine", "native", "--input", fixture, self.source),
             b':type decorate("check",1,true)\nidentity("hidden")\nidentity("also hidden");\nmain()\n',
             b"str\n<masked>\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, prefix + expected, b""), args)
        unavailable = self.repl("main()\n", "--engine", "native", "--input", fixture.with_suffix(".missing"), self.source)
        self.assertEqual((unavailable.returncode, unavailable.stdout), (2, ""))
        self.assertIn("cannot open program input file", unavailable.stderr)
        empty = self.repl("main()\n", "--engine", "native", self.source)
        self.assertEqual((empty.returncode, empty.stdout, empty.stderr),
                         (0, "EOF:한\0글:true\nEOF:tail:false\nEOF::false\n😀\0\n", ""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_field_patterns_run_the_published_example(self):
        example = ROOT / "examples/string_patterns.sal"
        binary = self.source.with_name("string-patterns")
        built = invoke("build", "-o", binary, example)
        self.assertEqual(built.returncode, 0, built)
        expected = b"accepted\nretry\nhold\nunknown\nempty\nskipped\n"
        for args, commands in (
            ([BINARY, "run", "--engine", "ast", example], b""),
            ([BINARY, "run", "--engine", "mir", example], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", example),
             b"main()\nreads_exact_codes()\nhandles_empty_codes_and_other_records()\n"),
        ):
            run = subprocess.run(args, input=commands, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_helpers_match_linked_dynamic_input_across_engines(self):
        self.write('''module sample;
import details as helpers;
fn main() {
    helpers::report(io::read_line());
    helpers::report(io::read_line());
    helpers::report(io::read_line());
}
''')
        self.source.with_name("details.sal").write_text(r'''module details;
export fn report(value: str) {
    let segment = text::field(value, "💡", 1);
    let count = text::field_count(value, "💡");
    let size = text::byte_len(segment);
    let allowed = text::contains_only(segment, "한\0");
    let only_letters = text::contains_only(segment, "한");
    io::println(f"{count}:{size}:{allowed}:{only_letters}:{segment}");
    assert(text::field(value, "💡", -1) == "");
    assert(text::field(value, "💡", 99) == "");
    assert(text::field(value, "", 0) == value);
    assert(text::field(value, "", 1) == "");
    assert(text::field_count(value, "") == 1);
    assert(text::contains_only("", ""));
}
''', encoding="utf-8")
        binary = self.source.with_name("text-helpers")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        contents = "α💡한\0💡💡\r\n💡".encode()
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(contents)
        expected = "4:4:true:false:한\0\n2:0:true:true:\n1:0:true:true:\n".encode()
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", self.source], contents),
            ([BINARY, "run", "--engine", "mir", self.source], contents),
            ([binary], contents),
            (self.repl_command("--engine", "native", "--input", fixture, self.source), b"main()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)

        direct = self.repl(
            'text::field("left|right", "|", 1)\n'
            ':type text::field_count("left|right", "|")\n'
            'text::byte_len("한")\n'
            'text::contains_only("한", "한글")\n',
            "--engine", "native", self.source,
        )
        self.assertEqual((direct.returncode, direct.stdout, direct.stderr), (0, "<masked>\ni32\n3\ntrue\n", ""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cells_check_every_expression_before_effects_and_type_never_compiles(self):
        self.write("""module cells;
fn bump(value: i32) -> i32 { value + 10 }
fn effect() -> bool { io::println(io::read_line()); true }
""")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes("한\0글\nnext\n".encode())
        with self.live_native_repl(self.source, fixture) as (child, console, mode, log):
            console("bump(0)\n", "10")
            self.source.unlink()
            mode.write_text("cell-fail")
            console(':type { io::println("PRIVATE-CELL"); effect() }\n', "bool")
            console(":type 1 + 2\n", "i32")
            console(":type text::byte_len(io::read_line());\n", "i32")
            self.native_repl_diagnostic(child, '{ io::println("PRIVATE-CELL"); missing() }\n', b"[E_NAME]")
            self.native_repl_diagnostic(child, 'text::byte_len(Phi::new("PRIVATE-CELL"))\n', b"[E_PHI]")
            self.native_repl_diagnostic(child, 'Phi::new("PRIVATE-CELL") as str\n', b"[E_PHI]")
            self.native_repl_diagnostic(child, 'log::info(Phi::new("PRIVATE-CELL"))\n', b"[E_PHI]")
            self.native_repl_diagnostic(child, "1[mg] + 2[s]\n", b"[E_UNIT]")
            self.assertEqual(len(log.read_text().splitlines()), 1)

            error = self.native_repl_diagnostic(child, 'text::byte_len("PRIVATE-CELL")\n',
                                                b"cannot compile or load the native cell")
            self.assertNotIn(b"PRIVATE-", error)
            self.assertEqual(len(log.read_text().splitlines()), 2)
            mode.unlink()
            console("false && effect()\n", "false")
            console("true || effect()\n", "true")
            console("text::byte_len(io::read_line())\n", "8")
            console("text::byte_len(io::read_line())\n", "5")
            console("io::println(1 + 2)\n", "3")
            console("bump((2 + 3) * 2)\n", "20")
            console("1.0 / 8.0\n", "0.125")
            console('f"PRIVATE-CELL {bump(2)}"\n', "<masked>")
            console('f"PRIVATE-CELL {bump(2)}";\n{ let x: i32 = 2; bump(x) }\n', "12")
            self.native_repl_diagnostic(child, "x\n", b"[E_NAME]")
            failure = self.native_repl_diagnostic(child, "1 / 0\n", b"division by zero")
            self.assertIn(b"cell:1:3: [E_RUNTIME]", failure)
            console("1 + 2\n", "3")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_bindings_match_ast_for_supported_values_and_scopes(self):
        self.write("module bindings; fn add(n: i32) -> i32 { n + 10 }")
        commands = r'''var number: i32 = 2;
let message = f"한\0{number}";
let enabled = true;
var ratio = 1.5;
number += 3;
number *= 2;
ratio /= 2;
number
message
enabled
ratio
:type { number += 7; number }
number
{ var number: i32 = 40; number += 2; number }
number
let number = 8;
message = "private replacement";
text::byte_len(message)
add(number)
'''
        ast = self.repl(commands, self.source)
        native = self.repl(commands, "--engine", "native", self.source)
        expected = ("number : i32\nmessage : str\nenabled : bool\nratio : f64\n"
                    "10\n<masked>\ntrue\n0.75\ni32\n10\n42\n10\n5\n20\n")
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))
        self.assertEqual((ast.returncode, ast.stdout), (0, expected))
        self.assertIn("[E_NAME]", native.stderr)
        self.assertIn("[E_TYPE]", native.stderr)
        self.assertNotIn("private replacement", native.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_binding_panics_keep_state_and_preserve_io(self):
        import select

        self.write("module bindings; fn loaded() -> i32 { 1 }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"first\nsecond\n")
        with self.live_native_repl(self.source, fixture) as (child, console, mode, log):
            console("var count: i32 = 2;\n", "count : i32")
            console('var text = "old";\n', "text : str")
            baseline = log.read_text().splitlines()
            mode.write_text("cell-fail")
            console(":type { count += 100; text = io::read_line(); count }\n", "i32")
            self.assertEqual(log.read_text().splitlines(), baseline)
            failure = self.native_repl_diagnostic(child, 'text = "compiler secret";\n',
                                                 b"cannot compile or load the native cell")
            self.assertNotIn(b"PRIVATE-DRIVER-CANARY", failure)
            mode.unlink()

            # 실행 중인 셀은 기존 슬롯 둘에 대입하고 새 슬롯을 하나 선언하려 한다. 입출력 효과는 관찰할 수 있다.
            error = self.native_repl_diagnostic(
                child, "let unpublished = { count += 5; text = io::read_line(); "
                "io::println(text::byte_len(text)); assert(count < 0); text };\n", b"[E_RUNTIME]")
            self.assertIn(b"assertion failed", error)
            self.assertTrue(select.select([child.stdout], [], [], 10)[0])
            self.assertEqual(child.stdout.readline(), b"6\n")
            self.native_repl_diagnostic(child, "unpublished\n", b"[E_NAME] unknown or duplicate name\n")
            console("count\n", "2")
            console('text == "old"\n', "true")
            console('text = io::read_line();\ntext == "second\\n"\n', "true")
            # 성공한 대입과 새 선언은 셀 하나에서 함께 반영한다.
            console("let committed = { count += 4; text };\n", "committed : str")
            console("count\n", "6")
            console("committed == text\n", "true")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_bindings_commit_after_resume_and_survive_generation_unload(self):
        original = r'''module bindings;
fn step(n: i32) -> i32 { n + 1 }
fn stamp(n: i32) -> str { f"generation-one:{n}\0" }
'''
        self.write(original)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("var count: i32 = 2;\n", "count : i32")
            console("var text = stamp(count);\n", "text : str")
            pending = 'let new_value = { count += 3; text = stamp(count); step(count) };\n'
            self.native_pause(child, ":break step\n" + pending, "bindings::step", 1)
            self.write(original.replace("n + 1", "n + ;"))
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            second = original.replace("n + 1", "n + 100").replace("generation-one", "generation-two")
            self.write(second)
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            self.native_repl_diagnostic(child, "new_value\n", b"[E_NAME]")
            console("count\n", "2")
            console('text == "generation-one:2\\0"\n', "true")
            console("step(count)\n", "102")

            self.native_pause(child, pending, "bindings::step", 1)
            self.write(second.replace("n + 100", "n + 1000").replace("generation-two", "generation-three"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "new_value : i32")
            console("new_value\n", "1005")
            console("count\n", "5")
            console('text == "generation-two:5\\0"\n', "true")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_arrays_run_the_published_example(self):
        example = ROOT / "examples/arrays.sal"
        binary = self.source.with_suffix(".native")
        built = invoke("build", "-o", binary, example)
        self.assertEqual(built.returncode, 0, built)
        expected = b"5 mg\n9 mg\n"
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", example], b""),
            ([BINARY, "run", "--engine", "mir", example], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", example), b"main()\nreads_each_end_in_milligrams()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)
        cases = self.suite("--engines=both", target=example)["cases"]
        self.assertEqual([(case["name"], case["status"]) for case in cases],
                         [("reads_each_end_in_milligrams", "passed")])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_arrays_match_ast_cells_and_protected_elements(self):
        self.write("""module sample;
fn total(values: [i32; 3]) -> i32 {
    var sum: i32 = 0;
    for n in values { sum += n; }
    sum
}
fn overwritten() -> i32 {
    var values: [i32; 3] = [1, 2, 3];
    var sum: i32 = 0;
    for n in values { values = [8; 3]; sum += n; }
    sum + values[1]
}
fn bits() -> [bool; 2] { [true, false] }
fn relay(values: [[str; 2]; 3]) -> [[str; 2]; 3] { values }
fn skip(value: str) -> str { value }
fn last(values: [[str; 2]; 3]) -> str { values[2][1] }
fn protected(values: [Phi<str>; 2]) -> Phi<str> { values[1].clone() }
fn at(values: [f64[mg]; 2], n: i32) -> f64[mg] { values[n] }
""")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes("skip\n한\0\nremain\n".encode())
        commands = r'''
var numbers: [i32; 3] = [7; 3];
let alias = numbers;
numbers = [1, 2, 3];
numbers[0] = 88;
alias[0] = 99;
total(alias)
total(numbers)
overwritten()
let empty: [str; 0] = [];
empty.len()
let zero = [skip(io::read_line()); 0];
zero.len()
:type [io::read_line(); 9]
let matrix = [[io::read_line(); 2]; 3];
matrix
relay(matrix)
[[["temporary"; 2]; 3]; 4]
text::byte_len(last(matrix))
bits()
let flags = bits();
flags[1]
let points = [Point3::<Lps>::new(3[mm], 4[mm], 12[mm]); 2];
points[0].distance(Point3::<Lps>::new(0[mm], 0[mm], 0[mm]))
let flips = [Affine::<Lps,Ras>::flip_xy(); 2];
(flips[1] * points[1]).distance(Point3::<Ras>::new(-3[mm], -4[mm], 12[mm]))
var masses = [9[mg], 10[mg]];
masses = [3[g], 4[g]];
masses = [3[mg]; 1];
at(masses, 0)
let guarded = [Phi::new("PRIVATE-ARRAY"), Phi::new("PRIVATE-ARRAY")];
[guarded[0].clone(), guarded[1].clone()]
protected([guarded[0].clone(), guarded[1].clone()])
{ io::read_line(); io::println(guarded) }
f"{guarded[0]}"
log::info(guarded[1])
text::byte_len(guarded[0])
text::byte_len(io::read_line())
'''
        args = ("--input", fixture, self.source)
        ast = self.repl(commands, *args)
        native = self.repl(commands, "--engine", "native", *args)
        expected = ("numbers : [i32; 3]\nalias : [i32; 3]\n21\n93\n14\nempty : [str; 0]\n0\n"
                    "zero : [str; 0]\n0\n[str; 9]\nmatrix : [[str; 2]; 3]\n<[[str; 2]; 3]>\n"
                    "<[[str; 2]; 3]>\n<[[[str; 2]; 3]; 4]>\n5\n"
                    "<[bool; 2]>\nflags : [bool; 2]\nfalse\n"
                    "points : [Point3<Lps>; 2]\n13 mm\nflips : [Affine<Lps,Ras>; 2]\n0 mm\n"
                    "masses : [f64[mg]; 2]\n9 mg\nguarded : [Phi<str>; 2]\n<[Phi<str>; 2]>\n<masked>\n7\n")
        self.assertEqual((ast.returncode, ast.stdout), (0, expected), ast.stderr)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))
        for category, count in (("E_TYPE", 2), ("E_UNIT", 1), ("E_PHI", 4)):
            self.assertEqual(native.stderr.count(f"[{category}]"), count, native.stderr)
        self.assertNotIn("PRIVATE-", native.stdout + native.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_nested_arrays_survive_reload_and_unwind(self):
        self.write("""module sample;
import worker as api;
fn handoff() -> [[str; 2]; 2] {
    let earlier = api::make();
    let later = api::make();
    io::println(later[0][0]);
    earlier
}
""")
        worker = self.source.with_name("worker.sal")
        first = r'''module worker;
export fn make() -> [[str; 2]; 2] { [["original"; 2]; 2] }
export fn at(values: [[str; 2]; 2], n: i32) -> str {
    values[n][0]
}
export fn typed(values: [f64[mg]; 2], points: [Point3<Lps>; 2]) -> f64[mg] { values[0] }
'''
        worker.write_text(first)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console('var saved = [["prior"; 2]; 2];\n', "saved : [[str; 2]; 2]")
            cell = 'let pending = { saved = [["staged"; 2]; 2]; handoff() };\n'
            self.native_pause(child, ":break api::make\n" + cell, "worker::make", 2)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            self.native_repl_diagnostic(child, "pending\n", b"[E_NAME]")
            console("text::byte_len(saved[1][1])\n", "5")
            self.native_pause(child, cell, "worker::make", 2)
            for candidate in (first.replace("[[str; 2]; 2]", "[[str; 2]; 1]"),
                              first.replace("[f64[mg]; 2]", "[f64[g]; 2]"),
                              first.replace("[Point3<Lps>; 2]", "[Point3<Ras>; 2]")):
                worker.write_text(candidate)
                failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"module interface changed", failed)
            worker.write_text(first.replace('"original"', r'f"한\0{42}"'))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_pause(child, ":continue\n", "worker::make", 2)
            worker.write_text(first.replace('"original"', '"newest"'))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            child.stdin.write(b':continue\n:clear\nio::println(pending[1][1])\n'
                              b'{ saved = [["panic"; 2]; 2]; pending[-1][0] }\n'
                              b'io::println(saved[1][1])\napi::at(pending, 2)\n'
                              b'io::println(pending[1][0])\n:quit\n')
            child.stdin.flush()
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out),
                         (0, "newest\npending : [[str; 2]; 2]\n한\0" "42\nstaged\n한\0" "42\n".encode()), err)
        self.assertIn(b"cell:1:", err)
        self.assertIn(f"{worker}:4:11:".encode(), err)
        self.assertEqual(err.count(b"array index out of bounds"), 2, err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_run_the_published_temperature_example(self):
        example = ROOT / "examples/temperature.sal"
        binary = self.source.with_name("temperature")
        built = invoke("build", "-o", binary, example)
        self.assertEqual(built.returncode, 0, built)
        expected = b"25 Cel\n77 [degF]\n5 K\n0 Cel\n"
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", example], b""),
            ([BINARY, "run", "--engine", "mir", example], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", example),
             b"main()\nmoving_a_point_recovers_the_signed_interval()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)
        for engine in ("ast", "both"):
            cases = self.suite("--engines=" + engine, target=example)["cases"]
            self.assertEqual([(case["name"], case["status"]) for case in cases],
                             [("moving_a_point_recovers_the_signed_interval", "passed")])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_match_ast_for_scaled_and_dimensionless_values(self):
        self.write("""module measurements;
fn grams(mass: f64[mg]) -> f64[g] { mass as f64[g] }
fn double_mass(mass: f64[mg]) -> f64[mg] { mass * 2 }
fn fraction(percentage: f64[%]) -> f64[1] { percentage as f64[1] }
fn either(scale: f64, value: f64[mg], enabled: bool) -> f64[mg] {
    if enabled { scale * value } else { value }
}
""")
        commands = '''var dose: f64[mg] = 500[mg];
dose += 250[mg];
dose
:type grams(double_mass(dose))
grams(double_mass(dose))
dose += 1[g];
dose = 2[s];
dose
let share = fraction(25[%]);
:type share
share
io::println(share)
let ratio = 2[mg] / 4[mg];
:type ratio
ratio
ratio as f64[%]
var plain = 0.25;
:type plain
plain = share;
plain
either(plain, dose, true)
f"{dose} / {ratio} / {ratio as f64[%]}" == "750 mg / 0.5 / 50 %"
20[Cel] + 20[Cel]
Cel::from_absolute(273.15[K])
'''
        ast = self.repl(commands, self.source)
        native = self.repl(commands, "--engine", "native", self.source)
        expected = ("dose : f64[mg]\n750 mg\nf64[g]\n1.5 g\n750 mg\nshare : f64[1]\n"
                    "f64[1]\n0.25\n0.25\nratio : f64[1]\nf64[1]\n0.5\n50 %\nplain : f64\n"
                    "f64\n0.25\n187.5 mg\ntrue\n0 Cel\n")
        self.assertEqual((ast.returncode, ast.stdout), (0, expected), ast.stderr)
        self.assertEqual(ast.stderr.count("[E_UNIT]"), 4, ast.stderr)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_keep_typed_values_across_linked_hot_reload(self):
        entry = """module temperatures;
import facade as adjustments;
fn caller(point: f64[Cel], enabled: bool, size: i32, label: str, delta: f64[K]) -> f64[Cel] {
    let prior = point + 1[K];
    let moved = adjustments::heat(prior, enabled, size, label, delta);
    moved + (prior - point)
}
"""
        original = """module worker;
export fn shift(point: f64[Cel], enabled: bool, size: i32, label: str, delta: f64[K]) -> f64[Cel] {
    if enabled && text::byte_len(label) == size { point + delta + 1[K] } else { point }
}
"""
        self.write(entry)
        worker = self.source.with_name("worker.sal")
        worker.write_text(original)
        self.source.with_name("facade.sal").write_text("module facade; export import worker.{shift as heat};")
        with self.live_native_repl(self.source) as (child, console, _, log):
            console("var room = 20[Cel];\n", "room : f64[Cel]")
            console('let label = "한";\n', "label : str")
            call = "caller(room, true, 3, label, 5[K])"
            before = log.read_text()
            console(":type " + call + "\n", "f64[Cel]")
            self.assertEqual(log.read_text(), before)
            pending = "let snapshot = { room += 1[K]; " + call + " };\n"
            self.native_pause(child, ":break adjustments::heat\n" + pending, "worker::shift", 2)
            # 다른 수량도 ABI에서 같은 double 슬롯을 쓰지만, 인터페이스는 호환되지 않는다.
            worker.write_text(original.replace("-> f64[Cel]", "-> f64[[degF]]"))
            rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", rejected)
            worker.write_text(original.replace("delta: f64[K]", "delta: f64[1]"))
            rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", rejected)
            worker.write_text(original.replace("+ 1[K]", "+ 10[K]"))
            self.write(entry.replace("+ 1[K]", "+ 100[K]"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "snapshot : f64[Cel]")
            console("snapshot\n", "38 Cel")
            console("room\n", "21 Cel")

            error = self.native_repl_diagnostic(
                child, "var discarded = { room += 5[K]; 2[K] / 0 };\n", b"division by zero")
            self.assertIn(b"[E_RUNTIME]", error)
            console("room\n", "21 Cel")
            self.native_repl_diagnostic(child, "discarded\n", b"[E_NAME]")
            self.native_pause(child, pending.replace("snapshot", "cancelled"), "worker::shift", 2)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console("room\n", "21 Cel")
            console(":clear\n" + call + "\n", "236 Cel")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"Native breakpoint cleared.", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_spatial_values_match_ast_and_compiled_programs(self):
        self.write('''module geometry;
fn point(x: i32) -> Point3<Lps> {
    Point3::<Lps>::new((x as f64) * 1[mm], 4[mm], 12[mm])
}
fn forward() -> Affine<Lps,Ras> { Affine::<Lps,Ras>::flip_xy() }
fn reverse() -> Affine<Ras,Lps> { Affine::<Ras,Lps>::flip_xy() }
fn apply(transform: Affine<Lps,Ras>, p: Point3<Lps>) -> Point3<Ras> { transform * p }
fn undo(transform: Affine<Ras,Lps>, p: Point3<Ras>) -> Point3<Lps> { transform * p }
fn main() {
    let origin = Point3::<Ras>::new(0[mm], 0[mm], 0[mm]);
    let original = point(3);
    let flip = forward();
    let flipped = apply(flip, original);
    io::println(original);
    io::println(flip);
    io::println(f"{flip}: {flipped}");
    io::println(flipped.distance(origin));
}
''')
        commands = '''point(3)
point(1 + 2)
var p = point(3);
let flip = forward();
var back = reverse();
back = Affine::<Ras,Lps>::flip_xy();
let q = apply(flip, p);
:type apply(flip, p)
:type back
q
io::println(back)
io::println(q)
undo(back, q).distance(p)
q.distance(Point3::<Ras>::new(-3[mm], -4[mm], 12[mm]))
q.distance(Point3::<Ras>::new(0[mm], 0[mm], 0[mm]))
f"{back}: {q}" == "Affine<Ras,Lps>::flip_xy: Point3<Ras>(-3 mm, -4 mm, 12 mm)"
p = q;
p.distance(q)
apply(back, p)
Point3::<Lps>::new(3[cm], 4[mm], 12[mm])
p
'''
        ast = self.repl(commands, self.source)
        native = self.repl(commands, "--engine", "native", self.source)
        lps = "Point3<Lps>(3 mm, 4 mm, 12 mm)"
        ras = "Point3<Ras>(-3 mm, -4 mm, 12 mm)"
        expected = (f"{lps}\n{lps}\np : Point3<Lps>\nflip : Affine<Lps,Ras>\nback : Affine<Ras,Lps>\n"
                    f"q : Point3<Ras>\nPoint3<Ras>\nAffine<Ras,Lps>\n{ras}\n"
                    f"Affine<Ras,Lps>::flip_xy\n{ras}\n0 mm\n0 mm\n13 mm\ntrue\n{lps}\n")
        self.assertEqual((ast.returncode, ast.stdout), (0, expected), ast.stderr)
        self.assertEqual(ast.stderr.count("[E_SPACE]"), 3, ast.stderr)
        self.assertEqual(ast.stderr.count("[E_UNIT]"), 1, ast.stderr)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))

        binary = self.source.with_name("geometry")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        expected_bytes = (f"{lps}\nAffine<Lps,Ras>::flip_xy\nAffine<Lps,Ras>::flip_xy: {ras}\n13 mm\n").encode()
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", self.source], b""),
            ([BINARY, "run", "--engine", "mir", self.source], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", self.source), b"main()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected_bytes, b""), args)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_spatial_bindings_and_frames_survive_linked_hot_reload(self):
        entry = """module geometry;
import facade as changes;
fn caller(p: Point3<Lps>, flip: Affine<Lps,Ras>, count: i32, label: str, distance: f64[mm]) -> Point3<Ras> {
    let held = flip * p;
    let replacement = changes::mapped(p, flip, count, label, held, distance);
    if held.distance(replacement) == distance { replacement } else { held }
}
"""
        original = """module worker;
export fn shift(p: Point3<Lps>, flip: Affine<Lps,Ras>, count: i32, label: str,
                held: Point3<Ras>, distance: f64[mm]) -> Point3<Ras> {
    if text::byte_len(label) == count && (flip * p).distance(held) == 0[mm] && distance == 13[mm] {
        Point3::<Ras>::new(1[mm], 2[mm], 3[mm])
    } else { held }
}
"""
        self.write(entry)
        worker = self.source.with_name("worker.sal")
        worker.write_text(original)
        self.source.with_name("facade.sal").write_text("module facade; export import worker.{shift as mapped};")
        with self.live_native_repl(self.source) as (child, console, _, log):
            console("var tracked = Point3::<Lps>::new(2[mm], 0[mm], 0[mm]);\n", "tracked : Point3<Lps>")
            console("let flip = Affine::<Lps,Ras>::flip_xy();\n", "flip : Affine<Lps,Ras>")
            call = 'caller(tracked, flip, 3, "한", 13[mm])'
            compile_log = log.read_text()
            console(":type " + call + "\n", "Point3<Ras>")
            self.assertEqual(log.read_text(), compile_log)
            pending = "let selected = { tracked = Point3::<Lps>::new(0[mm], 0[mm], 0[mm]); " + call + " };\n"
            self.native_pause(child, ":break changes::mapped\n" + pending, "worker::shift", 2)
            for incompatible in (
                original.replace("p: Point3<Lps>", "p: Point3<Ras>"),
                original.replace("flip: Affine<Lps,Ras>", "flip: Affine<Ras,Lps>"),
                original.replace("-> Point3<Ras>", "-> Point3<Lps>"),
            ):
                worker.write_text(incompatible)
                rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"module interface changed", rejected)

            worker.write_text(original.replace("1[mm], 2[mm], 3[mm]", "3[mm], 4[mm], 12[mm]"))
            self.write(entry.replace("== distance", "== 14[mm]"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "selected : Point3<Ras>")
            console("selected\n", "Point3<Ras>(3 mm, 4 mm, 12 mm)")
            console("tracked\n", "Point3<Lps>(0 mm, 0 mm, 0 mm)")

            error = self.native_repl_diagnostic(
                child, "let discarded = { tracked = Point3::<Lps>::new(1e308[mm], 0[mm], 0[mm]); "
                "tracked.distance(Point3::<Lps>::new(-1e308[mm], 0[mm], 0[mm])) };\n",
                b"distance is not a finite f64")
            self.assertIn(b"[E_RUNTIME]", error)
            self.native_repl_diagnostic(child, "discarded\n", b"[E_NAME]")
            console("tracked\n", "Point3<Lps>(0 mm, 0 mm, 0 mm)")
            cancelled = pending.replace("selected", "cancelled").replace("new(0[mm]", "new(8[mm]")
            self.native_pause(child, cancelled, "worker::shift", 2)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console("tracked\n", "Point3<Lps>(0 mm, 0 mm, 0 mm)")
            console(":clear\n" + call + "\n", "Point3<Ras>(0 mm, 0 mm, 0 mm)")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"Native breakpoint cleared.", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cell_calls_use_latest_revision_without_a_cell_frame(self):
        self.write("""module cells;
import facade as api;
import worker as implementation;
fn left(n: i32) -> i32 { n + 10 }
fn right(n: i32) -> i32 { n + 20 }
""")
        worker = self.source.with_name("worker.sal")
        original = """module worker;
export fn work(n: i32) -> i32 { n + 30 }
fn private_value() -> i32 { 1 }
"""
        worker.write_text(original)
        self.source.with_name("facade.sal").write_text("module facade; export import worker.{work as adjusted};")
        expression = "left(2) + api::adjusted(left(1)) + right(4)"
        with self.live_native_repl(self.source) as (child, console, mode, log):
            console(":type " + expression + "\n", "i32")
            self.native_repl_diagnostic(child, "left(2) + implementation::private_value()\n", b"[E_MODULE_PRIVATE]")
            self.assertEqual(len(log.read_text().splitlines()), 1)
            console(":break left\nleft(1 + 1)\n", "12")
            self.native_pause(child, "left(left(1))\n", "cells::left", 1)
            console(":continue\n", "21")
            paused = self.native_pause(child, ":clear left\n:break api::adjusted\n" + expression + "\n",
                                       "worker::work", 1)
            self.assertNotIn(b"<repl>", paused)
            worker.write_text(original.replace("n + 30", "n + 300"))
            self.write(self.source.read_text().replace("n + 10", "n + 100").replace("n + 20", "n + 200"))
            mode.write_text("fail")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            # 왼쪽 첫 값과 대기 중인 work의 인자는 이전 모듈에서 얻었다. 오른쪽은 새 모듈에서 실행한다.
            console(":continue\n", "527")
            self.native_pause(child, expression + "\n", "worker::work", 1)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console(":clear\n" + expression + "\n", "707")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"Native breakpoint cleared.", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cell_predicates_keep_old_and_new_transitive_effect_requirements(self):
        original = """module cells;
fn noisy() -> bool { io::println(io::read_line()); true }
fn wrapping() -> bool { noisy() }
fn predicate() -> bool { leaf() }
fn leaf() -> bool { true }
fn unrelated() -> bool { false }
"""
        self.write(original)
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"first\nsecond\n")
        checks = "assert(wrapping())\n:type assert(wrapping())\n"
        ast = self.repl(checks, "--input", fixture, self.source)
        self.assertEqual((ast.returncode, ast.stdout), (0, ""), ast.stderr)
        self.assertEqual(ast.stderr.count("[E_TYPE]"), 2, ast.stderr)
        with self.live_native_repl(self.source, fixture) as (child, console, _, log):
            console("predicate()\n", "true")
            for command in checks.splitlines(keepends=True):
                self.native_repl_diagnostic(child, command, b"[E_TYPE]")
            self.assertEqual(len(log.read_text().splitlines()), 1)

            self.native_pause(child, ":break predicate\nassert(predicate())\n", "cells::predicate", 1)
            self.write(original.replace("{ leaf() }", "{ wrapping() }"))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"reload would change effects required by the active native cell", failed)
            console(":continue\ntext::byte_len(io::read_line())\n", "6")

            self.native_pause(child, ":clear predicate\n:break leaf\nassert(predicate())\n", "cells::leaf", 2)
            # 후보의 술어에서 leaf 호출을 뺐어도 이전 술어는 여전히 leaf를 부른다.
            self.write(original.replace("{ leaf() }", "{ true }").replace(
                "fn leaf() -> bool { true }", "fn leaf() -> bool { noisy() }"))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"reload would change effects required by the active native cell", failed)

            # 관련 없는 함수에 효과가 추가돼도 실행 중인 술어에는 영향을 주지 않는다.
            self.write(original.replace("fn unrelated() -> bool { false }", "fn unrelated() -> bool { noisy() }"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\ntext::byte_len(io::read_line())\n", "7")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_survives_producer_unload_and_input_survives_unwind(self):
        import select

        original = r'''module live;
fn harvest(prefix: str, literal: bool) -> str {
    if literal {
        "A-literal\0"
    } else {
        let value = f"A[{prefix}|{io::read_line()}]";
        if prefix == "한\0글" {
            text::field(f"discard⟪{value}⟪trailer", "⟪", 1)
        } else {
            value
        }
    }
}
fn run() {
    let literal = harvest("label", true);
    let heap = harvest("한\0글", false);
    let tail = harvest(heap, false);
    io::println(f"A caller:{literal}|{heap}|{tail}");
}
fn echo() { io::println(io::read_line()); }
fn failed(value: str) { let message = f"owned {value}"; assert(false); }
'''
        self.write(original)
        fixture = self.source.with_name("program input")
        fixture.write_bytes("first\0😀\r\nsecond\nconsumed\nretained\n".encode() + b"\xff\nlast")
        with self.live_native_repl(self.source, fixture) as (child, _, mode, log):
            def pause(commands):
                self.native_pause(child, commands, "live::harvest", 2)

            def send(commands):
                child.stdin.write(commands.encode())
                child.stdin.flush()

            def output(expected):
                expected = expected.encode()
                got = b""
                while len(got) < len(expected):
                    self.assertTrue(select.select([child.stdout], [], [], 10)[0], (expected, got))
                    chunk = os.read(child.stdout.fileno(), 8192)
                    self.assertTrue(chunk, (expected, got))
                    got += chunk
                self.assertEqual(got, expected)

            def version(label):
                return original.replace("A-literal", label + "-literal").replace("A[", label + "[").replace("A caller", label + " caller")

            pause(":break harvest\nrun()\n")
            self.write(version("B"))
            pause(":reload\n:continue\n")
            pause(":continue\n")
            # B를 내린 뒤에도 A 호출자는 B의 리터럴과 소유 문자열 조각을 가진다. 그 조각을 C에 넘긴다.
            self.write(version("C"))
            mode.write_text("unloadable")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.\n")
            send(":continue\n")
            heap = "B[한\0글|first\0😀\r\n]"
            output(f"A caller:B-literal\0|{heap}|C[{heap}|second\n]\n")

            pause("run()\n")
            pause(":continue\n")
            pause(":continue\n")  # 이번 호출의 첫 읽기에서 "consumed"를 소비했다.
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.\n")
            send("echo()\n")
            output("retained\n\n")
            self.native_repl_diagnostic(child, "echo()\n", b"cannot read a UTF-8 input line")
            self.native_repl_diagnostic(child, 'failed("literal argument")\n', b"assertion failed")
            send("echo()\necho()\n")
            output("last\n\n")

            pause("run()\n")
            pause(":continue\n")  # 멈춘 동안 EOF를 받으면 리터럴을 가진 호출자가 언와인드한다.
            end, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, end, err), (0, b"", b""))
        self.assertEqual(len(log.read_text().splitlines()), 4)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_nominal_examples_run_the_published_tests(self):
        for module, tests, expected in (
            ("enum", ("rejects_negative_counts", "guards_fall_through"), b"idle\nqueued 3\nretry\nheld 7\n"),
            ("pattern_bindings", ("both_variants_supply_a_count", "handles_the_other_paths"),
             b"idle\nready 2\nempty\nreview\n"),
        ):
            example = ROOT / "examples" / (module + ".sal")
            binary = self.source.with_name(module)
            built = invoke("build", "-o", binary, example)
            self.assertEqual(built.returncode, 0, built)
            commands = "".join(test + "()\n" for test in tests) + "main()\n"
            for args, stdin in (
                ([BINARY, "run", "--engine", "ast", example], b""),
                ([BINARY, "run", "--engine", "mir", example], b""),
                ([binary], b""),
                (self.repl_command("--engine", "native", example), commands.encode()),
            ):
                run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)
            cases = self.suite("--engines=both", target=example)["cases"]
            self.assertEqual({case["name"]: case["status"] for case in cases},
                             dict.fromkeys(tests, "passed"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_local_closure_consumes_argument_once(self):
        self.write("""module closures;
struct Token { id: i32; ~Token() { trace::audit("closed"); } }
fn consume() -> i32 {
    let action = move |token: Token| { token.id };
    action(Token { id: 5 })
}
""")
        result = self.repl("consume()\n", "--engine", "native", self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, "5\n", "audit:<masked>\n"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_nominal_cells_keep_privacy_and_move_checks(self):
        self.write("module sample; import left; import right; fn ready() -> bool { true }")
        module = """module NAME;
export struct Box { export label: str; secret: Phi<str>; }
export fn make(label: str) -> Box { Box { label, secret: Phi::new("PRIVATE-FIELD") } }
export fn read(box: Box) -> str { box.label }
export fn protected(box: Box) -> Phi<str> { box.secret }
"""
        for name in ("left", "right"):
            self.source.with_name(name + ".sal").write_text(module.replace("NAME", name))
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"unread\n")
        commands = '''ready()
:type left::make("type query")
left::make("PRIVATE-RESULT")
[left::make("PRIVATE-RESULT")]
left::protected(left::make("PRIVATE-RESULT"))
io::println(left::make("visible").label)
let retained = left::make("PRIVATE-DECL");
var retained_array = [left::make("PRIVATE-DECL")];
:own retained
:own retained_array
left::make("PRIVATE-OUTPUT").secret
{ io::read_line(); io::println(left::protected(left::make("PRIVATE-OUTPUT"))) }
{ io::read_line(); io::println(left::read(right::make("PRIVATE-OTHER-MODULE"))) }
{ io::read_line(); let b = left::make("PRIVATE-REUSED"); left::read(b); left::read(b) }
text::byte_len(io::read_line())
'''
        run = self.repl(commands, "--engine", "native", "--input", fixture, self.source)
        self.assertEqual((run.returncode, run.stdout),
                         (0, "true\nleft::Box\n<left::Box>\n<[left::Box; 1]>\n<masked>\nvisible\n7\n"), run.stderr)
        for code, count in (("E_NAME", 2), ("E_MODULE_PRIVATE", 1), ("E_MOVE", 1), ("E_PHI", 1), ("E_TYPE", 3)):
            self.assertEqual(run.stderr.count(f"[{code}]"), count, run.stderr)
        self.assertNotIn("PRIVATE-", run.stdout + run.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_nominal_owners_move_only_on_entered_calls(self):
        import select

        self.write("""module sample;
import worker as api;
fn flow(value: str) -> str {
    let first = api::step([api::seed(value), api::seed("unused-first")]);
    let second = api::step([api::seed("second"), api::seed("unused-second")]);
    io::println(api::label(second));
    api::label(first)
}
fn zero() -> i32 { 0 }
""")
        worker = self.source.with_name("worker.sal")
        first = r'''module worker;
export struct Packet { label: str; notes: [str; 2]; }
export fn seed(label: str) -> Packet { Packet { label, notes: [f"keep-{label}"; 2] } }
export fn step(packets: [Packet; 2]) -> Packet {
    for item in packets { return Packet { label: f"A:{item.label}", notes: item.notes }; }
    assert(false)
}
export fn label(item: Packet) -> str { f"{item.label}/{item.notes[1]}" }
export fn crash(item: Packet) { assert(false); }
export fn combine(item: Packet, n: i32) -> i32 { n }
'''
        worker.write_text(first)
        with self.live_native_repl(self.source) as (child, console, _, _):
            def output(expected):
                seen = b""
                while len(seen) < len(expected):
                    self.assertTrue(select.select([child.stdout], [], [], 10)[0], seen)
                    chunk = os.read(child.stdout.fileno(), 4096)
                    self.assertTrue(chunk, seen)
                    seen += chunk
                self.assertEqual(seen, expected)

            console("var kept: i32 = 2;\n", "kept : i32")
            cell = '{ kept = 9; io::println(flow("first")); }\n'
            self.native_pause(child, ":break api::step\n" + cell, "worker::step", 2)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console("kept\n", "2")

            self.native_pause(child, cell, "worker::step", 2)
            worker.write_text(first.replace("label: str; notes: [str; 2];", "notes: [str; 2]; label: str;"))
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", refused)
            worker.write_text(first.replace("notes: [str; 2]; }",
                                            'notes: [str; 2]; ~Packet() { log::info("unexpected cleanup"); } }'))
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", refused)
            worker.write_text(first.replace('f"A:{item.label}"', r'f"B:{item.label}\0"'))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_pause(child, ":continue\n", "worker::step", 2)
            worker.write_text(first.replace('f"A:{item.label}"', 'f"C:{item.label}"'))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":continue\n:clear\n", b"Native breakpoint cleared.")
            output(b"C:second/keep-second\nB:first\x00/keep-first\n")
            console("kept\n", "9")

            failure = self.native_repl_diagnostic(child, '{ kept = 7; api::crash(api::seed("discard")); }\n',
                                                 b"assertion failed")
            self.assertIn(f"{worker}:9:".encode(), failure)
            self.native_repl_diagnostic(child, 'api::combine(api::seed("discard"), 1/zero())\n',
                                        b"i32 division by zero")
            console("kept\n", "9")
            console('api::label(api::seed("recovered")) == "recovered/keep-recovered"\n', "true")
            self.native_pause(child, ":break api::step\n" + cell, "worker::step", 2)
            out, err = child.communicate(timeout=12)  # 아직 피호출자가 넘겨받지 않은 이동 전용 인자를 EOF 뒤 언와인드한다.
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_destructor_examples_and_terminal_double_panic(self):
        guards = ROOT / "examples/guards.sal"
        commands = (b':type Guard { label: "PRIVATE-QUERY" }\n'
                    b'main()\nGuard { label: "PRIVATE-TRANSIENT" }\n')
        run = subprocess.run(self.repl_command("--engine", "native", guards), input=commands,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        self.assertEqual((run.returncode, run.stdout),
                         (0, b"Guard\nfirst\naudit:<masked>\naudit:<masked>\ndone\naudit:<masked>\n<Guard>\n"))

        panic = ROOT / "examples/cleanup_panic.sal"
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"one\ntwo\n")
        run = subprocess.run(self.repl_command("--engine", "native", "--input", fixture, panic),
                             input=b"main()\n", stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        self.assertEqual((run.returncode, run.stdout),
                         (0, b"night patients 2\n" + b"audit:<masked>\n" * 4))
        run = self.repl("main()\n:help\n", "--engine", "native", panic)
        self.assertEqual((run.returncode, run.stdout, run.stderr),
                         (1, "night patients 0\n", "audit:<masked>\n"
                          "module:25:30: [E_RUNTIME] double panic while unwinding: i32 division by zero\n"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_double_panic_skips_locals_of_failing_destructor(self):
        self.write("""module demo;
struct Marker {
    label: i32;
    ~Marker() { io::println(self.label); }
}
struct Local {
    label: i32;
    fails: bool;
    ~Local() {
        let late = Marker { label: 444 };
        io::println(self.label);
        if self.fails { assert(false); }
    }
}
struct Guard {
    divisor: i32;
    fails_cleanup: bool;
    ~Guard() {
        let local = Local { label: 123, fails: self.fails_cleanup };
        io::println(321);
        let quotient = 1 / self.divisor;
    }
}
fn gate() {}
fn run(fails: bool, fails_cleanup: bool) {
    let older = Marker { label: 555 };
    let guard = Guard { divisor: 0, fails_cleanup };
    gate();
    if fails { assert(false); }
}
""")
        first = self.repl("run(false, false)\n9\n", "--engine", "native", self.source)
        self.assertEqual((first.returncode, first.stdout, first.stderr),
                         (0, "321\n123\n444\n555\n9\n", "module:21:26: [E_RUNTIME] i32 division by zero\n"))
        second = self.repl("run(true, false)\n9\n", "--engine", "native", self.source)
        self.assertEqual((second.returncode, second.stdout, second.stderr),
                         (1, "321\n", "module:21:26: [E_RUNTIME] double panic while unwinding: i32 division by zero\n"))
        cancelled = self.repl(":break gate\nrun(false, true)\n:cancel\n9\n", "--engine", "native", self.source)
        self.assertEqual((cancelled.returncode, cancelled.stdout, cancelled.stderr),
                         (1, "321\n123\n", "Native breakpoint set: demo::gate.\n"
                          "Paused before native call: demo::gate (depth 2).\n"
                          "module:12:25: [E_RUNTIME] double panic while unwinding: assertion failed\n"))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_destructors_use_latest_same_module_identity_without_pausing(self):
        self.write("""module demo;
import left;
import right;
fn run() {
    let old = left::make(1);
    left::gate();
    let retired = right::make(2);
    left::gate();
    io::println(10);
}
""")
        first = """module NAME;
export struct Token { id: i32; ~Token() { io::println(tag(self.id)); AFTER } }
export fn make(id: i32) -> Token { Token { id } }
fn tag(id: i32) -> i32 { BASE + id }
export fn gate() {}
"""
        left = self.source.with_name("left.sal")
        right = self.source.with_name("right.sal")
        left.write_text(first.replace("NAME", "left").replace("AFTER", "gate();").replace("BASE", "100"))
        right.write_text(first.replace("NAME", "right").replace("AFTER", "").replace("BASE", "200"))
        with self.live_native_repl(self.source) as (child, _, _, _):
            self.native_pause(child, ":break left::gate\nrun()\n", "left::gate", 2)
            right.write_text(right.read_text().replace("200", "400"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_pause(child, ":continue\n", "left::gate", 2)
            left.write_text(left.read_text().replace("100", "500").replace("io::println(tag(self.id))",
                                                                            "io::println(tag(self.id) + 1)"))
            right.write_text(right.read_text().replace("400", "600").replace("io::println(tag(self.id))",
                                                                              "io::println(tag(self.id) + 2)"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            child.stdin.write(b":continue\n:quit\n")
            child.stdin.flush()
            out, err = child.communicate(timeout=15)
        self.assertEqual((child.returncode, out, err), (0, b"10\n604\n502\n", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_destructors_keep_old_predicate_obligations_through_reload(self):
        first = """module demo;
struct Token { id: i32; ~Token() { cleanup(self.id); } }
fn cleanup(n: i32) {}
fn gate() -> bool { true }
fn test() -> i32 { assert({ let token = Token { id: 12 }; gate() }); 70 }
"""
        self.write(first)
        with self.live_native_repl(self.source) as (child, console, _, _):
            self.native_pause(child, ":break gate\ntest()\n", "demo::gate", 2)
            second = first.replace("assert({ let token = Token { id: 12 }; gate() }); 70", "72")
            self.write(second)
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            third = second.replace("fn cleanup(n: i32) {}", "fn cleanup(n: i32) { io::println(n); }")
            self.write(third)
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"destructor effects required by native predicates", refused)
            console(":continue\n", "70")
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("test()\n", "72")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_destructor_panic_during_cancellation_is_primary(self):
        self.write("""module demo;
struct Guard {
    label: i32;
    fails: bool;
    ~Guard() { io::println(self.label); if self.fails { assert(false); } }
}
fn gate() {}
fn run(fails: bool) {
    let older = Guard { label: 11, fails: false };
    let newer = Guard { label: 22, fails };
    gate();
}
""")
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("var value: i32 = 3;\n", "value : i32")
            self.native_pause(child, ":break gate\n{ value = 8; run(true); }\n", "demo::gate", 2)
            failure = self.native_repl_diagnostic(child, ":cancel\n", b"assertion failed")
            self.assertIn(b"module:5:", failure)
            self.assertNotIn(b"double panic", failure)
            self.assertEqual(child.stdout.read(6), b"22\n11\n")
            console("value\n", "3")
            failure = self.native_repl_diagnostic(child, "Guard { label: 33, fails: true }\n", b"assertion failed")
            self.assertNotIn(b"double panic", failure)
            self.assertEqual(child.stdout.read(3), b"33\n")
            console("value\n", "3")
            self.native_pause(child, "run(false)\n", "demo::gate", 2)
            end, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, end, err), (0, b"22\n11\n", b""))
        for close in ("", ":quit\n"):
            run = self.repl(":break gate\nrun(true)\n" + close, "--engine", "native", self.source)
            self.assertEqual((run.returncode, run.stdout), (1, "22\n11\n"), run.stderr)
            self.assertEqual(run.stderr.count("[E_RUNTIME]"), 1, run.stderr)
            self.assertIn("module:5:", run.stderr)
            self.assertNotIn("double panic", run.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_rejects_unsupported_module_interfaces_and_options(self):
        for source, message in (
            ("module sample; async fn f() -> i32 { 1 }", "requires synchronous modules"),
        ):
            self.write(source)
            rejected = self.repl(":help\n", "--engine", "native", self.source)
            self.assertEqual((rejected.returncode, rejected.stdout), (2, ""))
            self.assertIn(message, rejected.stderr)
        for width in ("u8", "u16", "u32", "i64"):
            binding = "let" if width == "i64" else "const"
            for body, message in (
                (f"fn f() -> {width} {{ 1 }}", "unsupported native REPL parameter or result type"),
                (f"fn f() -> bool {{ {binding} N: {width} = 1; N > 0 }}", "unsupported native REPL function value type"),
            ):
                with self.subTest(width=width, body=body):
                    self.write("module sample; " + body)
                    self.assertEqual(invoke("check", "--library", self.source).returncode, 0)
                    result = self.repl("f()\n", "--engine", "native", self.source)
                    self.assertEqual((result.returncode, result.stdout, result.stderr),
                                     (2, "", f"salus repl: {message}\n"))
        for args in ((), ("--input", self.source)):
            rejected = self.repl("", "--engine", "native", *args)
            self.assertEqual((rejected.returncode, rejected.stdout, rejected.stderr),
                             (2, "", "usage: salus repl --engine native [--sanitize-native] [--input FILE] MODULE.sal|FILE.salproj\n"))
        for args in (("--engine",), ("--engine", "unknown"), ("--engine", "native", "--engine", "native"),
                     ("--sanitize-native", self.source),
                     ("--sanitize-native", "--engine", "native", "--sanitize-native", self.source)):
            rejected = self.repl("", *args)
            self.assertEqual((rejected.returncode, rejected.stdout, rejected.stderr),
                             (2, "", "usage: salus repl --engine native [--sanitize-native] [--input FILE] MODULE.sal|FILE.salproj\n"))


if __name__ == "__main__":
    run_cli_unittest(globals())
