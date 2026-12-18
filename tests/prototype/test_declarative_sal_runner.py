"""Tests for declarative .sal UI and 3-engine run fixtures in salus test (#420 Phase 2)."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))


class DeclarativeSalRunnerTests(unittest.TestCase):
    def run_salus(self, *args: str, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(SALUS), *args],
            cwd=str(ROOT),
            env=env,
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )

    def test_repo_ui_declarative_directory_passes(self) -> None:
        expected_count = len(list((ROOT / "tests/ui/declarative").glob("*.sal")))
        self.assertGreaterEqual(expected_count, 10)
        with tempfile.TemporaryDirectory() as tmp:
            junit_path = Path(tmp) / "ui-junit.xml"
            text_res = self.run_salus("test", "--junit", str(junit_path), "tests/ui/declarative")
            self.assertEqual(text_res.returncode, 0, f"stderr:\n{text_res.stderr}\nstdout:\n{text_res.stdout}")
            self.assertIn(f"{expected_count} passed, 0 failed, 0 errors", text_res.stdout)
            self.assertTrue(junit_path.is_file())
            self.assertIn(f'tests="{expected_count}" failures="0" errors="0"', junit_path.read_text(encoding="utf-8"))

            json_res = self.run_salus("test", "--json", "tests/ui/declarative")
            self.assertEqual(json_res.returncode, 0, json_res.stderr)
            report = json.loads(json_res.stdout)
            self.assertEqual(len(report["cases"]), expected_count)
            self.assertEqual(report["errors"], [])
            self.assertTrue(all(case["status"] == "passed" for case in report["cases"]))

    def test_repo_run_declarative_directory_all_three_engines(self) -> None:
        expected_count = len(list((ROOT / "tests/run/declarative").glob("*.sal")))
        self.assertGreaterEqual(expected_count, 15)
        text_res = self.run_salus("test", "--engines=both", "tests/run/declarative")
        self.assertEqual(text_res.returncode, 0, f"stderr:\n{text_res.stderr}\nstdout:\n{text_res.stdout}")
        self.assertIn(f"{expected_count} passed, 0 failed, 0 errors", text_res.stdout)

        json_res = self.run_salus("test", "--json", "--engines=both", "tests/run/declarative")
        self.assertEqual(json_res.returncode, 0, json_res.stderr)
        report = json.loads(json_res.stdout)
        self.assertEqual(report["engines"], "both")
        self.assertEqual(len(report["cases"]), expected_count)
        self.assertEqual(report["errors"], [])
        self.assertTrue(all(case["status"] == "passed" for case in report["cases"]))

    def test_existing_p0_ui_annotated_fixtures_pass(self) -> None:
        for rel in (
            "tests/ui/p0-forbidden-unit.sal",
            "tests/ui/p0-unused-result.sal",
            "tests/ui/p0-unused-owned-future.sal",
            "tests/ui/p0-unused-async-call.sal",
        ):
            with self.subTest(fixture=rel):
                res = self.run_salus("test", rel)
                self.assertEqual(res.returncode, 0, f"{rel} failed:\n{res.stderr}\n{res.stdout}")
                self.assertIn("1 passed, 0 failed, 0 errors", res.stdout)

    def test_zero_python_execution(self) -> None:
        clang_bin = os.environ.get("SALUS_CC") or shutil.which("clang")
        cxx_bin = os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")
        if not clang_bin or not cxx_bin:
            self.skipTest("clang and clang++ are required for zero-Python native test check")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            empty_bin = tmp_path / "empty-bin"
            empty_bin.mkdir()
            empty_env = {
                "HOME": os.environ.get("HOME", str(tmp_path)),
                "PATH": str(empty_bin),
                "SALUS_CC": clang_bin,
                "SALUS_CLANGXX": cxx_bin,
                "SALUS_CACHE_DIR": str(tmp_path / "cache"),
            }
            for passthrough in ("DEVELOPER_DIR", "SDKROOT", "TMPDIR"):
                if passthrough in os.environ:
                    empty_env[passthrough] = os.environ[passthrough]
            self.assertIsNone(shutil.which("python3", path=empty_env["PATH"]))
            self.assertIsNone(shutil.which("python", path=empty_env["PATH"]))

            ui_res = self.run_salus("test", "--engines=both", "tests/ui/declarative", env=empty_env)
            self.assertEqual(ui_res.returncode, 0, ui_res.stderr)
            ast_res = self.run_salus("test", "--engines=ast", "tests/run/declarative", env=empty_env)
            self.assertEqual(ast_res.returncode, 0, ast_res.stderr)
            mir_res = self.run_salus("test", "--engines=mir", "tests/run/declarative", env=empty_env)
            self.assertEqual(mir_res.returncode, 0, mir_res.stderr)

            # Preserve host linker PATH (e.g. ld on Ubuntu 26.04+) while blocking any python* lookup.
            poison_bin = tmp_path / "poison-bin"
            poison_bin.mkdir()
            for py_name in ("python", "python3", *(f"python3.{minor}" for minor in range(8, 16))):
                shim = poison_bin / py_name
                shim.write_text('#!/bin/sh\necho "PYTHON_MUST_NOT_RUN" >&2\nexit 99\n', encoding="utf-8")
                shim.chmod(0o755)
            poison_env = dict(os.environ)
            poison_env["PATH"] = f"{poison_bin}{os.pathsep}{os.environ.get('PATH', '')}"
            poison_env["SALUS_CC"] = clang_bin
            poison_env["SALUS_CLANGXX"] = cxx_bin
            poison_env["SALUS_CACHE_DIR"] = str(tmp_path / "cache")
            self.assertEqual(shutil.which("python3", path=poison_env["PATH"]), str(poison_bin / "python3"))
            self.assertEqual(shutil.which("python", path=poison_env["PATH"]), str(poison_bin / "python"))

            run_res = self.run_salus("test", "--engines=both", "tests/run/declarative", env=poison_env)
            self.assertEqual(run_res.returncode, 0, run_res.stderr)
            self.assertNotIn("PYTHON_MUST_NOT_RUN", run_res.stderr)

    def test_ui_negative_cases(self) -> None:
        cases = (
            (
                "missing_diagnostic",
                "module t;\nfn main() {\n    let x: i32 = 1; // expect-error: E_TYPE\n}\n",
                "compilation succeeded with no diagnostics",
            ),
            (
                "wrong_code",
                "module t;\nfn main() {\n    let x: bool = 1; // expect-error: E_UNIT\n}\n",
                "expected diagnostic [E_UNIT] on line 3",
            ),
            (
                "wrong_line",
                "module t;\nfn main() { // expect-error: E_TYPE\n    let x: bool = 1;\n}\n",
                "expected diagnostic [E_TYPE] on line 2",
            ),
            (
                "wrong_substring",
                "module t;\nfn main() {\n    let v = 1.0[cc]; // expect-error: E_UNIT nonexistent message\n}\n",
                'containing "nonexistent message"',
            ),
            (
                "unexpected_extra_diagnostic",
                "module t;\nfn a() { let x: bool = 1; } // expect-error: E_TYPE\nfn b() { let y: i32 = true; }\nfn main() {}\n",
                "unexpected diagnostic [E_TYPE] on line 3",
            ),
            (
                "string_literal_not_directive",
                'module t;\n// expect-error: E_TYPE\nfn main() {\n    let s = "// expect-error: E_UNIT";\n    io::println(s);\n}\n',
                "compilation succeeded with no diagnostics",
            ),
        )
        with tempfile.TemporaryDirectory() as tmp:
            for name, src_text, expected_fragment in cases:
                with self.subTest(case=name):
                    path = Path(tmp) / f"{name}.sal"
                    path.write_text(src_text, encoding="utf-8")
                    res = self.run_salus("test", "--json", str(path))
                    self.assertEqual(res.returncode, 1, res.stderr)
                    report = json.loads(res.stdout)
                    self.assertEqual(len(report["cases"]), 1)
                    case = report["cases"][0]
                    self.assertEqual(case["status"], "failed")
                    self.assertEqual(case["failure"]["code"], "E_TEST_RESULT")
                    self.assertIn(expected_fragment, case["failure"]["message"])

    def test_run_negative_and_engine_cases(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)

            stdout_mismatch = tmp_path / "stdout_mismatch.sal"
            stdout_mismatch.write_text(
                "// engines: both\n// expect-stdout: expected-line\n"
                'module t;\nfn main() { io::println("actual-line"); }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", "--json", "--engines=both", str(stdout_mismatch))
            self.assertEqual(res.returncode, 1)
            report = json.loads(res.stdout)
            self.assertEqual(report["cases"][0]["failure"]["code"], "E_TEST_RESULT")
            self.assertIn("stdout mismatch", report["cases"][0]["failure"]["message"])

            stdout_with_slashes = tmp_path / "stdout_slashes.sal"
            stdout_with_slashes.write_text(
                "// engines: both\n// expect-stdout: https://example.com\n"
                'module t;\nfn main() { io::println("https://example.com"); }\n',
                encoding="utf-8",
            )
            res_slashes = self.run_salus("test", "--engines=both", str(stdout_with_slashes))
            self.assertEqual(res_slashes.returncode, 0, res_slashes.stderr)

            missing_panic = tmp_path / "missing_panic.sal"
            missing_panic.write_text(
                "// engines: both\n// expect-panic: boom\n"
                "module t;\nfn main() {}\n",
                encoding="utf-8",
            )
            res_no_panic = self.run_salus("test", "--json", str(missing_panic))
            self.assertEqual(res_no_panic.returncode, 1)
            self.assertIn("expected runtime panic", json.loads(res_no_panic.stdout)["cases"][0]["failure"]["message"])

            wrong_panic = tmp_path / "wrong_panic.sal"
            wrong_panic.write_text(
                "// engines: both\n// expect-panic: different text\n"
                "module t;\nfn main() { assert(false); }\n",
                encoding="utf-8",
            )
            res_wrong_panic = self.run_salus("test", "--json", str(wrong_panic))
            self.assertEqual(res_wrong_panic.returncode, 1)
            self.assertIn(
                "panic output missing expected text",
                json.loads(res_wrong_panic.stdout)["cases"][0]["failure"]["message"],
            )

            audit_mismatch = tmp_path / "audit_mismatch.sal"
            audit_mismatch.write_text(
                "// engines: both\n// expect-audit: first\n// expect-audit: second\n"
                "module t;\nstruct G { label: str; ~G() { trace::audit(self.label); } }\n"
                'fn main() { let a = G { label: "first" }; let b = G { label: "second" }; }\n',
                encoding="utf-8",
            )
            res_audit_bad = self.run_salus("test", "--json", "--engines=both", str(audit_mismatch))
            self.assertEqual(res_audit_bad.returncode, 1, res_audit_bad.stdout + res_audit_bad.stderr)
            audit_report = json.loads(res_audit_bad.stdout)
            self.assertEqual(audit_report["cases"][0]["failure"]["code"], "E_TEST_RESULT")
            self.assertIn("audit mismatch", audit_report["cases"][0]["failure"]["message"])

            audit_panic = tmp_path / "audit_with_panic.sal"
            audit_panic.write_text(
                "// engines: both\n// expect-panic: assertion failed\n// expect-audit: unwound\n"
                "module t;\nstruct G { ~G() { trace::audit(\"unwound\"); } }\n"
                "fn main() { let _g = G {}; assert(false); }\n",
                encoding="utf-8",
            )
            res_audit_panic = self.run_salus("test", "--json", "--engines=both", str(audit_panic))
            self.assertEqual(res_audit_panic.returncode, 0, res_audit_panic.stdout + res_audit_panic.stderr)

            audit_only = tmp_path / "audit_only.sal"
            audit_only.write_text(
                "// engines: both\n// expect-audit: ping\n"
                'module t;\nfn main() { trace::audit("ping"); }\n',
                encoding="utf-8",
            )
            res_audit_only = self.run_salus("test", "--json", "--engines=both", str(audit_only))
            self.assertEqual(res_audit_only.returncode, 0, res_audit_only.stdout + res_audit_only.stderr)

            sub_dir = tmp_path / "engine_filter"
            sub_dir.mkdir()
            (sub_dir / "ast_only.sal").write_text(
                "// engines: ast, mir\n// expect-stdout: ast-mir-ok\n"
                'module a;\nfn main() { io::println("ast-mir-ok"); }\n',
                encoding="utf-8",
            )
            (sub_dir / "all_engines.sal").write_text(
                "// engines: both\n// expect-stdout: all-ok\n"
                'module b;\nfn main() { io::println("all-ok"); }\n',
                encoding="utf-8",
            )

            listed = self.run_salus("test", "--list", str(sub_dir))
            self.assertEqual(listed.returncode, 0, listed.stderr)
            self.assertIn("listed ast_only", listed.stdout)
            self.assertIn("listed all_engines", listed.stdout)

            filtered = self.run_salus("test", "--filter", "ast_only", str(sub_dir))
            self.assertEqual(filtered.returncode, 0, filtered.stderr)
            self.assertIn("passed ast_only", filtered.stdout)
            self.assertIn("1 passed, 0 failed, 0 errors", filtered.stdout)

            native_only = self.run_salus("test", "--json", "--engines=native", str(sub_dir))
            self.assertEqual(native_only.returncode, 0, native_only.stderr)
            native_report = json.loads(native_only.stdout)
            self.assertEqual([c["name"] for c in native_report["cases"]], ["all_engines"])
            self.assertEqual(native_report["cases"][0]["status"], "passed")

            cxx_bin = os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")
            if cxx_bin:
                fake_cxx = tmp_path / "fake_exit1_cxx"
                fake_cxx.write_text(
                    "#!/bin/sh\n"
                    'out=""\nprev=""\n'
                    'for arg in "$@"; do\n'
                    '  if [ "$prev" = "-o" ]; then out="$arg"; fi\n'
                    '  prev="$arg"\n'
                    'done\n'
                    f'if echo "$out" | grep -q "/program$"; then\n'
                    "  cat > \"$out\" <<'SH'\n#!/bin/sh\nexit 1\nSH\n"
                    '  chmod 755 "$out"\n  exit 0\n'
                    "fi\n"
                    f'exec "{cxx_bin}" "$@"\n',
                    encoding="utf-8",
                )
                fake_cxx.chmod(0o755)
                abn_sal = tmp_path / "abnormal_exit.sal"
                abn_sal.write_text(
                    "// engines: native\n// expect-panic:\nmodule t;\nfn main() {}\n",
                    encoding="utf-8",
                )
                env_fake = dict(os.environ)
                env_fake["SALUS_CLANGXX"] = str(fake_cxx)
                res_abn = self.run_salus("test", "--json", "--engines=native", str(abn_sal), env=env_fake)
                self.assertEqual(res_abn.returncode, 1, res_abn.stdout + res_abn.stderr)
                abn_case = json.loads(res_abn.stdout)["cases"][0]
                self.assertEqual(abn_case["failure"]["code"], "E_TEST_RESULT")
                self.assertIn("without [E_RUNTIME] diagnostic", abn_case["failure"]["message"])

    def test_malformed_and_conflicting_directives(self) -> None:
        bad_cases = (
            ("bad_code", "module t;\nfn main() { let x = 1; } // expect-error: BAD_CODE\n"),
            ("bad_engine", "// engines: bogus\n// expect-stdout: hi\nmodule t;\nfn main() {}\n"),
            (
                "conflict_ui_run",
                "// expect-stdout: hi\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_audit",
                "// expect-audit: x\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_engines",
                "// engines: ast\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            ("inline_stdout", 'module t;\nfn main() { io::println("x"); } // expect-stdout: x\n'),
            ("inline_audit", 'module t;\nfn main() { trace::audit("x"); } // expect-audit: x\n'),
        )
        with tempfile.TemporaryDirectory() as tmp:
            for name, src_text in bad_cases:
                with self.subTest(case=name):
                    path = Path(tmp) / f"{name}.sal"
                    path.write_text(src_text, encoding="utf-8")
                    res = self.run_salus("test", "--json", str(path))
                    self.assertEqual(res.returncode, 2, f"{name}: {res.stderr}\n{res.stdout}")
                    report = json.loads(res.stdout)
                    self.assertEqual(report["errors"][0]["code"], "E_TEST_TOOL")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
