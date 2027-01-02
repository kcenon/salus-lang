#!/usr/bin/env python3
"""AST interpreter feature freeze and ADR-017 amendment verification (#611)."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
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


class TestAstFreeze611(unittest.TestCase):
    def test_engine_ast_rejects_before_any_program_output(self) -> None:
        source = (
            "module m;\n"
            "fn main() {\n"
            '    io::println("must-not-print");\n'
            "    let p: Option<*const u8> = None;\n"
            "    io::println(p.is_none());\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_ast_freeze_") as td:
            src = Path(td) / "main.sal"
            src.write_text(source, encoding="utf-8")

            ast = run_salus("run", "--engine", "ast", str(src))
            self.assertEqual(ast.returncode, 1, ast.stderr)
            self.assertEqual(ast.stdout, "", "AST engine must not emit any stdout before E_AST rejection")
            self.assertIn("[E_AST]", ast.stderr)
            self.assertIn("--engine mir", ast.stderr)
            self.assertIn("salus run", ast.stderr)
            self.assertIn("salus build", ast.stderr)

            mir = run_salus("run", str(src))
            self.assertEqual(mir.returncode, 0, mir.stderr)
            self.assertEqual(mir.stdout, "must-not-print\ntrue\n")

            exe = Path(td) / "main_native"
            built = run_salus("build", "-o", str(exe), str(src))
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, "must-not-print\ntrue\n")

    def test_engine_ast_rejects_transitive_callee_on_untaken_branch(self) -> None:
        source = (
            "module m;\n"
            "fn helper() -> Option<*const u8> {\n"
            "    None\n"
            "}\n"
            "fn main() {\n"
            '    io::println("before");\n'
            "    if false {\n"
            "        let _p = helper();\n"
            "    }\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_ast_freeze_callee_") as td:
            src = Path(td) / "main.sal"
            src.write_text(source, encoding="utf-8")

            ast = run_salus("run", "--engine", "ast", str(src))
            self.assertEqual(ast.returncode, 1, ast.stderr)
            self.assertEqual(ast.stdout, "")
            self.assertIn("[E_AST]", ast.stderr)
            self.assertIn("--engine mir", ast.stderr)

            mir = run_salus("run", str(src))
            self.assertEqual(mir.returncode, 0, mir.stderr)
            self.assertEqual(mir.stdout, "before\n")

    def test_explore_schedules_ast_rejects_before_output(self) -> None:
        source = (
            "module m;\n"
            "async fn main() {\n"
            '    io::println("must-not-print");\n'
            "    let _p: Option<*const u8> = None;\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_ast_freeze_explore_") as td:
            src = Path(td) / "main.sal"
            src.write_text(source, encoding="utf-8")

            res = run_salus("run", "--engine", "ast", "--explore-schedules", str(src))
            self.assertEqual(res.returncode, 1, res.stderr)
            self.assertEqual(res.stdout, "")
            self.assertIn("[E_AST]", res.stderr)

    def test_ast_repl_rejects_pre_commit_and_keeps_earlier_bindings(self) -> None:
        mod_src = (
            "module repl_freeze;\n"
            "struct Guard {\n"
            "    id: i32;\n"
            "    ~Guard() {\n"
            "        io::println(9900 + self.id);\n"
            '        trace::audit("guard-dropped");\n'
            "    }\n"
            "}\n"
            "fn make_ptr_opt() -> Option<*const u8> {\n"
            "    None\n"
            "}\n"
            "fn ok_helper(v: i32) -> i32 {\n"
            "    v + 10\n"
            "}\n"
        )
        commands = "\n".join([
            "let a = 3",
            "let g = Guard { id: 1 }",
            "let p: Option<*const u8> = None",
            ":{",
            "{",
            '    io::println("must-not-print");',
            "    let _ = make_ptr_opt();",
            "}",
            ":}",
            "a + 4",
            "ok_helper(a)",
            ":own g",
            ":type a + 1",
            ":quit",
        ]) + "\n"
        with tempfile.TemporaryDirectory(prefix="salus_ast_freeze_repl_") as td:
            mod = Path(td) / "repl_freeze.sal"
            mod.write_text(mod_src, encoding="utf-8")

            res = run_salus("repl", "--engine", "ast", str(mod), stdin=commands)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertNotIn("must-not-print", res.stdout)
            self.assertIn("a : i32\n", res.stdout)
            self.assertIn("g : Guard\n", res.stdout)
            self.assertIn("7\n", res.stdout)
            self.assertIn("13\n", res.stdout)
            self.assertIn("g : Guard (owned)\n", res.stdout)
            self.assertIn("i32\n", res.stdout)
            self.assertIn("9901\n", res.stdout)

            # Both rejected cells emit E_AST naming the alternative engines, without clearing bindings.
            self.assertEqual(res.stderr.count("[E_AST]"), 2, res.stderr)
            self.assertIn("salus run", res.stderr)
            self.assertIn("--engine mir", res.stderr)
            self.assertIn("salus repl --engine native", res.stderr)
            self.assertNotIn("bindings cleared", res.stderr)
            self.assertEqual(res.stderr.count("audit:<masked>"), 1, res.stderr)

    def test_default_mir_repl_executes_post_freeze_features(self) -> None:
        mod_src = (
            "module repl_mir_post_freeze;\n"
            "struct Guard {\n"
            "    id: i32;\n"
            "    ~Guard() {\n"
            "        io::println(8800 + self.id);\n"
            "    }\n"
            "}\n"
            "fn make_ptr_opt() -> Option<*const u8> {\n"
            "    None\n"
            "}\n"
            "fn cohort_total() -> i32 {\n"
            "    let xs: [Phi<i32>; 3] = [Phi::new(10), Phi::new(20), Phi::new(5)];\n"
            "    Phi::aggregate_sum_i32(&xs, 3).unwrap_or(0)\n"
            "}\n"
        )
        commands = "\n".join([
            "let p: Option<*const u8> = make_ptr_opt()",
            "p.is_none()",
            "Box::new(10)",
            "let b = Box::new(Guard { id: 7 })",
            ":own b",
            'let s = Secret::new("top-secret-token")',
            "s.byte_len()",
            "s",
            'let pid = PatientId::new("  PT-42  ")',
            'let pid2 = PatientId::new("PT-42")',
            "pid.matches(&pid2)",
            "pid",
            "var outer: Vec<Vec<i32>> = Vec::<Vec<i32>>::new()",
            "var inner: Vec<i32> = Vec::<i32>::new()",
            "inner.push(19)",
            "outer.push(inner)",
            "outer.len()",
            "cohort_total()",
            'loinc!("2345-7").as_str()',
            ":quit",
        ]) + "\n"
        with tempfile.TemporaryDirectory(prefix="salus_mir_repl_") as td:
            mod = Path(td) / "repl_mir.sal"
            mod.write_text(mod_src, encoding="utf-8")

            for extra in ((), ("--engine", "mir")):
                res = run_salus("repl", *extra, str(mod), stdin=commands)
                self.assertEqual(res.returncode, 0, (extra, res.stderr))
                self.assertEqual(res.stderr, "", (extra, res.stderr))
                self.assertIn("true\n", res.stdout)
                self.assertIn("<Box<i32>>\n", res.stdout)
                self.assertIn("b : Box<Guard> (owned)\n", res.stdout)
                self.assertIn("<secret>\n", res.stdout)
                self.assertIn("16\n", res.stdout)
                self.assertIn("<masked>\n", res.stdout)
                self.assertIn("1\n", res.stdout)
                self.assertIn("35\n", res.stdout)
                self.assertIn("8807\n", res.stdout)
                self.assertNotIn("top-secret-token", res.stdout + res.stderr)
                self.assertNotIn("PT-42", res.stdout + res.stderr)

    def test_engines_both_and_verify_preserve_three_engine_comparison_and_directive(self) -> None:
        safe_fixture = (
            "// expect-stdout: 42\n"
            "module safe_case;\n"
            "fn main() {\n"
            "    io::println(40 + 2);\n"
            "}\n"
        )
        post_freeze_fixture = (
            "// engines: mir, native\n"
            "// expect-stdout: before\n"
            "// expect-stdout: true\n"
            "module mir_native_case;\n"
            "fn main() {\n"
            '    io::println("before");\n'
            "    let p: Option<*const u8> = None;\n"
            "    io::println(p.is_none());\n"
            "}\n"
        )
        unannotated_post_freeze = (
            "// expect-stdout: before\n"
            "// expect-stdout: true\n"
            "module unannotated_case;\n"
            "fn main() {\n"
            '    io::println("before");\n'
            "    let p: Option<*const u8> = None;\n"
            "    io::println(p.is_none());\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory(prefix="salus_ast_freeze_test_") as td:
            root = Path(td)
            safe_path = root / "safe_case.sal"
            mir_native_path = root / "mir_native_case.sal"
            safe_path.write_text(safe_fixture, encoding="utf-8")
            mir_native_path.write_text(post_freeze_fixture, encoding="utf-8")

            # Existing safe-subset fixture still compares all three engines under --engines=both.
            both_safe = run_salus("test", "--engines=both", "--json", str(safe_path))
            self.assertEqual(both_safe.returncode, 0, both_safe.stderr)
            safe_report = json.loads(both_safe.stdout)
            self.assertEqual(safe_report["engines"], "both")
            self.assertEqual(safe_report["without_ast"], 0)
            self.assertEqual(safe_report["cases"][0]["engines"], ["ast", "mir", "native"])

            # Post-freeze fixture with `// engines: mir, native` passes default `test` and `--engines=both`.
            default_new = run_salus("test", "--json", str(mir_native_path))
            self.assertEqual(default_new.returncode, 0, default_new.stderr)
            self.assertEqual(json.loads(default_new.stdout)["cases"][0]["engines"], ["mir"])

            both_new = run_salus("test", "--engines=both", "--json", str(mir_native_path))
            self.assertEqual(both_new.returncode, 0, both_new.stderr)
            new_report = json.loads(both_new.stdout)
            self.assertEqual(new_report["engines"], "mir,native")
            self.assertEqual(new_report["without_ast"], 1)
            self.assertEqual(new_report["cases"][0]["engines"], ["mir", "native"])

            # Directory containing both safe and post-freeze fixtures compares all 3 engines on safe
            # and mir+native on post-freeze under `salus verify` and `salus test --engines=both`.
            mixed = run_salus("test", "--engines=both", "--json", str(root))
            self.assertEqual(mixed.returncode, 0, mixed.stderr)
            mixed_report = json.loads(mixed.stdout)
            self.assertEqual(mixed_report["without_ast"], 1)
            self.assertEqual(sorted(mixed_report["engine_sets"]), ["ast,mir,native", "mir,native"])

            # Without `// engines: mir, native`, running `--engines=ast` rejects with E_AST before output.
            bad_dir = root / "bad"
            bad_dir.mkdir()
            bad_path = bad_dir / "unannotated.sal"
            bad_path.write_text(unannotated_post_freeze, encoding="utf-8")
            ast_only = run_salus("test", "--engines=ast", str(bad_path))
            self.assertEqual(ast_only.returncode, 1)
            self.assertIn("[E_AST]", ast_only.stderr)

    def test_adr017_and_contributor_docs_record_freeze_policy(self) -> None:
        adr_en = (ROOT / "docs/adr/adr-017-execution-engine-consolidation.md").read_text(encoding="utf-8")
        adr_ko = (ROOT / "docs/adr/adr-017-execution-engine-consolidation.ko.md").read_text(encoding="utf-8")
        self.assertIn("no scheduled removal", adr_en.lower())
        self.assertIn("Bounded Option B2", adr_en)
        self.assertIn("#593", adr_en)
        self.assertIn("제거 일정", adr_ko)
        self.assertIn("제한적 선택지 B2", adr_ko)
        self.assertIn("#593", adr_ko)

        for rel in ("CONTRIBUTING.md", "AGENTS.md", "tests/ui/declarative/README.md"):
            text = (ROOT / rel).read_text(encoding="utf-8")
            self.assertIn("mir, native", text, f"{rel} must document `// engines: mir, native`")
            self.assertIn("hand-derived expected output", text, f"{rel} must state expected-output requirement")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
