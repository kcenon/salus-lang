#!/usr/bin/env python3
"""Regression tests for generic struct destructors in debug and native REPL (#608)."""
from __future__ import annotations

import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv


def run_salus(*args: str, stdin: str = "", cwd: Path = ROOT) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        input=stdin,
        cwd=cwd,
        capture_output=True,
        text=True,
        timeout=60,
    )


def has_clangxx() -> bool:
    clang = os.environ.get("SALUS_CLANGXX") or "clang++"
    return shutil.which(clang) is not None


def read_stderr_until(proc: subprocess.Popen[bytes], marker: bytes, timeout: float = 15.0) -> bytes:
    data = b""
    deadline = time.monotonic() + timeout
    assert proc.stderr is not None
    fd = proc.stderr.fileno()
    while marker not in data:
        remaining = max(0.0, deadline - time.monotonic())
        ready, _, _ = select.select([fd], [], [], remaining)
        if not ready:
            raise AssertionError(f"timed out waiting for {marker!r}; got stderr={data!r}")
        chunk = os.read(fd, 4096)
        if not chunk:
            raise AssertionError(f"EOF before {marker!r}; got stderr={data!r}")
        data += chunk
    return data


def read_stdout_until(proc: subprocess.Popen[bytes], marker: bytes, timeout: float = 15.0) -> bytes:
    data = b""
    deadline = time.monotonic() + timeout
    assert proc.stdout is not None
    fd = proc.stdout.fileno()
    while marker not in data:
        remaining = max(0.0, deadline - time.monotonic())
        ready, _, _ = select.select([fd], [], [], remaining)
        if not ready:
            raise AssertionError(f"timed out waiting for {marker!r}; got stdout={data!r}")
        chunk = os.read(fd, 4096)
        if not chunk:
            raise AssertionError(f"EOF before {marker!r}; got stdout={data!r}")
        data += chunk
    return data


class TestGenericDestructorDebugRepl608(unittest.TestCase):
    def _native_repl_modes(self) -> list[tuple[str, ...]]:
        if sys.platform not in ("darwin", "linux") or not has_clangxx():
            return []
        modes: list[tuple[str, ...]] = [("--engine", "native")]
        # `salus repl --sanitize-native` requires a Clang ASan-instrumented host binary.
        if os.environ.get("SALUS_TEST_NATIVE_REPL_SANITIZE") == "1":
            modes.append(("--engine", "native", "--sanitize-native"))
        return modes

    def test_reproducer1_used_generic_struct_debug_and_native_repl(self) -> None:
        source = (
            "module repro1;\n"
            "struct Guard<T> {\n"
            "    value: T;\n"
            "    ~Guard() { io::println(1); }\n"
            "}\n"
            "fn main() {\n"
            "    let g = Guard::<i32> { value: 7 };\n"
            "    io::println(g.value);\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_bug608_r1_") as td:
            src = Path(td) / "repro1.sal"
            src.write_text(source, encoding="utf-8")

            mir = run_salus("run", str(src))
            self.assertEqual((mir.returncode, mir.stdout, mir.stderr), (0, "7\n1\n", ""))

            dbg = run_salus("debug", str(src), stdin="c\n")
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertEqual(dbg.stdout, "7\n1\n")
            self.assertNotIn("internal error", dbg.stderr.lower())
            self.assertIn("[program finished]", dbg.stderr)

            for flags in self._native_repl_modes():
                with self.subTest(flags=flags):
                    repl = run_salus("repl", *flags, str(src), stdin="main()\n:quit\n")
                    self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "7\n1\n", ""))

    def test_reproducer2_unused_generic_struct_debug_and_native_repl_cells(self) -> None:
        lib_source = (
            "module gmod;\n"
            "export struct Guard<T> {\n"
            "    export value: T;\n"
            "    ~Guard() { io::println(1); }\n"
            "}\n"
            "export fn ok() -> i32 { 42 }\n"
        )
        prog_source = (
            "module gprog;\n"
            "struct Guard<T> {\n"
            "    value: T;\n"
            "    ~Guard() { io::println(1); }\n"
            "}\n"
            "fn main() {\n"
            "    io::println(42);\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_bug608_r2_") as td:
            lib_src = Path(td) / "gmod.sal"
            lib_src.write_text(lib_source, encoding="utf-8")
            prog_src = Path(td) / "gprog.sal"
            prog_src.write_text(prog_source, encoding="utf-8")

            dbg = run_salus("debug", str(prog_src), stdin="c\n")
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertEqual(dbg.stdout, "42\n")
            self.assertNotIn("internal error", dbg.stderr.lower())

            commands = (
                "ok()\n"
                "{ let g = Guard::<i32> { value: 7 }; g.value }\n"
                "Guard::<i32> { value: 9 }\n"
                ":quit\n"
            )
            for flags in self._native_repl_modes():
                with self.subTest(flags=flags):
                    repl = run_salus("repl", *flags, str(lib_src), stdin=commands)
                    self.assertEqual(
                        (repl.returncode, repl.stdout, repl.stderr),
                        (0, "42\n1\n7\n1\n<Guard<i32>>\n", ""),
                    )

    def test_multiple_instantiations_drop_once_in_reverse_order(self) -> None:
        prog_source = (
            "module multi;\n"
            "export struct Guard<T> {\n"
            "    export tag: i32;\n"
            "    export value: T;\n"
            "    ~Guard() { io::println(self.tag); }\n"
            "}\n"
            "fn main() {\n"
            "    let a = Guard::<i32> { tag: 10, value: 7 };\n"
            "    let b = Guard::<bool> { tag: 20, value: true };\n"
            "    io::println(a.value);\n"
            "    io::println(b.value);\n"
            "}\n"
        )
        unused_source = (
            "module multi_unused;\n"
            "export struct Guard<T> {\n"
            "    export tag: i32;\n"
            "    export value: T;\n"
            "    ~Guard() { io::println(self.tag); }\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_bug608_multi_") as td:
            src = Path(td) / "multi.sal"
            src.write_text(prog_source, encoding="utf-8")
            unused_src = Path(td) / "multi_unused.sal"
            unused_src.write_text(unused_source, encoding="utf-8")

            expected = "7\ntrue\n20\n10\n"
            mir = run_salus("run", str(src))
            self.assertEqual((mir.returncode, mir.stdout, mir.stderr), (0, expected, ""))

            dbg = run_salus("debug", str(src), stdin="c\n")
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertEqual(dbg.stdout, expected)

            for flags in self._native_repl_modes():
                with self.subTest(flags=flags):
                    repl = run_salus("repl", *flags, str(src), stdin="main()\n:quit\n")
                    self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, expected, ""))

                    cell_cmd = (
                        "{ let a = Guard::<i32> { tag: 10, value: 1 }; "
                        "let b = Guard::<bool> { tag: 20, value: true }; "
                        "a.tag + b.tag }\n"
                        ":quit\n"
                    )
                    cell_repl = run_salus("repl", *flags, str(unused_src), stdin=cell_cmd)
                    self.assertEqual((cell_repl.returncode, cell_repl.stdout, cell_repl.stderr), (0, "20\n10\n30\n", ""))

    @unittest.skipUnless(os.name == "posix", "interactive debugger pipe test requires POSIX")
    def test_debug_hot_reload_edits_and_removes_generic_destructor_instantiation(self) -> None:
        base = (
            "module dbg_reload;\n"
            "struct Guard<T> { value: T; ~Guard() { io::println(100 + self.value); } }\n"
            "fn gate() { io::println(0); }\n"
            "fn main() {\n"
            "    let g = Guard::<i32> { value: 7 };\n"
            "    gate();\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_bug608_dbg_reload_") as td:
            src = Path(td) / "dbg_reload.sal"
            env = dict(os.environ, XDG_STATE_HOME=str(Path(td) / "state"))

            # Case A: edit generic destructor body while an instance is live on main's frame.
            src.write_text(base, encoding="utf-8")
            with subprocess.Popen(
                [str(SALUS), "debug", str(src)],
                env=env,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            ) as proc:
                try:
                    assert proc.stdin is not None
                    read_stderr_until(proc, b"(salus) ")
                    proc.stdin.write(b"b 3\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"(salus) ")
                    proc.stdin.write(b"c\n")
                    proc.stdin.flush()
                    paused = read_stderr_until(proc, b"(salus) ")
                    self.assertIn(b"[breakpoint]", paused)

                    src.write_text(base.replace("100 + self.value", "200 + self.value"), encoding="utf-8")
                    proc.stdin.write(b"reload\n")
                    proc.stdin.flush()
                    reloaded = read_stderr_until(proc, b"(salus) ")
                    self.assertIn(b"updated function bodies", reloaded)

                    out, err = proc.communicate(b"c\n", timeout=15)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertEqual(proc.returncode, 0, err.decode(errors="replace"))
            self.assertEqual(out.decode(), "0\n207\n")

            # Case B: remove the last construction of Guard::<i32> while an instance is live on main's frame.
            src.write_text(base, encoding="utf-8")
            removed = (
                "module dbg_reload;\n"
                "struct Guard<T> { value: T; ~Guard() { io::println(100 + self.value); } }\n"
                "fn gate() { io::println(0); }\n"
                "fn main() {\n"
                "    gate();\n"
                "}\n"
            )
            with subprocess.Popen(
                [str(SALUS), "debug", str(src)],
                env=env,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            ) as proc:
                try:
                    assert proc.stdin is not None
                    read_stderr_until(proc, b"(salus) ")
                    proc.stdin.write(b"b 3\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"(salus) ")
                    proc.stdin.write(b"c\n")
                    proc.stdin.flush()
                    paused = read_stderr_until(proc, b"(salus) ")
                    self.assertIn(b"[breakpoint]", paused)

                    src.write_text(removed, encoding="utf-8")
                    proc.stdin.write(b"reload\n")
                    proc.stdin.flush()
                    reloaded = read_stderr_until(proc, b"(salus) ")
                    self.assertIn(b"updated function bodies", reloaded)

                    out, err = proc.communicate(b"c\n", timeout=15)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertEqual(proc.returncode, 0, err.decode(errors="replace"))
            self.assertEqual(out.decode(), "0\n107\n")

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_native_repl_reload_edits_and_removes_generic_destructor_instantiation(self) -> None:
        if not has_clangxx():
            self.skipTest("clang++ is not available")
        base = (
            "module repl_reload;\n"
            "struct Guard<T> { value: T; ~Guard() { io::println(100 + self.value); } }\n"
            "fn gate() { io::println(0); }\n"
            "fn outer() {\n"
            "    let g = Guard::<i32> { value: 7 };\n"
            "    gate();\n"
            "}\n"
        )
        removed = (
            "module repl_reload;\n"
            "struct Guard<T> { value: T; ~Guard() { io::println(100 + self.value); } }\n"
            "fn gate() { io::println(0); }\n"
            "fn outer() {\n"
            "    gate();\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_bug608_repl_reload_") as td:
            src = Path(td) / "repl_reload.sal"

            # Case A: edit generic destructor body during paused :reload.
            src.write_text(base, encoding="utf-8")
            with subprocess.Popen(
                [str(SALUS), "repl", "--engine", "native", str(src)],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            ) as proc:
                try:
                    assert proc.stdin is not None
                    proc.stdin.write(b":break gate\nouter()\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"Paused before native call: repl_reload::gate (depth 2).\n")

                    src.write_text(base.replace("100 + self.value", "200 + self.value"), encoding="utf-8")
                    proc.stdin.write(b":reload\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"Native module reloaded.\n")

                    proc.stdin.write(b":continue\n")
                    proc.stdin.flush()
                    first_out = read_stdout_until(proc, b"207\n")
                    self.assertEqual(first_out, b"0\n207\n")

                    out, err = proc.communicate(b":quit\n", timeout=15)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertEqual((proc.returncode, out, err), (0, b"", b""))

            # Case B: remove last construction of Guard::<i32> during paused :reload while g is live.
            src.write_text(base, encoding="utf-8")
            with subprocess.Popen(
                [str(SALUS), "repl", "--engine", "native", str(src)],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            ) as proc:
                try:
                    assert proc.stdin is not None
                    proc.stdin.write(b":break gate\nouter()\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"Paused before native call: repl_reload::gate (depth 2).\n")

                    src.write_text(removed, encoding="utf-8")
                    proc.stdin.write(b":reload\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"Native module reloaded.\n")

                    proc.stdin.write(b":clear gate\n")
                    proc.stdin.flush()
                    read_stderr_until(proc, b"Native breakpoint cleared:")

                    proc.stdin.write(b":continue\n")
                    proc.stdin.flush()
                    first_out = read_stdout_until(proc, b"107\n")
                    self.assertEqual(first_out, b"0\n107\n")

                    proc.stdin.write(b"outer()\n")
                    proc.stdin.flush()
                    second_out = read_stdout_until(proc, b"0\n")
                    self.assertEqual(second_out, b"0\n")

                    out, err = proc.communicate(b":quit\n", timeout=15)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertEqual((proc.returncode, out, err), (0, b"", b""))


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
