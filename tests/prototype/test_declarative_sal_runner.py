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
            timeout=600,
            check=False,
        )

    def test_repo_ui_declarative_directory_passes(self) -> None:
        ui_dir = ROOT / "tests/ui/declarative"
        expected_count = len(list(ui_dir.glob("*.sal"))) + len(list(ui_dir.glob("*.case")))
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
        run_dir = ROOT / "tests/run/declarative"
        expected_count = len(list(run_dir.glob("*.sal"))) + len(list(run_dir.glob("*.case")))
        self.assertGreaterEqual(expected_count, 15)
        list_res = self.run_salus("test", "--list", "tests/run/declarative")
        self.assertEqual(list_res.returncode, 0, f"stderr:\n{list_res.stderr}\nstdout:\n{list_res.stdout}")
        listed_lines = [ln for ln in list_res.stdout.splitlines() if ln.startswith("listed ")]
        self.assertEqual(len(listed_lines), expected_count)

        json_res = self.run_salus("test", "--json", "--engines=both", "tests/run/declarative")
        self.assertEqual(json_res.returncode, 0, json_res.stderr)
        report = json.loads(json_res.stdout)
        self.assertEqual(report["engines"], "ast,mir,native;mir,native")
        self.assertEqual(report["engine_sets"], ["ast,mir,native", "mir,native"])
        self.assertGreaterEqual(report["without_ast"], 4)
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
            for passthrough in ("DEVELOPER_DIR", "SDKROOT", "TMPDIR", "LLVM_PROFILE_FILE"):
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

            run_res = self.run_salus(
                "test", "--engines=both", "tests/run/declarative/unit_arithmetic_and_conversion.sal", env=poison_env
            )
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
            self.assertEqual(native_report["engines"], "native")
            self.assertEqual(native_report["engine_sets"], ["native"])
            self.assertEqual(native_report["without_ast"], 1)
            by_name = {c["name"]: c for c in native_report["cases"]}
            self.assertEqual(set(by_name), {"all_engines", "ast_only"})
            self.assertEqual(by_name["all_engines"]["status"], "passed")
            self.assertEqual(by_name["all_engines"]["engines"], ["native"])
            self.assertEqual(by_name["ast_only"]["status"], "unsupported")
            self.assertEqual(by_name["ast_only"]["engines"], [])
            self.assertIn("not supported on engine native", by_name["ast_only"]["reason"])

            mir_native_only = tmp_path / "mir_native_only.sal"
            mir_native_only.write_text(
                "// engines: mir, native\nmodule t;\n#[test]\nfn only() { assert(true); }\n",
                encoding="utf-8",
            )
            no_cxx_env = {"HOME": os.environ.get("HOME", str(tmp_path)), "PATH": "", "SALUS_CLANGXX": str(tmp_path / "no-clangxx")}
            plain_no_cxx = self.run_salus("test", "--json", str(mir_native_only), env=no_cxx_env)
            self.assertEqual(plain_no_cxx.returncode, 0, plain_no_cxx.stdout + plain_no_cxx.stderr)
            plain_rep = json.loads(plain_no_cxx.stdout)
            self.assertEqual(plain_rep["engines"], "mir")
            self.assertEqual(plain_rep["cases"][0]["engines"], ["mir"])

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

    def test_extended_directives_and_case_directories(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)

            # 1. stdin inline + blank line + expect-stdout
            stdin_ok = tmp_path / "stdin_ok.sal"
            stdin_ok.write_text(
                "// engines: both\n"
                "// stdin: first line\n"
                "// stdin:\n"
                "// stdin: third\n"
                "// expect-stdout: stdin-ok\n"
                "module t;\n"
                "fn main() {\n"
                '    let a = io::read_line();\n'
                '    let b = io::read_line();\n'
                '    let c = io::read_line();\n'
                '    assert(a == "first line\\n");\n'
                '    assert(b == "\\n");\n'
                '    assert(c == "third\\n");\n'
                '    io::println("stdin-ok");\n'
                "}\n",
                encoding="utf-8",
            )
            res = self.run_salus("test", "--engines=both", str(stdin_ok))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            # 2. stdin-file confined relative path + escape rejections
            (tmp_path / "inputs").mkdir()
            (tmp_path / "inputs/payload.txt").write_text("alpha\nbeta\n", encoding="utf-8")
            stdin_file_ok = tmp_path / "stdin_file_ok.sal"
            stdin_file_ok.write_text(
                "// engines: both\n"
                "// stdin-file: inputs/payload.txt\n"
                "// expect-stdout: file-ok\n"
                "module t;\n"
                "fn main() {\n"
                '    let a = io::read_line();\n'
                '    let b = io::read_line();\n'
                '    assert(a == "alpha\\n");\n'
                '    assert(b == "beta\\n");\n'
                '    io::println("file-ok");\n'
                "}\n",
                encoding="utf-8",
            )
            res = self.run_salus("test", "--engines=both", str(stdin_file_ok))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            outside_dir = tmp_path / "outside_dir"
            outside_dir.mkdir()
            outside_secret = outside_dir / "secret.txt"
            outside_secret.write_text("secret\n", encoding="utf-8")
            sub_fixture_dir = tmp_path / "sub_fixture"
            sub_fixture_dir.mkdir()
            escape_link = sub_fixture_dir / "link.txt"
            escape_link.symlink_to(outside_secret)
            for label, rel_target in (
                ("missing", "inputs/does_not_exist.txt"),
                ("symlink_escape", "link.txt"),
            ):
                with self.subTest(stdin_file=label):
                    bad_in = (tmp_path if label == "missing" else sub_fixture_dir) / f"in_{label}.sal"
                    bad_in.write_text(
                        f"// stdin-file: {rel_target}\n// expect-stdout:\nmodule t;\nfn main() {{}}\n",
                        encoding="utf-8",
                    )
                    bad_res = self.run_salus("test", "--json", str(bad_in))
                    self.assertEqual(bad_res.returncode, 2, bad_res.stdout + bad_res.stderr)
                    self.assertEqual(json.loads(bad_res.stdout)["errors"][0]["code"], "E_TEST_TOOL")

            # 3. expect-exit with Result<void>::Err, panic, i32 return, and #[test] parity
            err_exit_ok = tmp_path / "err_exit_ok.sal"
            err_exit_ok.write_text(
                "// engines: both\n"
                "// expect-exit: 1\n"
                "// expect-stdout: before-err\n"
                "// expect-stderr: salus: [E_MAIN_ERR] main returned Err\n"
                "// expect-stderr-contains: [E_MAIN_ERR]\n"
                "// forbid-output: PRIVATE-SENTINEL\n"
                "module t;\n"
                'fn main() -> Result<void> { io::println("before-err"); return Err(Error::OutOfRange(1, 0, 1)); }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", "--engines=both", str(err_exit_ok))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            panic_exit_ok = tmp_path / "panic_exit_ok.sal"
            panic_exit_ok.write_text(
                "// engines: both\n"
                "// expect-exit: 1\n"
                "// expect-stderr: panic_exit_ok.sal:6:13: [E_RUNTIME] assertion failed\n"
                "// expect-stderr-contains: [E_RUNTIME]\n"
                "module t;\n"
                "fn main() { assert(false); }\n",
                encoding="utf-8",
            )
            res = self.run_salus("test", "--engines=both", str(panic_exit_ok))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            i32_exit0 = tmp_path / "i32_exit0.sal"
            i32_exit0.write_text(
                "// engines: both\n"
                "// expect-exit: 0\n"
                "// expect-stdout: done\n"
                "// expect-stderr: audit:trace-line\n"
                "module t;\n"
                'fn main() -> i32 { trace::audit("trace-line"); io::println("done"); return 7; }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", "--engines=both", str(i32_exit0))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            decl_err_no_expect_exit = tmp_path / "decl_err_no_expect_exit.sal"
            decl_err_no_expect_exit.write_text(
                "// engines: both\n"
                "// expect-stdout: before-err\n"
                "module t;\n"
                'fn main() -> Result<void> { io::println("before-err"); return Err(Error::OutOfRange(1, 0, 1)); }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", "--json", "--engines=both", str(decl_err_no_expect_exit))
            self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
            decl_err_case = json.loads(res.stdout)["cases"][0]
            self.assertEqual(decl_err_case["failure"]["code"], "E_TEST_RESULT")
            self.assertIn("Err Result", decl_err_case["failure"]["message"])

            for label, src_text, needle in (
                ("exit_mismatch_0", "// engines: both\n// expect-exit: 1\nmodule t;\nfn main() {}\n", "exit status mismatch: expected 1, got 0"),
                (
                    "exit_mismatch_err",
                    "// engines: both\n// expect-exit: 0\nmodule t;\nfn main() -> Result<void> { return Err(Error::OutOfRange(1, 0, 1)); }\n",
                    "exit status mismatch: expected 0, got 1",
                ),
                ("stderr_mismatch", "// engines: both\n// expect-stderr: nope\nmodule t;\nfn main() {}\n", "stderr mismatch"),
                (
                    "stderr_missing_substr",
                    "// engines: both\n// expect-stderr-contains: NOT_PRESENT\nmodule t;\nfn main() {}\n",
                    "stderr missing expected text",
                ),
                (
                    "forbid_run_stdout",
                    '// engines: both\n// forbid-output: PRIVATE-SENTINEL\nmodule t;\nfn main() { io::println("leak PRIVATE-SENTINEL"); }\n',
                    "forbidden output appeared",
                ),
                (
                    "forbid_run_stderr",
                    '// engines: both\n// forbid-output: PRIVATE-SENTINEL\nmodule t;\nfn main() { trace::audit("PRIVATE-SENTINEL"); }\n',
                    "forbidden output appeared",
                ),
            ):
                with self.subTest(neg_run=label):
                    neg_file = tmp_path / f"{label}.sal"
                    neg_file.write_text(src_text, encoding="utf-8")
                    neg_res = self.run_salus("test", "--json", "--engines=both", str(neg_file))
                    self.assertEqual(neg_res.returncode, 1, neg_res.stdout + neg_res.stderr)
                    msg = json.loads(neg_res.stdout)["cases"][0]["failure"]["message"]
                    self.assertIn(needle, msg)

            # 4. expect-error: E_CODE:COL, forbid-output in UI, and non-file "in ..." substrings
            ui_col_ok = tmp_path / "ui_col_ok.sal"
            ui_col_ok.write_text(
                "module t;\nfn main() {\n    let x: i32 = true; // expect-error: E_TYPE:18\n}\n",
                encoding="utf-8",
            )
            self.assertEqual(self.run_salus("test", str(ui_col_ok)).returncode, 0)

            ui_col_bad = tmp_path / "ui_col_bad.sal"
            ui_col_bad.write_text(
                "module t;\nfn main() {\n    let x: i32 = true; // expect-error: E_TYPE:5\n}\n",
                encoding="utf-8",
            )
            res = self.run_salus("test", "--json", str(ui_col_bad))
            self.assertEqual(res.returncode, 1)
            self.assertIn("column 5", json.loads(res.stdout)["cases"][0]["failure"]["message"])

            ui_forbid_ok = tmp_path / "ui_forbid_ok.sal"
            ui_forbid_ok.write_text(
                "// expect-error: E_PHI\n"
                "// forbid-output: PRIVATE-SENTINEL\n"
                'module t;\nfn main() { io::println(Phi::new("PRIVATE-SENTINEL")); }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", str(ui_forbid_ok))
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            ui_forbid_bad = tmp_path / "ui_forbid_bad.sal"
            ui_forbid_bad.write_text(
                "// expect-error: E_PHI\n"
                "// forbid-output: Phi\n"
                'module t;\nfn main() { io::println(Phi::new("PRIVATE-SENTINEL")); }\n',
                encoding="utf-8",
            )
            res = self.run_salus("test", "--json", str(ui_forbid_bad))
            self.assertEqual(res.returncode, 1)
            self.assertIn("forbidden output appeared", json.loads(res.stdout)["cases"][0]["failure"]["message"])

            ui_in_msg = tmp_path / "ui_in_msg.sal"
            ui_in_msg.write_text(
                "module t;\nfn main() {\n    let x = missing_sym; // expect-error: E_NAME in this scope\n}\n",
                encoding="utf-8",
            )
            res = self.run_salus("test", "--json", str(ui_in_msg))
            self.assertEqual(res.returncode, 1)
            # Confirms "in this scope" was treated as message substring, not a module path.
            self.assertIn('containing "in this scope"', json.loads(res.stdout)["cases"][0]["failure"]["message"])

            # 5. <case>.case/ multi-file run & UI fixtures + directory discovery
            suite_dir = tmp_path / "suite"
            suite_dir.mkdir()
            run_case = suite_dir / "alpha.case"
            run_case.mkdir()
            (run_case / "helper.sal").write_text(
                'module helper;\nexport fn greet(name: str) -> str { f"hi {name}" }\n',
                encoding="utf-8",
            )
            (run_case / "main.sal").write_text(
                "// engines: both\n"
                "// stdin: world\n"
                "// expect-stdout: case-ok\n"
                "module alpha;\n"
                "import helper;\n"
                'fn main() { let line = io::read_line(); let msg = helper::greet(line); assert(msg == "hi world\\n"); io::println("case-ok"); }\n',
                encoding="utf-8",
            )
            res_suite = self.run_salus("test", "--json", "--engines=both", str(suite_dir))
            self.assertEqual(res_suite.returncode, 0, res_suite.stdout + res_suite.stderr)
            suite_rep = json.loads(res_suite.stdout)
            self.assertEqual([c["name"] for c in suite_rep["cases"]], ["alpha"])
            self.assertEqual(suite_rep["cases"][0]["status"], "passed")
            res_direct_case = self.run_salus("test", "--filter", "alpha", "--engines=both", f"{run_case}/")
            self.assertEqual(res_direct_case.returncode, 0, res_direct_case.stdout + res_direct_case.stderr)
            res_direct_main = self.run_salus("test", "--filter", "alpha", "--engines=both", str(run_case / "main.sal"))
            self.assertEqual(res_direct_main.returncode, 0, res_direct_main.stdout + res_direct_main.stderr)

            ui_case = tmp_path / "ui_mod.case"
            (ui_case / "sub").mkdir(parents=True)
            (ui_case / "sub/broken.sal").write_text(
                "module sub.broken;\nexport fn bad() -> i32 { true }\n",
                encoding="utf-8",
            )
            (ui_case / "main.sal").write_text(
                "// expect-error: E_TYPE in sub/broken.sal:2:26\n"
                "module main;\nimport sub.broken;\nfn main() { let _ = broken::bad(); }\n",
                encoding="utf-8",
            )
            res_ui_case = self.run_salus("test", "--json", str(ui_case))
            self.assertEqual(res_ui_case.returncode, 0, res_ui_case.stdout + res_ui_case.stderr)
            self.assertEqual(json.loads(res_ui_case.stdout)["cases"][0]["name"], "ui_mod")

            (ui_case / "main.sal").write_text(
                "// expect-error: E_TYPE in sub/broken.sal:2:10\n"
                "module main;\nimport sub.broken;\nfn main() { let _ = broken::bad(); }\n",
                encoding="utf-8",
            )
            res_ui_bad_col = self.run_salus("test", "--json", str(ui_case))
            self.assertEqual(res_ui_bad_col.returncode, 1)
            self.assertIn("in sub/broken.sal", json.loads(res_ui_bad_col.stdout)["cases"][0]["failure"]["message"])

            broken_case = tmp_path / "broken_missing.case"
            broken_case.mkdir()
            res_broken_case = self.run_salus("test", "--json", str(broken_case))
            self.assertEqual(res_broken_case.returncode, 2, res_broken_case.stdout + res_broken_case.stderr)
            self.assertIn("missing main.sal", json.loads(res_broken_case.stdout)["errors"][0]["message"])

    def test_malformed_and_conflicting_directives(self) -> None:
        bad_cases = (
            ("bad_code", "module t;\nfn main() { let x = 1; } // expect-error: BAD_CODE\n"),
            ("bad_col_zero", "module t;\nfn main() { let x = 1; } // expect-error: E_TYPE:0\n"),
            ("bad_loc_line", "// expect-error: E_TYPE in mod.sal:bad\nmodule t;\n"),
            ("bad_loc_traversal", "// expect-error: E_TYPE in ../secret.sal:1\nmodule t;\n"),
            ("bad_loc_inline", "module t;\nfn main() { let x = 1; } // expect-error: E_TYPE in mod.sal:1\n"),
            ("bad_loc_dup_col", "// expect-error: E_TYPE:2 in mod.sal:1:3\nmodule t;\n"),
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
                "conflict_ui_exit",
                "// expect-exit: 1\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_stdin",
                "// stdin: hi\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_stderr",
                "// expect-stderr: hi\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_stderr_contains",
                "// expect-stderr-contains: hi\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            (
                "conflict_ui_engines",
                "// engines: ast\nmodule t;\nfn main() { let x: bool = 1; } // expect-error: E_TYPE\n",
            ),
            ("conflict_stdin_both", "// stdin: a\n// stdin-file: a.txt\nmodule t;\nfn main() {}\n"),
            ("conflict_panic_exit0", "// expect-panic:\n// expect-exit: 0\nmodule t;\nfn main() {}\n"),
            ("bad_stdin_traversal", "// stdin-file: ../a.txt\nmodule t;\nfn main() {}\n"),
            ("bad_stdin_abs", "// stdin-file: /etc/passwd\nmodule t;\nfn main() {}\n"),
            ("dup_stdin_file", "// stdin-file: a.txt\n// stdin-file: b.txt\nmodule t;\nfn main() {}\n"),
            ("bad_exit_text", "// expect-exit: nope\nmodule t;\nfn main() {}\n"),
            ("bad_exit_range", "// expect-exit: 256\nmodule t;\nfn main() {}\n"),
            ("dup_exit", "// expect-exit: 0\n// expect-exit: 1\nmodule t;\nfn main() {}\n"),
            ("empty_forbid", "// forbid-output:   \nmodule t;\nfn main() {}\n"),
            ("empty_stderr_contains", "// expect-stderr-contains:\nmodule t;\nfn main() {}\n"),
            ("inline_stdout", 'module t;\nfn main() { io::println("x"); } // expect-stdout: x\n'),
            ("inline_audit", 'module t;\nfn main() { trace::audit("x"); } // expect-audit: x\n'),
            ("inline_stdin", 'module t;\nfn main() { let x = 1; } // stdin: x\n'),
            ("inline_stdin_file", 'module t;\nfn main() { let x = 1; } // stdin-file: a.txt\n'),
            ("inline_exit", 'module t;\nfn main() { let x = 1; } // expect-exit: 0\n'),
            ("inline_stderr", 'module t;\nfn main() { let x = 1; } // expect-stderr: x\n'),
            ("inline_stderr_contains", 'module t;\nfn main() { let x = 1; } // expect-stderr-contains: x\n'),
            ("inline_forbid", 'module t;\nfn main() { let x = 1; } // forbid-output: x\n'),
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
