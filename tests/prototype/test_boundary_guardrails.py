"""Unit tests for zero-Python compiler boundary, test_cli.py ratchet, and .gitattributes (#420 Phase 4)."""
from __future__ import annotations

import io
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import check_boundary  # noqa: E402


def _make_minimal_repo(tmp: Path, cli_lines: int = 10) -> None:
    (tmp / "compiler/prototype").mkdir(parents=True)
    (tmp / "runtime/abi").mkdir(parents=True)
    (tmp / "stdlib/salus").mkdir(parents=True)
    cli_path = tmp / check_boundary.TEST_CLI_REL
    cli_path.parent.mkdir(parents=True)
    cli_path.write_text(
        "".join(f"# line {i}\n" for i in range(cli_lines)),
        encoding="utf-8",
    )


class BoundaryGuardrailTests(unittest.TestCase):
    def test_repository_passes_boundary_guardrails(self) -> None:
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = check_boundary.main(["--root", str(ROOT)])
        self.assertEqual(rc, 0, err.getvalue() + out.getvalue())
        self.assertIn("0 Python invocations", out.getvalue())
        files_checked, violations = check_boundary.audit_zero_python_boundary(ROOT)
        self.assertGreater(files_checked, 50)
        self.assertEqual(violations, [])
        lines, ratchet_errs = check_boundary.audit_test_cli_ratchet(ROOT)
        self.assertEqual(lines, check_boundary.TEST_CLI_MAX_LINES)
        self.assertEqual(ratchet_errs, [])

    def test_detects_python_invocations_and_ignores_comments_and_makefile_test(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            _make_minimal_repo(tmp)
            (tmp / "compiler/prototype/ok.hpp").write_text(
                "// Python str.splitlines() mention in comment\n"
                "/* python3 also ignored in block comment */\n"
                'const char* kMsg = "See kcenon_deps.py for adapters";\n',
                encoding="utf-8",
            )
            (tmp / "compiler/prototype/Makefile").write_text(
                "all:\n\techo built\n\ntest: all\n\tpython3 ../../tests/prototype/test_cli.py\n",
                encoding="utf-8",
            )
            _checked, violations = check_boundary.audit_zero_python_boundary(tmp)
            self.assertEqual(violations, [])

            bad_cases = (
                ("compiler/prototype/bad.cpp", 'void run() { system("python3 // inline"); }\n', "bad.cpp:1:"),
                ("runtime/abi/bad.c", "void f(void) { /* ok */ system(\"python helper\"); }\n", "bad.c:1:"),
                ("stdlib/salus/bad.sal", 'fn bad() { let s = "python3.11"; }\n', "bad.sal:1:"),
                ("runtime/CMakeLists.txt", "find_package(Python3 REQUIRED)\n", "CMakeLists.txt:1:"),
                ("compiler/prototype/Makefile", "all:\n\tpython3 build_step\n\ntest: all\n\techo ok\n", "Makefile:2:"),
            )
            for rel, content, expected_needle in bad_cases:
                with self.subTest(rel=rel):
                    with tempfile.TemporaryDirectory() as sub_td:
                        sub = Path(sub_td)
                        _make_minimal_repo(sub)
                        target = sub / rel
                        target.parent.mkdir(parents=True, exist_ok=True)
                        target.write_text(content, encoding="utf-8")
                        _n, errs = check_boundary.audit_zero_python_boundary(sub)
                        self.assertEqual(len(errs), 1, errs)
                        self.assertIn(expected_needle, errs[0])

    def test_cli_line_count_ratchet_enforces_cap(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cap = 15
            _make_minimal_repo(tmp, cli_lines=cap)
            out_ok, err_ok = io.StringIO(), io.StringIO()
            with redirect_stdout(out_ok), redirect_stderr(err_ok):
                rc_ok = check_boundary.main(["--root", str(tmp), "--max-test-cli-lines", str(cap)])
            self.assertEqual(rc_ok, 0, err_ok.getvalue())

            (tmp / check_boundary.TEST_CLI_REL).write_text(
                "".join(f"# line {i}\n" for i in range(cap + 1)),
                encoding="utf-8",
            )
            out_bad, err_bad = io.StringIO(), io.StringIO()
            with redirect_stdout(out_bad), redirect_stderr(err_bad):
                rc_bad = check_boundary.main(["--root", str(tmp), "--max-test-cli-lines", str(cap)])
            self.assertEqual(rc_bad, 1)
            self.assertIn("exceeds ratchet baseline 15", err_bad.getvalue())

            (tmp / check_boundary.TEST_CLI_REL).write_text(
                "".join(f"# line {i}\n" for i in range(cap - 1)),
                encoding="utf-8",
            )
            out_under, err_under = io.StringIO(), io.StringIO()
            with redirect_stdout(out_under), redirect_stderr(err_under):
                rc_under = check_boundary.main(["--root", str(tmp), "--max-test-cli-lines", str(cap)])
            self.assertEqual(rc_under, 1)
            self.assertIn("below ratchet baseline 15", err_under.getvalue())

    def test_gitattributes_excludes_tests_and_review_from_linguist(self) -> None:
        attr_file = ROOT / ".gitattributes"
        self.assertTrue(attr_file.is_file())
        content = attr_file.read_text(encoding="utf-8")
        self.assertIn("tests/** linguist-detectable=false", content)
        self.assertIn("review/** linguist-detectable=false", content)

        res = subprocess.run(
            [
                "git",
                "check-attr",
                "linguist-detectable",
                "tests/sample/fixture.py",
                "review/sample/model.py",
                "compiler/prototype/main.cpp",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        lines = res.stdout.splitlines()
        self.assertEqual(
            lines,
            [
                "tests/sample/fixture.py: linguist-detectable: false",
                "review/sample/model.py: linguist-detectable: false",
                "compiler/prototype/main.cpp: linguist-detectable: unspecified",
            ],
        )


if __name__ == "__main__":
    unittest.main()
