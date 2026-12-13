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
            '    io::println(cli::get_option("--mode", "default"));\n'
            '    io::println(cli::get_option("--out", "a.out"));\n'
            '    io::println(cli::get_option("--missing", "fallback"));\n'
            '    io::println(cli::positional_count());\n'
            '    io::println(cli::positional_at(0));\n'
            '    io::println(cli::positional_at(1));\n'
            '    io::println(cli::positional_at(2));\n'
            '    io::println(cli::positional_at(9));\n'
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
                "fast",
                "bin.out",
                "fallback",
                "3",
                "bin.out",
                "input.sal",
                "--after-sep",
                "",
            ],
        )

    def test_structured_help_sections(self) -> None:
        res = subprocess.run([str(SALUS), "--help"], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("Core CLI Commands:", res.stdout)
        self.assertIn("Verification, Debugging & Compliance Commands:", res.stdout)
        self.assertIn("salus run [--engine ast|mir|native]", res.stdout)
        self.assertIn("salus build [-o OUTPUT]", res.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
