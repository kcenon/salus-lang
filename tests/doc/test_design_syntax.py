"""문법 생성, 문서 래퍼와 CLI 진단에 대한 인수 테스트이다."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
DOCCHECK = ROOT / "tools/doccheck"
sys.path.insert(0, str(DOCCHECK))
from design_examples import parse_snippet, snippet_layout
from design_syntax import DesignGrammar, Problem
from ebnf import compile_ebnf, GrammarError, Recognizer, ParseError
from scan import Snippet


GRAMMAR_PATH = ROOT / "spec/grammar.ebnf"


class GeneratorTests(unittest.TestCase):
    def test_optional_repeated_groups_literals_and_comments(self):
        grammar = """(* (; (* nested *) ) *)
            file = head { ("," | ";") head } [ "?" ] ;
            head = ("word" | IDENT) ;
            IDENT = ? [ lexical description; ] ? ;
        """
        recognizer = Recognizer(compile_ebnf(grammar))
        tokens = ["IDENT", "@,", "@word", "@;", "IDENT", "@?"]
        recognizer.parse("file", len(tokens), lambda t, i: i + 1 if t == tokens[i] else None)
        tokens[2] = "@?"
        with self.assertRaises(ParseError) as failure:
            recognizer.parse("file", len(tokens), lambda t, i: i + 1 if t == tokens[i] else None)
        self.assertEqual((failure.exception.position, failure.exception.expected), (2, {"IDENT", "@word"}))

    # 비어 있는 규칙과 왼쪽 재귀가 함께 있어도 파서가 종료하는지 확인한다. 일부만 맞는 입력을 전체 문장으로 승인해서도 안 된다.
    def test_left_recursion_nullable_cycles_and_sparse_matches(self):
        grammar = compile_ebnf('root = prefix "ab" suffix ; prefix = [ prefix "x" ] ; suffix = [ "y" suffix ] ;')
        recognizer = Recognizer(grammar)
        for text in ("ab", "xxxabyy", "ab" + "y" * 1000):
            recognizer.parse("root", len(text), lambda t, i: i + len(t) - 1 if text.startswith(t[1:], i) else None)
        with self.assertRaises(ParseError) as failure:
            text = "xxabyz"
            recognizer.parse("root", len(text), lambda t, i: i + len(t) - 1 if text.startswith(t[1:], i) else None)
        self.assertEqual(failure.exception.position, 5)
        self.assertIn("$end", failure.exception.expected)

    def test_bad_ebnf_points_at_the_definition(self):
        for grammar, row in (('ok = "x";\nfile = missing;', 2), ('ok = "x";\nok = "y";', 2),
                             ('ok = "x";\nfile = [ "y" ;', 2), ('file = (* unfinished', 1)):
            with self.subTest(grammar=grammar), self.assertRaises(GrammarError) as failure:
                compile_ebnf(grammar)
            self.assertEqual(failure.exception.line, row)
            self.assertGreater(failure.exception.column, 0)


class SyntaxTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.grammar = DesignGrammar(GRAMMAR_PATH.read_text(encoding="utf-8"))

    def snippet(self, text, kind="block"):
        return parse_snippet(self.grammar, Snippet("sample", 1, kind, text.splitlines()))

    def test_full_file_items_mixed_body_and_wrapped_tail(self):
        self.assertEqual(self.snippet("#![cfg(test)]\nmodule foo;\nimport foo.bar;"), ("file", False, 0))
        self.assertEqual(self.snippet("#![cfg(test)]\nfn helper();"), ("module", False, 0))
        self.assertEqual(self.snippet("#![cfg(test)]\nlet n = 1; n"), ("async-body", True, 0))
        self.assertEqual(self.snippet("import foo; fn helper();"), ("module", False, 0))
        self.assertEqual(self.snippet("fn helper(); import foo; struct A;"), ("module", False, 1))
        text = ('let x = fetch()?;\nimport a.{b, c};\nfn helper() { ... }\n'
                'import b as other;\nx.ready().await? // trailing comment')
        self.assertEqual(self.snippet(text), ("async-body", True, 2))
        self.assertEqual(self.snippet("let x = 1; print(x);"), ("async-body", False, 0))
        self.assertEqual(self.snippet("let x = 1;\n#[cfg(test)] if x > 0 { 1 } else { 0 }"),
                         ("async-body", True, 0))

    def test_hoists_leading_non_fn_items_without_changing_import_count_or_offsets(self):
        text = "struct Patient { id: PatientId; }\nenum Kind { A }\nconst LIM: i32 = 1;\nlet x = LIM;\nx"
        snip = Snippet("sample", 10, "block", text.splitlines())
        layout = snippet_layout(self.grammar, snip)
        self.assertEqual((layout.wrapper, layout.value_tail, layout.hoisted_imports), ("async-body", True, 0))
        self.assertEqual([s for s, off in layout.hoisted_items if off >= 0],
                         ["struct Patient { id: PatientId; }", "enum Kind { A }"])
        self.assertEqual([off for s, off in layout.hoisted_items if off >= 0],
                         [text.index("struct Patient"), text.index("enum Kind")])
        self.assertEqual(layout.tail_offset, text.rindex("x"))

        # Block-allowed items (fn, type, const, marker struct) stay inside async fn body.
        for line in ("fn local() -> i32 { 1 }", "type Hr = u16 in 0..=300;", "const C: i32 = 1;", "struct Marker;"):
            stay = Snippet("sample", 1, "block", [line, "let y = 1;"])
            stay_layout = snippet_layout(self.grammar, stay)
            self.assertEqual((stay_layout.wrapper, stay_layout.hoisted_items), ("async-body", ()), line)

    def test_imports_are_complete_and_never_stitch_a_statement(self):
        for text in ("module bad; let x = 1;", "fn f() { import a; }",
                     "let x =\nimport a;\n1;", "let x = P {} import a; ;",
                     "let x = 1; import x.{};", "let x = 1; import foo"):
            with self.subTest(text=text), self.assertRaises(Problem):
                self.snippet(text)
        self.assertEqual(self.snippet('let s = "import x;"; /* import b; */ s'), ("async-body", True, 0))
        with self.assertRaises(Problem):
            self.snippet("fn helper() {}", "file")

    def test_body_omission_is_limited_to_markdown_and_the_whole_body(self):
        for text in ("fn f() { ... }", "struct X { /* fewer fields */ ... }", "while active { ... }"):
            with self.subTest(text=text):
                self.snippet(text)
        for text in ("fn f() { a(); ... }", "struct X { ... ; }", "let x = ...;", "let a = [1, ...];"):
            with self.subTest(text=text), self.assertRaises(Problem):
                self.snippet(text)
        with self.assertRaises(Problem):
            self.snippet("module x; fn f() { ... }", "file")

    def test_lexical_modes_are_selected_by_grammar_context(self):
        for text in ("let n: Alias[mm[Hg]] = 1[kg/m2];", "let t: A<B<C>>=read();",
                     "let q = a >> b; target >>= 1;", "let refval = &&item; let b = a && b;",
                     "let u = 2[10*-3/uL]; let v = 1[mL/min/{1.73_m2}];",
                     "let u = 2[[hnsf'U]]; let xs = pair.0.1[n + 1];",
                     "let a = items[n + 1]; let b = (3[ms])[n + 1];"):
            with self.subTest(text=text):
                self.snippet(text)
        for text in ("let a = 3[n + 1];", "let a = 3[mg/];", "let t: A<B<C> = f();",
                     "let a = 2 << = 1;", "let x = left > > right;", "let a: T[mg//s];"):
            with self.subTest(text=text), self.assertRaises(Problem):
                self.snippet(text)

    def test_strings_interpolation_macros_and_unicode(self):
        for text in ('let 환자 = f"{{ok}} {f"{x + 1}":>8}";',
                     'let nested = f"{2[m{annotation)}]}";',
                     r"""let c = '\u{00000041}';""",
                     'let 文 = f"{f(value: 2):.2}";', r"""let c = '\u{1f600}';""",
                     "fn borrow<'t>(item: &'t str);", "let x = probe!([a, {b}], f\"{c}\");"):
            with self.subTest(text=text):
                self.snippet(text)
        for text in ('let s = f"{x + }";', 'let s = f"{x:++8}";', 'let s = f"{";',
                     'let s = "unclosed;', r'''let c = '\u{d800}';''',
                     "fn f<'fn>(item: &'fn str);", "fn f(x: &'i32 T);",
                     r"""let c = '\u{110000}';""", 'let x = probe!([a});', 'let x = 1; /* not closed'):
            with self.subTest(text=text), self.assertRaises(Problem):
                self.snippet(text)

    def test_expression_heads_calls_and_match_separators(self):
        for text in ("if (P { n: 1 }) {}", "if f(P { n: 1 }) {}", "let x = a |> t.run(2);",
                     "let x = a |> opt?.run(2);", "let y = (x |> f(1))?;", "let y = f(1, opt: 2,);", "let x = (if b {}) else {};",
                     "match n { -3..=0 => 1, 1 => {} 2 => 3 }"):
            with self.subTest(text=text):
                self.snippet(text)
        for text in ("if x == P { n: 1 } {}", "let x = if a {} else {} else {};",
                     "a |> f;", "a |> (f(1));", "a |> f(1)?;", "a |> f(1) + 2;", "f(opt: 1, 2);",
                     "match n { 1 => 1 2 => 2 }", "let x = a == b == c;", "fn var() {}"):
            with self.subTest(text=text), self.assertRaises(Problem):
                self.snippet(text)

    def test_editing_the_ebnf_changes_normal_and_doc_parses(self):
        original = GRAMMAR_PATH.read_text(encoding="utf-8")
        grammar = DesignGrammar(original.replace('"var" ) pattern', '"vary" ) pattern')
                                .replace('numeric_literal = ( INT | FLOAT )', 'numeric_literal = INT'))
        for kind, text in (("file", "module x; fn f() { var a = 3; }"), ("block", "var a = 3;"),
                           ("block", "let a = 1.2;")):
            snippet = Snippet("sample", 1, kind, [text])
            parse_snippet(self.grammar, snippet)
            with self.subTest(text=text), self.assertRaises(Problem):
                parse_snippet(grammar, snippet)
        parse_snippet(grammar, Snippet("sample", 1, "block", ["vary a = 3;"]))


class CommandTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        for folder in ("spec", "docs", "examples"):
            (self.root / folder).mkdir()
        shutil.copy(GRAMMAR_PATH, self.root / "spec/grammar.ebnf")
        self.put("spec/claims.md", "| ID | 구분 | 주장 | 조건과 한계 | 검증 수단 | 시험할 수 있는 단계 | 상태(상한) | 선언 위치 |\n"
                 "|---|---|---|---|---|---|---|---|\n| CL-01 | 보장 | 예 | 예 | 검사 | P0 | 설계만 | README 머리말 |\n")
        self.put("spec/diagnostics.md", "# 진단\n| ID | 의미 | 구현 범위 |\n|---|---|---|\n| \x60E_TYPE\x60 | 타입 | 시제품 |\n")
        self.put("README.md", "# 문법\n소개 [CL-01].\n")

    def put(self, relative, text):
        (self.root / relative).write_bytes(text.encode("utf-8"))

    def run_cli(self, *args):
        return subprocess.run([sys.executable, "-IB", str(DOCCHECK / "check.py"), "--root", str(self.root), *args],
                              capture_output=True, text=True, timeout=20)

    def test_original_failing_assignment_and_clean_legacy_report(self):
        original = (ROOT / "examples/batch_latency.sal").read_text(encoding="utf-8")
        self.put("examples/batch_latency.sal", original)
        result = self.run_cli("--syntax", "--json")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(result.stdout)["syntax"]["passed"], 1)
        self.put("examples/batch_latency.sal", original.replace("total += elapsed;", "total += ;"))
        self.assertEqual(self.run_cli().returncode, 0)
        failed = self.run_cli("--syntax")
        self.assertEqual(failed.returncode, 1)
        self.assertIn("examples/batch_latency.sal:12:18: design-syntax:", failed.stdout)

    # 문서의 인용·목록·한글 때문에 표시 위치가 달라져도 오류가 원본 Markdown의 실제 행·열을 가리켜야 한다.
    def test_physical_columns_include_quote_list_unicode_and_hoisted_import(self):
        rows = ["\ufeff# 작문", "> - ~~~salus", ">   let 값 = 0;", ">   import std.io;",
                '>   io::print("😀"); 값 += ;', ">   ~~~", "", "~~~salus", "let n = 0;", "import foo.{};", "~~~"]
        self.put("docs/snippet.md", "\r\n".join(rows) + "\r\n")
        failed = self.run_cli("--syntax", "--json")
        self.assertEqual(failed.returncode, 1)
        errors = [e for e in json.loads(failed.stdout)["errors"] if e["code"] == "design-syntax"]
        self.assertEqual([(e["line"], e["column"]) for e in errors], [(5, rows[4].rindex(";") + 1),
                                                                    (10, rows[9].index("}") + 1)])

    def test_markers_and_expectations_do_not_skip_syntax(self):
        fragments = ["// doc: fragment(앞 문맥, 검토자)\nlet x = ;",
                     '// doc: roadmap(import cpp, 예시, 검토자)\nimport cpp "x.h" as x;\nlet n = ;',
                     "// doc: requires borrowck-2\nlet r = ;", "let a = ; // expect-error: E_TYPE"]
        self.put("docs/snippet.md", "".join("~~~salus\n" + code + "\n~~~\n" for code in fragments))
        result = self.run_cli("--syntax", "--json")
        data = json.loads(result.stdout)
        self.assertEqual(result.returncode, 1)
        self.assertEqual((data["syntax"]["checked"], data["syntax"]["passed"]), (4, 0))
        self.assertEqual(sum(e["code"] == "design-syntax" for e in data["errors"]), 4)
        self.put("docs/snippet.md", "~~~salus\nlet n: i32 = true; // expect-error: E_TYPE\n~~~\n")
        self.assertEqual(self.run_cli("--syntax").returncode, 0)

    def test_example_readme_blocks_are_checked_like_other_docs(self):
        path = "examples/nested/README.md"
        (self.root / path).parent.mkdir()
        prefix = "# 예제\n참고 [CL-98].\n> ~~~salus\n> // 참고 [CL-99].\n"
        suffix = "\n> ~~~\n"
        self.put(path, prefix + "> let n: i32 = true; // expect-error: E_TYPE" + suffix)
        result = self.run_cli("--syntax", "--json")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        data = json.loads(result.stdout)
        item, = data["examples"]["items"]
        self.assertEqual((item["path"], item["kind"], item["line"]), (path, "block", 4))
        self.assertEqual(item["expectations"], [{"code": "E_TYPE", "line": 5}])
        self.assertEqual(data["syntax"]["passed"], 1)

        bad_line = "> let n = ; // expect-error: E_INVENTED"
        self.put(path, prefix + bad_line + suffix)
        result = self.run_cli("--syntax", "--json")
        self.assertEqual(result.returncode, 1, result.stderr + result.stdout)
        errors = {e["code"]: e for e in json.loads(result.stdout)["errors"]}
        self.assertEqual(set(errors), {"design-syntax", "invalid-expectation"})
        self.assertTrue(all((e["path"], e["line"]) == (path, 5) for e in errors.values()))
        self.assertEqual(errors["design-syntax"]["column"], bad_line.index(";") + 1)

    def test_invalid_and_missing_grammar(self):
        self.put("spec/grammar.ebnf", 'file = "x";\nunresolved = missing;\n')
        result = self.run_cli("--syntax", "--json")
        self.assertEqual(result.returncode, 1)
        error, = json.loads(result.stdout)["errors"]
        self.assertEqual((error["code"], error["path"], error["line"]), ("design-grammar", "spec/grammar.ebnf", 2))
        (self.root / "spec/grammar.ebnf").unlink()
        self.assertEqual(self.run_cli("--syntax").returncode, 2)


if __name__ == "__main__":
    unittest.main()
