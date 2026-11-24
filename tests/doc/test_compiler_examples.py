"""Exercise the compiler audit separately from the design-grammar checks."""

from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
sys.path.insert(0, str(ROOT / "tools/doccheck"))

import compiler_examples as audit
from design_examples import snippet_layout
from design_syntax import DesignGrammar
from scan import scan


class CompilerExamples(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.grammar = DesignGrammar((ROOT / "spec/grammar.ebnf").read_text(encoding="utf-8"))

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def put(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def snippet(self, body):
        self.put("README.md", body)
        snippets = scan(self.root)[1]
        self.assertEqual(len(snippets), 1)
        return snippets[0]

    def test_hoisted_token_and_korean_column_map_to_physical_source(self):
        raw = '> let label = "한글"; let value: i32 = true;'
        snippet = self.snippet("# 문서\n> ~~~salus\n> let a: i32 = 0;\n"
                               "> import dose.round;\n" + raw + "\n> ~~~\n")
        layout = snippet_layout(self.grammar, snippet)
        self.assertEqual(layout.hoisted_imports, 1)
        pieces = audit.compiler_pieces(layout)
        source = "".join(text for text, _ in pieces)
        rows = source.splitlines()
        imported = next((i, line) for i, line in enumerate(rows, 1) if "import" in line)
        marked = next((i, line) for i, line in enumerate(rows, 1) if "true" in line)
        self.assertEqual(audit.mapped_position(snippet, pieces, imported[0], imported[1].index("dose") + 1),
                         (4, len("> import ") + 1))
        self.assertEqual(audit.mapped_position(snippet, pieces, marked[0], marked[1].index("true") + 1),
                         (5, raw.index("true") + 1))
        wrapper = next(i for i, line in enumerate(rows, 1) if line.startswith("async fn __doc_example"))
        self.assertIsNone(audit.mapped_position(snippet, pieces, wrapper, 1))

    def test_rejects_wrong_location_code_or_extra_diagnostic(self):
        expected = [{"line": 5, "code": "E_TYPE"}]
        exact = {"line": 5, "code": "E_TYPE", "origin": "source"}
        classify = lambda records: audit.classify(1, "", records, [], expected)
        self.assertEqual(classify([exact]), ("expected-errors", [dict(expected[0], status="matched")], []))
        for wrong in (dict(exact, line=6), dict(exact, origin="linked"), dict(exact, origin="wrapper")):
            self.assertEqual(classify([wrong]), ("blocked", [dict(expected[0], status="missing")], [0]))
        self.assertEqual(classify([dict(exact, code="E_NAME")]),
                         ("diagnostic-mismatch", [dict(expected[0], status="wrong-code")], [0]))
        self.assertEqual(classify([exact, exact]), ("blocked", [dict(expected[0], status="matched")], [1]))
        self.assertEqual(audit.classify(0, "", [], [], expected)[0], "diagnostic-mismatch")
        self.assertEqual(audit.classify(2, "", [], ["usage error"], expected)[0], "tool-error")

    def test_most_specific_project_and_document_context(self):
        root = self.root
        parent = (root / "examples").resolve()
        nested = parent / "abc"
        nested.mkdir(parents=True)
        outer = parent / "outer.salproj"
        inner = nested / "inner.salproj"
        first = parent / "entry.sal"
        explicit = nested / "chosen.sal"
        projects = [(outer, first, parent), (inner, explicit, nested)]
        self.assertEqual(audit.project_for(nested / "library.sal", projects), inner)
        self.assertEqual(audit.project_for(first, projects), outer)
        self.put("tests/doc/prelude/projects.json", '{"README.md":{"demo":"examples/abc/inner.salproj"}}')
        self.assertEqual(audit.documented_projects(root, projects), {("README.md", "demo"): inner})
        self.put("tests/doc/prelude/projects.json", '{"README.md":{"demo":"examples/missing.salproj"}}')
        with self.assertRaisesRegex(ValueError, "unknown project"):
            audit.documented_projects(root, projects)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_complete_and_partial_markers(self):
        inputs = (
            ("module demo;\nfn f() { let value: i32 = true; }", 3, "expected-errors", "matched"),
            ("let value: i32 = true;", 2, "body-only", "matched"),
            ("let value: i32 = 8;\nvalue", None, "body-only", None),
            ("fn broken() -> i32 { ... }", None, "blocked", None),
        )
        for text, line, status, expected in inputs:
            with self.subTest(text=text):
                snippet = self.snippet("~~~salus\n" + text + "\n~~~\n")
                markers = {
                    "path": snippet.path, "kind": snippet.kind, "line": snippet.line, "mode": "normal",
                    "detail": "normal", "expectations": [] if line is None else [{"line": line, "code": "E_TYPE"}],
                }
                item = audit.check_snippet(self.root, SALUS, snippet, markers, self.grammar, [], {})
                self.assertEqual(item["status"], status, item)
                if expected:
                    self.assertEqual(item["expectations"], [{"line": line, "code": "E_TYPE", "status": expected}])


    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_root_readme_uses_its_own_import_directory(self):
        self.put("tools/round.sal", "module tools.round; export fn value() -> i32 { 8 }\n")
        snippet = self.snippet("> ~~~salus\n> import tools.round;\n> let n = round::value();\n> ~~~\n")
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                  "mode": "normal", "detail": "normal", "expectations": []}
        item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual((item["status"], item["prototype_outcome"], item["diagnostics"]),
                         ("body-only", "accepted", []), item)


if __name__ == "__main__":
    unittest.main()
