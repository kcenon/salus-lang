#!/usr/bin/env python3
"""3-engine (AST, MIR, Native) regression tests for salus.path, salus.cli, and structured --help."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class StdlibPathCliTests(unittest.TestCase):
    def _run_all_engines(self, src_text: str, extra_args: list[str] | None = None) -> dict[str, str]:
        outputs: dict[str, str] = {}
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ("ast", "mir", "native"):
                cmd = [str(SALUS), "run", "--engine", engine, str(src)]
                if extra_args:
                    cmd.append("--")
                    cmd.extend(extra_args)
                res = subprocess.run(cmd, cwd=tmp_path, capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, f"engine={engine} failed:\n{res.stderr}")
                outputs[engine] = res.stdout
        self.assertEqual(outputs["ast"], outputs["mir"], "AST vs MIR output mismatch")
        self.assertEqual(outputs["ast"], outputs["native"], "AST vs Native output mismatch")
        return outputs

    def test_salus_path_three_engines(self) -> None:
        src = (
            'module test_path;\n'
            'import salus.path;\n'
            'fn main() {\n'
            '    io::println(path::is_absolute("/usr/bin"));\n'
            '    io::println(path::is_absolute("src/main.sal"));\n'
            '    io::println(path::join("/var/log", "salus.log"));\n'
            '    io::println(path::join("/var/log/", "salus.log"));\n'
            '    io::println(path::join("/var/log", "/etc/salus.conf"));\n'
            '    io::println(path::join("", "rel/file.sal"));\n'
            '    io::println(path::dirname("/a/b/c.sal"));\n'
            '    io::println(path::dirname("/a/b/c/"));\n'
            '    io::println(path::dirname("/only"));\n'
            '    io::println(path::dirname("plain.sal"));\n'
            '    io::println(path::basename("/a/b/c.sal"));\n'
            '    io::println(path::basename("/a/b/dir///"));\n'
            '    io::println(path::basename("/"));\n'
            '    io::println(path::extension("/a/b/archive.tar.gz"));\n'
            '    io::println(path::extension(".salusrc"));\n'
            '    io::println(path::extension("README"));\n'
            '    io::println(path::stem("/a/b/archive.tar.gz"));\n'
            '    io::println(path::stem(".salusrc"));\n'
            '    io::println(path::normalize("///a//b/./c/../d/"));\n'
            '    io::println(path::normalize("/../../etc"));\n'
            '    io::println(path::normalize("a/../../b/./c"));\n'
            '    io::println(path::normalize(""));\n'
            '}\n'
        )
        out = self._run_all_engines(src)["ast"].splitlines()
        self.assertEqual(
            out,
            [
                "true",
                "false",
                "/var/log/salus.log",
                "/var/log/salus.log",
                "/etc/salus.conf",
                "rel/file.sal",
                "/a/b",
                "/a/b",
                "/",
                chr(46),
                "c.sal",
                "dir",
                "/",
                "gz",
                "",
                "",
                "archive.tar",
                ".salusrc",
                "/a/b/d",
                "/etc",
                "../b/c",
                chr(46),
            ],
        )

    def test_salus_cli_three_engines(self) -> None:
        src = (
            'module test_cli;\n'
            'import salus.cli;\n'
            'fn main() {\n'
            '    io::println(cli::has_flag("--verbose"));\n'
            '    io::println(cli::has_flag("--quiet"));\n'
            '    io::println(cli::has_flag("--after-sep"));\n'
            '    io::println(cli::has_flag_with_opts("--verbose", "--out,-o"));\n'
            '    io::println(cli::has_flag_with_opts("bin.out", "--out,-o"));\n'
            '    io::println(cli::get_option("--mode", "default"));\n'
            '    io::println(cli::get_option("--out", "a.out"));\n'
            '    io::println(cli::get_option("--missing", "fallback"));\n'
            '    io::println(cli::positional_count_with_opts("--out,-o"));\n'
            '    io::println(cli::positional_at_with_opts(0, "--out,-o"));\n'
            '    io::println(cli::positional_at_with_opts(1, "--out,-o"));\n'
            '    io::println(cli::positional_at_with_opts(2, "--out,-o"));\n'
            '    io::println(cli::positional_at_with_opts(9, "--out,-o"));\n'
            '}\n'
        )
        args = ["--verbose", "--mode=fast", "--out", "bin.out", "input.sal", "--", "--after-sep"]
        out = self._run_all_engines(src, extra_args=args)["ast"].splitlines()
        self.assertEqual(
            out,
            [
                "true",
                "false",
                "false",
                "true",
                "false",
                "fast",
                "bin.out",
                "fallback",
                "2",
                "input.sal",
                "--after-sep",
                "",
                "",
            ],
        )

    def test_structured_help_sections_and_parser_parity(self) -> None:
        res = subprocess.run([str(SALUS), "--help"], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("Core CLI Commands:", res.stdout)
        self.assertIn("Verification, Debugging & Compliance Commands:", res.stdout)
        self.assertIn("salus run [--engine ast|mir|native]", res.stdout)
        self.assertIn("salus build [-o OUTPUT]", res.stdout)
        # Ensure every command advertised in --help is recognized by the parser
        # (not rejected with the unknown-command fallback "expected a command and a source file").
        advertised: list[str] = []
        for line in res.stdout.splitlines():
            stripped = line.strip()
            if stripped.startswith("salus "):
                tok = stripped.split()[1]
                if not tok.startswith("-") and not tok.startswith("<"):
                    if tok not in advertised:
                        advertised.append(tok)
        self.assertGreaterEqual(len(advertised), 15)
        for cmd in advertised:
            if cmd in ("lsp", "dap", "repl"):
                continue
            probe = subprocess.run([str(SALUS), cmd], capture_output=True, text=True)
            self.assertNotIn(
                "unknown command",
                probe.stderr.lower(),
                f"advertised command `{cmd}` was unknown: {probe.stderr}",
            )
            if cmd not in ("run", "build", "debug", "emit-llvm"):
                self.assertNotIn(
                    "expected a command and a source file",
                    probe.stderr,
                    f"advertised command `{cmd}` fell through to missing-command error: {probe.stderr}",
                )
        # Reverse parity: every dispatched subcommand in main.cpp and cli_pkg.cpp
        # must appear in --help output so parser and help cannot silently drift.
        import re
        main_src = (ROOT / "compiler" / "prototype" / "cli" / "main.cpp").read_text(encoding="utf-8")
        dispatched = set(re.findall(r'string_view\(argv\[1\]\)\s*==\s*"([a-z][a-z0-9-]*)"', main_src))
        dispatched |= set(re.findall(r'\bcommand\s*==\s*"([a-z][a-z0-9-]*)"', main_src))
        for cmd in sorted(dispatched):
            self.assertIn(cmd, advertised, f"dispatched command `{cmd}` missing from --help")
        pkg_src = (ROOT / "compiler" / "prototype" / "cli" / "cli_pkg.cpp").read_text(encoding="utf-8")
        pkg_subs = set(re.findall(r'sub\s*==\s*"([a-z][a-z0-9-]*)"', pkg_src))
        for sub in sorted(pkg_subs):
            self.assertRegex(
                res.stdout,
                rf"salus pkg <[^>]*\b{re.escape(sub)}\b[^>]*>",
                f"pkg subcommand `{sub}` missing from --help",
            )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
