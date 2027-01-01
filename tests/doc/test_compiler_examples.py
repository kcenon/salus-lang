"""설계 문법 검사와 별도로 문서 예제의 실제 컴파일러 검사를 검증한다."""

from hashlib import sha256
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
sys.path.insert(0, str(ROOT / "tools/doccheck"))

import compiler_examples as audit
from design_examples import snippet_layout
from design_syntax import DesignGrammar
import markers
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

    @staticmethod
    def doc_module_options(modules):
        args = []
        for module in modules:
            args.extend(("--doc-module", f'{module["module"]}={ROOT / module["source"]}'))
            if module.get("public"):
                args.extend(("--doc-public", module["module"]))
        return args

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
            ("let value: i32 = true;", 2, "expected-errors", "matched"),
            ("let n: i32 = 300;\nlet b: u8 = u8::try_from(n)?;", None, "accepted", None),
            ("let value: i32 = 8;\nvalue", None, "accepted", None),
            ("module demo;\nfn score(a: i32, b: i32, c: i32) -> i32 { a + b + c }\n"
             "fn main() { let n = score(1, c: 3, b: 2); }", None, "accepted", None),
            ("fn documented() -> i32 { ... }", None, "accepted", None),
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
                if text.endswith("\nvalue"):
                    self.assertEqual(item["wrapper"], "async-result-inferred")
                if expected:
                    self.assertEqual(item["expectations"], [{"line": line, "code": "E_TYPE", "status": expected}])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_omitted_function_bodies_keep_declaration_diagnostics_on_the_original_columns(self):
        prefix = "> /* 한글 */ fn documented("
        for signature, token, expected in (
            ("value: i32 = 3) -> i32 pre(value > 0) post(r: r > 0)", None, None),
            ("value: Missing) -> i32", "Missing", "E_TYPE"),
            ("value: i32 = true) -> i32", "true", "E_TYPE"),
            ("value: i32) -> i32 pre(false + 1)", "+", "E_TYPE"),
            ("value: i32) -> i32 post(r: r + 1)", "+", "E_TYPE"),
            ("value: i32) -> Result<_>", "Result<_>", "E_TYPE"),
        ):
            with self.subTest(signature=signature):
                raw = prefix + signature + " { /* near the omitted body */ ... }"
                snippet = self.snippet("> ~~~salus\n" + raw + "\n> ~~~\n")
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line, "mode": "normal",
                          "detail": "normal", "expectations": [] if not expected else [{"line": 2, "code": expected}]}
                item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(item["status"], "expected-errors" if expected else "accepted", item)
                rows = [(d["line"], d["column"], d["code"], d["origin"]) for d in item["diagnostics"]]
                if expected:
                    self.assertEqual(rows, [(2, raw.index(token) + 1, expected, "source")])
                else:
                    self.assertEqual(rows, [])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_standalone_document_example_does_not_enable_function_omissions(self):
        path = self.put("examples/case.sal", "module real; fn value() -> i32 { ... }\n")
        snippet = next(s for s in scan(self.root)[1] if s.path == path.relative_to(self.root).as_posix())
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line, "mode": "normal",
                  "detail": "normal", "expectations": []}
        item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(item["status"], "blocked", item)
        self.assertEqual([(d["code"], d["origin"]) for d in item["diagnostics"]], [("E_SYNTAX", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_omitted_structure_requires_a_fragment_marker_only_if_fields_are_needed(self):
        header = "> ~~~salus\n> struct Sample { ... }\n"
        field = "> /* 한글 */ let x = Sample {}.reading;"
        for body, mode, state, expected in (
            ("> let sample: Sample = Sample {};", "normal", "accepted", []),
            (field, "normal", "blocked", [(3, field.index("reading") + 1, "E_DOC_FRAGMENT", "source")]),
            (field, "fragment", "deferred", []),
        ):
            with self.subTest(body=body, mode=mode):
                snippet = self.snippet(header + body + "\n> ~~~\n")
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                          "mode": mode, "detail": mode, "expectations": []}
                item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(item["status"], state, item)
                self.assertEqual(item.get("fragment_required", False), bool(expected), item)
                self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in item.get("diagnostics", [])],
                                 expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_fragment_requirement_preserves_independent_type_diagnostics(self):
        snippet = self.snippet("~~~salus\nstruct Sample { ... }\nfn get(x: Sample) -> i32 { x.reading }\n"
                               "fn caller() { let n: i32 = false; }\n~~~\n")
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line, "mode": "normal",
                  "detail": "normal", "expectations": [{"line": 4, "code": "E_TYPE"}]}
        item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual((item["status"], item["fragment_required"]), ("blocked", True), item)
        self.assertEqual(item["expectations"], [{"line": 4, "code": "E_TYPE", "status": "matched"}])
        self.assertEqual(item["unexpected_diagnostics"], [0])
        self.assertEqual([d["code"] for d in item["diagnostics"]], ["E_DOC_FRAGMENT", "E_TYPE"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_control_omissions_keep_original_head_diagnostics_and_void_tail(self):
        prefix = "> /* 한글 */ "
        for body, token in (("for n in 0..3 { ... }", None),
                            ("if true { ... } else { ... }", None),
                            ("for n in false { ... }", "false"),
                            ("while 20 { ... }", "20"),
                            ("if 20 { ... } else { ... }", "20")):
            with self.subTest(body=body):
                raw = prefix + body
                snippet = self.snippet("> ~~~salus\n" + raw + "\n> ~~~\n")
                expected = [] if token is None else [{"line": 2, "code": "E_TYPE"}]
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                          "mode": "normal", "detail": "normal", "expectations": expected}
                item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(item["wrapper"], "async-result-inferred", item)
                self.assertEqual(item["status"], "accepted" if token is None else "expected-errors", item)
                self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in item["diagnostics"]],
                                 [] if token is None else [(2, raw.index(token) + 1, "E_TYPE", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_dicom_private_tag_line_with_contextual_radix_literals(self):
        path = "docs/06-pacs-3d.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 14))
        line = 21
        original = snippet.lines[line - snippet.line]
        prefix = """module witness;
struct Dataset {
    fn get_private(&self, creator: str, group: u16, element: u8) -> Result<(u16, u8)> {
        Ok((group, element))
    }
}
fn main() -> Result<void> {
    let ds = Dataset {};
""".splitlines()
        suffix = ["    io::println(csa.0);", "    io::println(csa.1);", "}", ""]
        source = "\n".join([*prefix, *([""] * (line - len(prefix) - 1)), original, *suffix])
        self.assertEqual(source.splitlines()[line - 1], original)
        entry = self.put("private-tag.sal", source)
        expected = (0, "41\n16\n", "")
        for engine in ("ast", "mir"):
            run = subprocess.run([SALUS, "run", "--engine", engine, entry],
                                 text=True, capture_output=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected, engine)
        binary = self.root / "private-tag"
        build = subprocess.run([SALUS, "build", "-o", binary, entry],
                               text=True, capture_output=True, timeout=30)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
        native = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        self.assertEqual((native.returncode, native.stdout, native.stderr), expected)

        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        raw = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(raw["status"], "blocked", raw)
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in raw["diagnostics"]],
                         [(14, 8, "E_MODULE_UNSUPPORTED")])
        self.assertIn("med.dicom", raw["diagnostics"][0]["message"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_dicom_read_file_with_registered_document_modules(self):
        path = "docs/06-pacs-3d.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 14))
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(snippet, sections)
        changed = snippet._replace(lines=[*snippet.lines, "// changed"])
        with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
            audit.section_for(changed, sections)
        modules = section["doc_modules"]
        parent, child = modules
        self.assertEqual((parent["module"], child["module"], child["public"]), ("med.dicom", "med.dicom.tag", True))
        imports, load = snippet.lines[0], snippet.lines[2]
        prefix = ["module witness;", *([""] * 12), imports, "fn load() -> Result<Dataset> {"]
        source = "\n".join([*prefix, load, "    let checked: Dataset = ds;", "    Ok(checked)", "}",
                            "fn keep_tag(value: Tag) -> Tag { value }", ""])
        self.assertEqual(source.splitlines()[13:16:2], [imports, load])
        entry = self.root / "witness.sal"

        def check(code=source, config=modules):
            return subprocess.run([SALUS, "check", "--library", "--doc-omissions", *self.doc_module_options(config),
                                   "--stdin", entry], input=code, text=True, capture_output=True, timeout=10)

        linked = check()
        self.assertEqual((linked.returncode, linked.stdout, linked.stderr), (0, "", ""))
        typed_load = check(source.replace(load, 'let ds: Tag = Dataset::read_file("synthetic-path")?;'))
        self.assertEqual((typed_load.returncode, typed_load.stdout), (1, ""))
        self.assertIn("[E_TYPE] let ds expects med.dicom::Tag but receives med.dicom::Dataset", typed_load.stderr)
        wrong_path = check(source.replace('"CT.1.2.410.200001.1.dcm"', "false"))
        self.assertEqual((wrong_path.returncode, wrong_path.stdout), (1, ""))
        path_column = load.index('"') + 1
        self.assertIn(f"{entry}:16:{path_column}: [E_TYPE]", wrong_path.stderr)
        self.assertIn("expects str but receives bool", wrong_path.stderr)

        namespace = check(source + "fn patient_name() { let n: Tag = tag::PatientName; let _ = n; }\n")
        self.assertEqual((namespace.returncode, namespace.stdout, namespace.stderr), (0, "", ""))
        missing_tag = check(source + "fn missing_tag() { let n = tag::Missing; }\n")
        self.assertEqual((missing_tag.returncode, missing_tag.stdout), (1, ""))
        self.assertIn("[E_SYNTAX] qualified function path `tag::Missing` requires an argument list", missing_tag.stderr)
        hidden = check(source + "fn use_internal(value: tag::DocNamespace) {}\n")
        self.assertEqual((hidden.returncode, hidden.stdout), (1, ""))
        self.assertIn("[E_MODULE_PRIVATE]", hidden.stderr)
        generic = check(source.replace("value: Tag", "value: Tag<PN>"))
        self.assertEqual((generic.returncode, generic.stdout), (1, ""))
        self.assertIn("[E_TYPE] type `Tag` does not take a type argument", generic.stderr)

        parent_source = (ROOT / parent["source"]).read_text(encoding="utf-8")
        private_read = self.put("private-read.sal", parent_source.replace("export fn read_file", "fn read_file"))
        private_tag = self.put("private-tag-type.sal", parent_source.replace("export struct Tag", "struct Tag"))
        for config, line, message in (
            ([], 14, "[E_MODULE_UNSUPPORTED] selected imports"),
            ([parent], 14, "[E_NAME] module `med.dicom` has no member `tag`"),
            ([parent, dict(child, public=False)], 14, "[E_MODULE_PRIVATE] `tag`"),
            ([dict(parent, source=private_read), child], 16, "[E_MODULE_PRIVATE]"),
            ([dict(parent, source=private_tag), child], 14, "[E_MODULE_PRIVATE]"),
        ):
            with self.subTest(message=message, config=config):
                rejected = check(config=config)
                self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                self.assertIn(f"{entry}:{line}:", rejected.stderr)
                self.assertIn(message, rejected.stderr)

        for module in modules:
            self.put(module["module"].replace(".", "/") + ".sal",
                     (ROOT / module["source"]).read_text(encoding="utf-8"))
        self.put(entry.name, source + "fn main() {}\n")
        binary = self.root / "witness"
        for command in (("check",), ("run",), ("run", "--engine", "mir"), ("build", "-o", binary)):
            with self.subTest(command=command):
                rejected = subprocess.run([SALUS, *command, entry], text=True, capture_output=True, timeout=10)
                self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                self.assertIn(f"{entry}:14:8: [E_MODULE_UNSUPPORTED]", rejected.stderr)
        self.assertFalse(binary.exists())

        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        configured = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual(configured["status"], "accepted", configured)
        self.assertEqual(configured["doc_modules"], modules)
        self.assertEqual(configured["diagnostics"], [])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_for_await_heads_in_separate_contexts(self):
        feed = '''module witness;
struct Feed {
    start: i32;
    async fn next(&self) -> Result<i32>? {
        let now = time::now();
        time::sleep_until(now + 1).await;
        if now == self.start { Some(Ok(7)) } else { None }
    }
}
fn feed() -> Feed { Feed { start: time::now() } }
struct Db {
    fn pending(&self) -> Feed { feed() }
    fn ready_studies(&self) -> Feed { feed() }
}
struct Ctx { db: Db; }
struct audit { fn recoveries() -> Feed { feed() } }
'''
        cases = (
            ("docs/02-syntax.md", 292, "let mllp_stream = feed();", "", None),
            ("docs/05-network-hl7.md", 206, "let labs = feed();", "    let obs = obs?;", "obs"),
            ("examples/radiology_gateway.sal", 180, "let ctx = Ctx { db: Db {} };", "", "job?"),
            ("examples/radiology_gateway.sal", 366, "let ctx = Ctx { db: Db {} };", "", "study?"),
            ("examples/radiology_gateway.sal", 425, "", "", "time::now()"),
        )
        for path, line, setup, follow, output in cases:
            with self.subTest(path=path, line=line):
                all_rows = (ROOT / path).read_text(encoding="utf-8").splitlines()
                head = all_rows[line - 1]
                prefix = feed.splitlines() + ["async fn main() -> Result<void> {", setup]
                body = [] if output is None else [follow, f"    io::println({output});", "}"]
                rows = [*prefix, *([""] * (line - len(prefix) - 1)), head, *body, "}", ""]
                source = "\n".join(rows)
                self.assertEqual(source.splitlines()[line - 1], head)
                flags = ["--doc-omissions"] if output is None else []
                command = [SALUS, "check", "--library", *flags, "--stdin", path]
                checked = subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)
                self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                if output is None:
                    raw = subprocess.run([SALUS, "check", "--library", "--stdin", path], input=source,
                                         text=True, capture_output=True, timeout=10)
                    self.assertEqual((raw.returncode, raw.stdout), (1, ""))
                    self.assertIn(f"{path}:{line}:{head.index('...') + 1}: [E_SYNTAX]", raw.stderr)
                    continue
                if follow:
                    self.assertEqual(all_rows[line], follow)
                entry = self.put(f"for-await-{line}.sal", source)
                expected = (0, "1\n" if line == 425 else "7\n", "")
                for engine in ("ast", "mir"):
                    run = subprocess.run([SALUS, "run", "--engine", engine, entry],
                                         text=True, capture_output=True, timeout=10)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), expected, engine)
                native = self.root / f"for-await-{line}"
                build = subprocess.run([SALUS, "build", "-o", native, entry],
                                       text=True, capture_output=True, timeout=30)
                self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
                run = subprocess.run([native], text=True, capture_output=True, timeout=10)
                self.assertEqual((run.returncode, run.stdout, run.stderr), expected, "native")

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_async_shared_parameters_and_task_borrows_of_section_2_10(self):
        # §2.10의 282–283행과 287–289행을 원래 좌표에 두고, 원문이 선언하지 않은 PacsClient·Study·
        # RisClient·load_reports만 합성한다. 284행의 반복자 연쇄는 Ok(studies)로 바꾼다.
        path = "docs/02-syntax.md"
        rows = (ROOT / path).read_text(encoding="utf-8").splitlines()
        header, call = rows[281], rows[282]
        self.assertTrue(header.startswith("async fn fetch_priors(pacs: &PacsClient, pid: &PatientId)"), header)
        prefix = """module witness;
struct Study { id: i32; }
struct PacsClient {
    async fn find_studies(&self, pid: &PatientId) -> Result<Vec<Study>> { ... }
}
struct RisClient {}
async fn load_reports(ris: &RisClient, pid: &PatientId) { ... }""".splitlines()
        function = [header, call, "    Ok(studies)", "}"]
        caller = "async fn caller(pacs: PacsClient, ris: RisClient, pid: PatientId) -> Result<void> {"

        def check(body, *flags):
            source = "\n".join([*prefix, *([""] * (281 - len(prefix))), *function, caller, *body, "    Ok(())", "}", ""])
            self.assertEqual(source.splitlines()[281:283], [header, call])
            return subprocess.run([SALUS, "check", "--library", "--doc-omissions", *flags, "--stdin", path],
                                  input=source, text=True, capture_output=True, timeout=10)

        awaited = check(["    let priors = fetch_priors(&pacs, &pid).await?;"])
        self.assertEqual((awaited.returncode, awaited.stdout, awaited.stderr), (0, "", ""))
        stored = check(["    let pending = fetch_priors(&pacs, &pid);"])
        self.assertEqual((stored.returncode, stored.stdout), (1, ""))
        self.assertIn(f"{path}:287:19: [E_TYPE]", stored.stderr)
        self.assertIn("does not produce a storable future", stored.stderr)

        # 287–290행의 태스크 전달: 288행은 결과가 void가 아니어서 E_TYPE이 먼저 나고,
        # 289행은 공유 구조체 대여를 자식 태스크로 넘겨 표지대로 E_BORROW다.
        scope = rows[286:290]
        self.assertTrue(scope[1].strip().startswith("s.spawn(fetch_priors(&pacs, &pid));"), scope[1])
        both = check(scope)
        self.assertEqual((both.returncode, both.stdout), (1, ""))
        self.assertIn(f"{path}:288:13: [E_TYPE] a spawned task must return void", both.stderr)
        reports = check([scope[0], "", scope[2], scope[3].replace("?;", ";")])
        self.assertEqual((reports.returncode, reports.stdout, reports.stderr), (0, "", ""))

        # 등록 문맥 없이 검사하면 원래의 미선언 PacsClient로 돌아간다(등록 문맥의 결과는 아래 시험).
        snippet = next(s for s in scan(ROOT)[1] if (s.path, s.line) == (path, 281))
        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "requires",
                  "detail": "requires borrowck-2", "expectations": []}
        item = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(item["status"], "blocked", item)
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in item["diagnostics"]],
                         [(282, header.index("&PacsClient") + 1, "E_TYPE")])
        self.assertIn("PacsClient", item["diagnostics"][0]["message"])

    def registered_block(self, path, line, blank=(), replace=None, declarations=None):
        """sections.json에 등록한 문맥으로 원문 블록을 감사한다.

        blank의 줄을 비우거나 replace({행: (옛 글, 새 글)})로 고친 사본, declarations({원래 선언 파일: 바꿀 글})로
        선언을 바꾼 사본도 같은 등록 문맥으로 감사한다. 등록은 원문 해시로 고정되어 있으므로 원문이 바뀌면 여기서 실패한다.
        """
        snippet = next(s for s in scan(ROOT)[1] if (s.path, s.line) == (path, line))
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        self.assertIsNotNone(section, (path, line))
        marker = markers.check(ROOT, [snippet])[0]["items"][0]
        rows = list(snippet.lines)
        for row in blank:
            rows[row - line] = ""
        for row, (old, new) in (replace or {}).items():
            self.assertIn(old, rows[row - line])
            rows[row - line] = rows[row - line].replace(old, new)
        modules = []
        for module in section["doc_modules"]:
            text = (declarations or {}).get(module["source"])
            if text is not None:
                changed = self.put(Path(module["source"]).name, text)
                module = dict(module, source=str(changed))
            modules.append(module)
        return audit.check_snippet(ROOT, SALUS, snippet._replace(lines=rows), marker, self.grammar, [], {},
                                   dict(section, doc_modules=modules))

    @staticmethod
    def observed(item):
        return [(d["line"], d["column"], d["code"], d["origin"]) for d in item["diagnostics"]]

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_2_9_registered_inputs_pass_values_and_check_each_pipe_stage(self):
        path, source = "docs/02-syntax.md", "tests/doc/prelude/med/doc_pipeline.sal"
        stream_source = "tests/doc/prelude/med/stream.sal"
        declarations = (ROOT / source).read_text(encoding="utf-8")
        stream_decls = (ROOT / stream_source).read_text(encoding="utf-8")

        def changed(old, new):
            self.assertIn(old, declarations)
            return {source: declarations.replace(old, new)}

        def changed_stream(old, new):
            self.assertIn(old, stream_decls)
            return {stream_source: stream_decls.replace(old, new)}

        # 전체 원문: values, 인라인 클로저, 동기 파이프라인과 스트림 파이프라인 전 단계가 등록 선언으로 통과한다.
        full = self.registered_block(path, 245)
        self.assertEqual((full["status"], self.observed(full)), ("accepted", []), full)

        # 245행만 비운 사본: 246행, 249–252행, 255–258행이 모두 등록 선언으로 통과한다.
        rest = self.registered_block(path, 245, blank=(245,))
        self.assertEqual(self.observed(rest), [], rest)

        # 앞 단계의 반환이 다음 단계의 인자로 대조된다(원문 단계에 다른 위치 인자가 없어 위치까지는 구별하지 않는다). 진단은 값을 낸 앞 단계의 호출 위치에 난다.
        for label, declaration, expected in (
                ("정렬 단계가 다른 타입을 반환", changed("-> Series {", "-> SpacingCheck {"), (250, 8, "E_TYPE")),
                ("간격 단계가 다른 타입을 반환", changed("-> SpacingCheck {", "-> Series {"), (251, 8, "E_TYPE")),
                ("이름 있는 인자의 단위", changed("tolerance: f64[mm]", "tolerance: f64[s]"), (251, 33, "E_UNIT")),
                ("스트림 필터 반환 타입 불일치", changed_stream("filter(s: Stream, pred: fn(&Hl7Msg) -> bool) -> Stream",
                                                          "filter(s: Stream, pred: fn(&Hl7Msg) -> bool) -> ParsedStream"), (256, 8, "E_TYPE")),
                ("스트림 스테이지 반환 타입 불일치", changed_stream("-> ParsedStream { ... }\nexport fn sink",
                                                             "-> Stream { ... }\nexport fn sink"), (257, 8, "E_TYPE")),
                ("스트림 워커 인자 타입 불일치", changed_stream("workers: i32", "workers: str"), (257, 8, "E_TYPE"))):
            with self.subTest(label):
                item = self.registered_block(path, 245, blank=(245,), declarations=declaration)
                self.assertEqual((item["diagnostics"][0]["line"], item["diagnostics"][0]["code"], item["diagnostics"][0]["origin"]),
                                 (expected[0], expected[2], "source"), item)

        # 246행 주석의 FnMut 주장: 배타 수신자 push를 캡처하면 let으로 받는 사본이 거부된다.
        # push를 공유 수신자로 선언하면 같은 사본이 통과하므로 이 대조는 선언의 &mut self에 기댄다.
        let_bound = {246: ("var sender", "let sender")}
        rejected = self.registered_block(path, 245, blank=(245,), replace=let_bound)
        self.assertEqual(self.observed(rejected)[0], (246, 1, "E_TYPE", "source"), rejected)
        self.assertIn("a FnMut closure must be bound with var", rejected["diagnostics"][0]["message"])
        shared = self.registered_block(path, 245, blank=(245,), replace=let_bound,
                                       declarations=changed("push(&mut self", "push(&self"))
        self.assertEqual(self.observed(shared), [], shared)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_2_6_registered_alarm_and_order_block_typechecks_exhaustiveness_and_let_else(self):
        path, source = "docs/02-syntax.md", "tests/doc/prelude/med/doc_alarm.sal"
        declarations = (ROOT / source).read_text(encoding="utf-8")

        full = self.registered_block(path, 176)
        self.assertEqual((full["status"], self.observed(full)), ("accepted", []), full)

        missing_arm = self.registered_block(path, 176, blank=(187,))
        self.assertEqual(self.observed(missing_arm), [(184, 5, "E_MATCH", "source")], missing_arm)

        bad_percent = self.registered_block(
            path, 176, declarations={source: declarations.replace("get(&self) -> i32", "get(&self) -> str")}
        )
        self.assertEqual((bad_percent["diagnostics"][0]["line"], bad_percent["diagnostics"][0]["code"],
                          bad_percent["diagnostics"][0]["origin"]), (188, "E_TYPE", "source"), bad_percent)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_5_1_registered_plaintext_exemption_block_checks_allow_attribute(self):
        path, source = "docs/05-network-hl7.md", "tests/doc/prelude/std/doc_plaintext_listener.sal"
        declarations = (ROOT / source).read_text(encoding="utf-8")

        full = self.registered_block(path, 55)
        self.assertEqual((full["status"], self.observed(full)), ("accepted", []), full)

        bad_addr = self.registered_block(
            path, 55, declarations={source: declarations.replace("bind_plaintext(addr: str)", "bind_plaintext(addr: i32)")}
        )
        self.assertEqual((bad_addr["diagnostics"][0]["line"], bad_addr["diagnostics"][0]["code"],
                          bad_addr["diagnostics"][0]["origin"]), (57, "E_TYPE", "source"), bad_addr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_2_10_registered_context_reaches_the_spawn_markers(self):
        path, source = "docs/02-syntax.md", "tests/doc/prelude/med/doc_priors.sal"
        declarations = (ROOT / source).read_text(encoding="utf-8")

        def changed(old, new):
            self.assertIn(old, declarations)
            return {source: declarations.replace(old, new)}

        def markers_of(item):
            return {marker["line"]: marker["status"] for marker in item["expectations"]}

        # 전체 원문: 282–283행은 통과하고 284행 반복자 연쇄에서 지역 함수가, 288행 값 반환 spawn에서 스코프 본문이 멈춘다.
        # 288–289행의 바깥 공유 대여(&pacs, &ris, &pid)는 CL-15 2차 대여 검사기에서 허용된다.
        full = self.registered_block(path, 281)
        self.assertEqual((full["status"], self.observed(full), markers_of(full)),
                         ("blocked", [(284, 16, "E_NAME", "source"), (288, 13, "E_TYPE", "source")],
                          {}), full)
        self.assertIn("a spawned task must return void, but `fetch_priors` returns", full["diagnostics"][1]["message"])
        # 283행은 등록 선언과 대조된다(인자 타입을 바꾸면 같은 행에서 거부된다).
        pid = self.registered_block(path, 281, declarations=changed("find_studies(&self, pid: &PatientId)",
                                                                    "find_studies(&self, pid: &RisClient)"))
        self.assertEqual(self.observed(pid)[0][:2], (283, 37), pid)

        # 288행은 반환을 지운 사본에서 &pacs·&pid 바깥 공유 대여를 통과한다(CL-15).
        void_fetch = self.registered_block(
            path, 281, replace={282: (" -> Result<Vec<Study>>", ""), 290: ("?;", ";")}, blank=(283, 284, 289)
        )
        self.assertEqual(self.observed(void_fetch), [], void_fetch)

        # 289행의 결과는 원문에 없는 load_reports의 선언에 달려 있다(288행을 비운 사본).
        valued = self.registered_block(path, 281, blank=(288,))
        self.assertEqual(self.observed(valued)[1], (289, 13, "E_TYPE", "source"), valued)
        unit = self.registered_block(
            path, 281,
            replace={284: ("studies.into_iter().filter(|s| s.modality == Modality::CT).collect()", "studies"),
                     290: ("?;", ";")},
            blank=(288,),
            declarations=changed(
                "pid: &PatientId) -> Result<Vec<Report>> { ... }", "pid: &PatientId) { ... }"))
        self.assertEqual(self.observed(unit), [], unit)

        # 스코프를 비운 사본에서 292행 for await가 등록한 생산자로 통과한다. next가 Option을 돌려주지 않으면 거부된다.
        scope = (287, 288, 289, 290)
        loop = self.registered_block(path, 281, blank=scope)
        self.assertEqual(self.observed(loop), [(284, 16, "E_NAME", "source")], loop)
        bare = self.registered_block(path, 281, blank=scope, declarations=changed("-> Option<Message>", "-> Message"))
        self.assertEqual(self.observed(bare)[1][:3], (292, 18, "E_TYPE"), bare)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_7_3_registered_error_type_reaches_result_operations(self):
        path, source = "docs/07-regulatory.md", "tests/doc/prelude/med/doc_rate.sal"
        declarations = (ROOT / source).read_text(encoding="utf-8")

        # 전체 원문: 117행 사후조건(Result.map_or)과 132–133행 Result 동등 비교를 모두 통과한다.
        full = self.registered_block(path, 114)
        self.assertEqual((full["status"], self.observed(full), full["doc_imports"]),
                         ("accepted", [], {"med.doc_rate": ["RateError", "MAX_RATE"]}), full)
        for label, old, new, expected in (
                ("상한의 단위", "MAX_RATE: f64[mL/h]", "MAX_RATE: f64[mg]", (117, 56, "E_UNIT")),
                ("상한 초과 변형", "AboveLimit }", "Above }", (124, 20, "E_NAME"))):
            with self.subTest(label):
                self.assertIn(old, declarations)
                item = self.registered_block(path, 114, declarations={source: declarations.replace(old, new)})
                self.assertEqual(self.observed(item)[0], (*expected, "source"), item)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_7_3_rejects_instead_of_clamping_in_all_engines(self):
        # 원문 114–127행(117행 post(out: out.map_or(...)) 사후조건 포함)을 바이트와 행 그대로 두고 실행한다. 상한 999.9 mL/h는 합성 값이다.
        lines = (ROOT / "docs/07-regulatory.md").read_text(encoding="utf-8").splitlines()
        original = {row: lines[row - 1] for row in range(114, 128)}
        self.assertTrue(original[116].startswith("export fn check_rate(r: f64[mL/h])"), original[116])
        context = """module proof;
enum RateError { Invalid, AboveLimit }
const MAX_RATE: f64[mL/h] = 999.9[mL/h];
fn show(r: f64[mL/h], result: Result<f64[mL/h], RateError>) {
    match result {
        Ok(v) => io::println(if v == r { "Ok(same)" } else { f"Ok({v})" }),
        Err(RateError::Invalid) => io::println("Invalid"),
        Err(RateError::AboveLimit) => io::println("AboveLimit"),
    }
}""".splitlines()
        rows = [*context, *([""] * (113 - len(context)))]
        rows += [original.get(row, "") for row in range(114, 128)]
        # 입력마다 놓칠 결함은 기록의 입력 표에 있다. 상한 바로 위 두 값(1000, 999.9의 다음 binary64 값)이 없으면
        # 상한 근처만 잘라 통과시키거나 상한을 느슨하게 둔 구현을 놓친다. 9999는 먼 값까지 자르는 구현만 잡는다.
        cases = (("5.0[mL/h]", "Ok(same)"), ("MAX_RATE", "Ok(same)"), ("999.9000000000001[mL/h]", "AboveLimit"),
                 ("1000.0[mL/h]", "AboveLimit"), ("9999.0[mL/h]", "AboveLimit"),
                 ("f64::NAN as f64[mL/h]", "Invalid"), ("f64::INFINITY as f64[mL/h]", "Invalid"),
                 ("-f64::INFINITY as f64[mL/h]", "Invalid"), ("-1.0[mL/h]", "Invalid"),
                 ("-1.0e-9[mL/h]", "Invalid"),  # 0 바로 아래. 하한을 느슨하게 둔 구현(r < -0.5 등)은 -1.0으로 잡지 못한다
                 ("0.0[mL/h]", "Ok(same)"), ("-0.0[mL/h]", "Ok(same)"))
        rows += ["fn main() {", *(f"    show({value}, check_rate({value}));" for value, _ in cases), "}"]
        entry = self.put("rate.sal", "\n".join(rows) + "\n")
        for row, text in original.items():
            self.assertEqual(rows[row - 1], text)
        expected = (0, "".join(f"{outcome}\n" for _, outcome in cases), "")
        for engine in ("ast", "mir"):
            ran = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True, capture_output=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), expected, engine)
        binary = self.root / "rate"
        built = subprocess.run([SALUS, "build", "-o", binary, entry], text=True, capture_output=True, timeout=30)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        ran = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_document_imports_in_a_module_block_add_only_wrapper_imports(self):
        # 선언만 있는 모듈 블록에도 doc_imports의 일반·선택 import를 모듈 머리 뒤에 붙인다(§7.3).
        self.put("tiny.sal", "module med.tiny; export struct Witness;\n")
        modules = [{"module": "med.tiny", "source": "tiny.sal"}]
        section = {"path": "README.md", "line": 1, "doc_modules": modules, "doc_imports": {"med.tiny": ["Witness"]}}

        def check(text, context):
            snippet = self.snippet("```salus\n" + text + "\n```\n")
            marker = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                      "detail": "normal", "expectations": []}
            return audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {}, context)

        block = "fn use_witness(value: &Witness) {}"
        linked = check(block, section)
        self.assertEqual((linked["status"], linked["wrapper"], linked["doc_imports"]),
                         ("accepted", "module", {"med.tiny": ["Witness"]}), linked)
        unlinked = check(block, {key: value for key, value in section.items() if key != "doc_imports"})
        self.assertEqual([(d["line"], d["origin"]) for d in unlinked["diagnostics"]], [(2, "source")])
        # 합성한 선택 import의 진단은 원문이 아니라 래퍼에 속한다.
        for label, context in (("없는 선언 파일", dict(section, doc_modules=[{"module": "med.tiny", "source": "missing.sal"}])),
                               ("없는 멤버", dict(section, doc_imports={"med.tiny": ["Missing"]}))):
            with self.subTest(label):
                failed = check(block, context)
                self.assertEqual([d["origin"] for d in failed["diagnostics"]], ["wrapper"], failed)
        for text, context, message in (
                ("import med.tiny;\n" + block, section, "repeat an original import"),
                (block, dict(section, parameters="value: i32"), "needs a statement body"),
                # 함께 받으면 module_imports에 없는 모듈의 선택 import가 조용히 버려진다.
                (block, dict(section, module_imports=["med.tiny"]), "cannot be combined with doc_imports")):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, message):
                check(text, context)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_string_borrow_diagnostic_and_mixed_block_are_distinct(self):
        path = ROOT / "docs/03-safety.md"
        lines = path.read_text(encoding="utf-8").splitlines()
        original_function = "\n".join(lines[39:43]) + "\n"
        for prefix, suffix in (("\n", ""), ("fn enclosing() {\n", "}\n")):
            with self.subTest(prefix=prefix):
                source = "module borrow_example;\n" + "\n" * 37 + prefix + original_function + suffix
                result = subprocess.run([SALUS, "check", "--library", "--stdin", path], input=source,
                                        text=True, capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn(f"{path}:42:5: [E_LIFETIME] borrow of `s`", result.stderr)
        snippet = next(s for s in scan(ROOT)[1] if s.path == "docs/03-safety.md" and s.line == 34)
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                  "mode": "normal", "detail": "normal", "expectations": [
                      {"line": 37, "code": "E_MOVE"}, {"line": 42, "code": "E_LIFETIME"},
                      {"line": 48, "code": "E_BORROW"}]}
        item = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(item["status"], "blocked", item)
        self.assertEqual(item["expectations"], [dict(expected, status="missing") for expected in marker["expectations"]])
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in item["diagnostics"]], [(35, 11, "E_NAME")])
        self.assertIn("Volume::load", item["diagnostics"][0]["message"])

        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        configured = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual(configured["status"], "expected-errors", configured)
        self.assertEqual([e["status"] for e in configured["expectations"]], ["matched", "matched", "matched"])
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in configured["diagnostics"]],
                         [(37, 1, "E_MOVE", "source"), (42, 5, "E_LIFETIME", "source"),
                          (48, 16, "E_BORROW", "source")])
        self.assertIn("use of moved value 'vol'", configured["diagnostics"][0]["message"])

        dim = 37 - snippet.line
        without_dims = snippet._replace(lines=snippet.lines[:dim] + [""] + snippet.lines[dim + 1:])
        without_dims_item = audit.check_snippet(ROOT, SALUS, without_dims, dict(marker, expectations=[]),
                                               self.grammar, [], {}, section)
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in without_dims_item["diagnostics"]],
                         [(42, 5, "E_LIFETIME", "source"), (48, 16, "E_BORROW", "source")])
        before_iteration = {37, 40, 41, 42, 43}
        iteration = snippet._replace(lines=["" if n in before_iteration else text
                                            for n, text in enumerate(snippet.lines, snippet.line)])
        iteration_item = audit.check_snippet(ROOT, SALUS, iteration, dict(marker, expectations=[]),
                                             self.grammar, [], {}, section)
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in iteration_item["diagnostics"]],
                         [(48, 16, "E_BORROW", "source")])
        self.assertIn("cannot change a Vec while it is borrowed for iteration", iteration_item["diagnostics"][0]["message"])

        retain = iteration._replace(lines=["" if n == 48 else text
                                          for n, text in enumerate(iteration.lines, iteration.line)])
        retain_item = audit.check_snippet(ROOT, SALUS, retain, dict(marker, expectations=[]),
                                          self.grammar, [], {}, section)
        self.assertEqual((retain_item["status"], retain_item["check_exit"], retain_item["diagnostics"]),
                         ("accepted", 0, []), retain_item)

        immutable = dict(section, parameters="series: Series", body_prelude="")
        immutable_item = audit.check_snippet(ROOT, SALUS, retain, dict(marker, expectations=[]),
                                             self.grammar, [], {}, immutable)
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"])
                          for d in immutable_item["diagnostics"]], [(51, 8, "E_TYPE", "source")])
        self.assertIn("requires a named var", immutable_item["diagnostics"][0]["message"])

        source = "module closure_example;\nfn main() {\n" + lines[50] + "\n}\n"
        parsed = subprocess.run([SALUS, "fmt", "--stdin"], input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((parsed.returncode, parsed.stderr), (0, ""))
        self.assertIn("retain(|i| !i.is_duplicate());", parsed.stdout)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_receiver_declarations_keep_their_context_boundaries(self):
        snippets = {(item.path, item.line): item for item in scan(ROOT)[1]}
        association = snippets["docs/02-syntax.md", 138]
        pump = snippets["docs/03-safety.md", 82]

        def diagnostics(snippet):
            marker = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind,
                      "mode": "normal", "detail": "normal", "expectations": []}
            result = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
            self.assertEqual(result["status"], "blocked", result)
            self.assertEqual(len(result["diagnostics"]), 1, result)
            report = result["diagnostics"][0]
            return (report["line"], report["column"], report["code"], report["origin"]), report["message"]

        location, diagnostic = diagnostics(association)
        self.assertEqual(location, (139, 11, "E_TYPE", "source"))
        self.assertIn("unsupported type `TlsStream`", diagnostic)
        location, diagnostic = diagnostics(pump)
        self.assertEqual(location, (82, 13, "E_SYNTAX", "source"))
        self.assertIn("expected a parameter name", diagnostic)

        def check_method(path, line, owner, rows, declarations=()):
            source = "\n".join(["module receiver;", *declarations, *([""] * (line - 3 - len(declarations))),
                                owner, *rows, "}", ""])
            return subprocess.run([SALUS, "check", "--library", "--doc-omissions", "--stdin", path],
                                  input=source, text=True, capture_output=True, timeout=10)

        echo = check_method(association.path, 146, "struct Association {", [association.lines[146 - association.line]])
        self.assertEqual((echo.returncode, echo.stdout, echo.stderr), (0, "", ""))
        close = check_method(association.path, 148, "struct Association {", [association.lines[148 - association.line]])
        self.assertEqual((close.returncode, close.stdout, close.stderr), (0, "", ""))
        rate = check_method(pump.path, 82, "struct Pump { rate: f64[mL/h];", pump.lines)
        self.assertEqual((rate.returncode, rate.stdout), (1, ""))
        self.assertIn(f"{pump.path}:82:41: [E_TYPE]", rate.stderr)
        self.assertIn("unsupported type `PumpError`", rate.stderr)
        declarations = ["enum PumpError { Unavailable }"]
        context = check_method(pump.path, 82, "struct Pump { rate: f64[mL/h];", pump.lines, declarations)
        self.assertEqual((context.returncode, context.stdout), (1, ""))
        self.assertIn(f"{pump.path}:84:23: [E_NAME] unknown name `MAX_RATE`", context.stderr)
        signature = check_method(pump.path, 82, "struct Pump { rate: f64[mL/h];",
                                 [pump.lines[0] + " { ... }"], declarations)
        self.assertEqual((signature.returncode, signature.stdout, signature.stderr), (0, "", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_move_closure_expression_runs_with_owned_queue(self):
        path = "docs/02-syntax.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 245))
        original = snippet.lines[246 - snippet.line]
        context = """module witness;
struct Message { number: i32; }
struct Queue {
    sum: i32;
    fn push(&mut self, msg: Message) -> i32 { self.sum += msg.number; self.sum }
}
fn main() {
    let queue = Queue { sum: 0 };
"""
        padded = context + "\n" * (245 - len(context.splitlines()))
        source = self.put("sender.sal", padded + original + """
    io::println(sender(Message { number: 3 }));
    io::println(sender(Message { number: 5 }));
}
""")
        self.assertEqual(source.read_text().splitlines()[245], original)
        binary = self.root / "sender"
        built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        for command in ([SALUS, "run", "--engine", "ast", source],
                        [SALUS, "run", "--engine", "mir", source], [binary]):
            ran = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, "3\n8\n", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_pipe_chain_runs_with_concrete_inputs_and_keeps_stream_unresolved(self):
        path = "docs/02-syntax.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 245))
        lines = snippet.lines
        chain = "\n".join(lines[249 - snippet.line:253 - snippet.line])
        stream = "\n".join(lines[255 - snippet.line:259 - snippet.line])
        self.assertEqual(sha256(chain.encode()).hexdigest(),
                         "46760e4b43fc0806e4d8f092f46f9bbb579f0e9715f7602fc838f830f081db03")
        self.assertEqual(sha256(stream.encode()).hexdigest(),
                         "9ea804b0feab20cf729bd04e4ace9c80aec7259a5832bc88ebb4d5d7b11b1cb9")
        context = """module witness;
fn sort_by_position(p: [f64[mm]; 2]) -> [f64[mm]; 2] {
    if p[0] > p[1] { [p[1], p[0]] } else { p }
}
fn check_spacing(p: [f64[mm]; 2], tolerance: f64[mm] = 10[mm]) -> [f64[mm]; 2] {
    assert(p[1] - p[0] > tolerance);
    p
}
fn summarize(p: [f64[mm]; 2]) -> str { f"{p[0]} to {p[1]}" }
fn main() {
    let instances = [5[mm], 2[mm]];
"""
        prefix = context + "\n" * (248 - len(context.splitlines()))
        source = self.put("pipe.sal", prefix + chain + "\nio::println(report);\n}\n")
        self.assertEqual("\n".join(source.read_text().splitlines()[248:252]), chain)
        binary = self.root / "pipe"
        built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        for command in ([SALUS, "run", "--engine", "ast", source],
                        [SALUS, "run", "--engine", "mir", source], [binary]):
            ran = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, "2 mm to 5 mm\n", ""))

        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        # 등록 문맥 없이 검사하면 원래의 미선언 values로 돌아간다(등록 문맥의 결과는 별도 시험).
        full = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(full["status"], "blocked", full)
        [diagnostic] = full["diagnostics"]
        self.assertEqual((diagnostic["line"], diagnostic["column"], diagnostic["code"], diagnostic["origin"]),
                         (245, 15, "E_NAME", "source"))
        self.assertIn("unknown name `values`", diagnostic["message"])
        stream_source = "module witness;\nfn main() {\n" + "\n" * 252 + stream + "\n}\n"
        self.assertEqual("\n".join(stream_source.splitlines()[254:258]), stream)
        rejected = subprocess.run([SALUS, "check", "--library", "--stdin", path],
                                  input=stream_source, capture_output=True, text=True, timeout=10)
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn(f"{path}:258:8: [E_NAME] unknown function `stream::sink`", rejected.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_piped_task_scope_block_omissions_match_direct_documentation_calls(self):
        for body in (
            "task::scope(async |s| { ... }).await;",
            "(async |s| { ... } |> task::scope()).await;",
            "let ok = task::timeout_at(4, async |s| { ... }).await;",
            "let ok = (4 |> task::timeout_at(async |s| { ... })).await;",
        ):
            with self.subTest(body=body):
                source = "module witness; async fn probe() { " + body + " }"
                command = [SALUS, "check", "--library"]
                doc = subprocess.run([*command, "--doc-omissions", "--stdin", "doc.sal"],
                                     input=source, capture_output=True, text=True, timeout=10)
                self.assertEqual((doc.returncode, doc.stdout, doc.stderr), (0, "", ""), doc)
                ordinary = subprocess.run([*command, "--stdin", "doc.sal"],
                                          input=source, capture_output=True, text=True, timeout=10)
                self.assertEqual((ordinary.returncode, ordinary.stdout), (1, ""))
                self.assertIn("[E_SYNTAX]", ordinary.stderr)
        ordinary_closure = subprocess.run([SALUS, "check", "--library", "--doc-omissions", "--stdin", "doc.sal"],
            input="module witness; async fn probe() { let f = async |s| { ... }; }",
            capture_output=True, text=True, timeout=10)
        self.assertEqual((ordinary_closure.returncode, ordinary_closure.stdout), (1, ""))
        self.assertIn("[E_SYNTAX] an omitted closure body is only allowed as a task scope body", ordinary_closure.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_association_checks_with_registered_declarations(self):
        path = "docs/02-syntax.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 138))
        raw = "\n".join(snippet.lines)
        digest = "3b14e931bf2b4d4386e044a21674fd83dc89a269e480a2ca80834cd4c244fbb3"
        self.assertEqual(sha256(raw.encode()).hexdigest(), digest)
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        declaration = section["extend_structure"]
        layout = snippet_layout(self.grammar, snippet)
        pieces = audit.extend_structure_pieces(self.grammar, layout, declaration)
        self.assertEqual("".join(text for text, offset in pieces if offset >= 0).encode(), raw.encode())
        line, column = 1, 1
        for text, offset in pieces:
            for i, char in enumerate(text):
                self.assertEqual(audit.mapped_position(snippet, pieces, line, column),
                                 audit.coordinates(snippet, offset + i) if offset >= 0 else None)
                line, column = (line + 1, 1) if char == "\n" else (line, column + 1)
        self.assertEqual(audit.mapped_position(snippet, pieces, line, column), (151, 2))
        with self.assertRaisesRegex(ValueError, "fixture source has changed"):
            audit.section_for(snippet._replace(lines=[snippet.lines[0] + " ", *snippet.lines[1:]]),
                              {(path, snippet.line): section})

        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        accepted = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual((accepted["status"], accepted["snippet_sha256"], accepted["diagnostics"]),
                         ("accepted", digest, []), accepted)
        self.assertNotEqual(accepted["source_sha256"], digest)

        def verify_diagnostic(diagnostic, line, column, code, origin, message):
            self.assertEqual((diagnostic["line"], diagnostic["column"], diagnostic["code"], diagnostic["origin"]),
                             (line, column, code, origin))
            self.assertIn(message, diagnostic["message"])

        no_context = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        [absent] = no_context["diagnostics"]
        verify_diagnostic(absent, 139, 11, "E_TYPE", "source", "unsupported type `TlsStream`")
        no_method = dict(section, extend_structure=dict(declaration, shared_void_methods=[]))
        [absent] = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, no_method)["diagnostics"]
        verify_diagnostic(absent, 150, 27, "E_NAME", "source", ".abort_quietly")

        [module] = section["doc_modules"]
        command = ("check", "--library", "--doc-omissions", "--doc-module",
                   f'{module["module"]}={module["source"]}', "--stdin", path)
        for old, replacement, expected in (
            ("abort_quietly(&self)", "abort_quietly(&mut self)",
             (150, 22, "E_BORROW", "source", "mutable method receiver")),
            ("-> void", "-> MissingAbortResult", (17, 32, "E_TYPE", "wrapper", "MissingAbortResult")),
        ):
            with self.subTest(replacement=replacement):
                altered = [(text.replace(old, replacement) if offset < 0 else text, offset)
                           for text, offset in pieces]
                result = audit.run(SALUS, ROOT, command, "".join(text for text, _ in altered).encode())
                self.assertEqual((result.returncode, result.stdout), (1, b""))
                diagnostics, other = audit.read_diagnostics(ROOT, snippet, altered, result.stderr.decode())
                self.assertEqual(other, [])
                [diagnostic] = diagnostics
                verify_diagnostic(diagnostic, *expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_pump_contracts_with_registered_receiver(self):
        path = "docs/03-safety.md"
        pump = next(snippet for snippet in scan(ROOT)[1] if (snippet.path, snippet.line) == (path, 82))
        raw = "\n".join(pump.lines)
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(pump, sections)
        fixture = section["doc_modules"][0]
        receiver = section["receiver"]
        layout = snippet_layout(self.grammar, pump)
        pieces = audit.compiler_pieces(layout, receiver=receiver)
        self.assertEqual([piece for piece in pieces if piece[1] >= 0], [(raw, 0)])

        def check(context, snippet=pump):
            marker = {"path": path, "line": 82, "kind": "block", "mode": "normal",
                      "detail": "normal", "expectations": []}
            return audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, context)

        observed = check(section)
        self.assertEqual((observed["status"], observed["diagnostics"], observed["wrapper"]),
                         ("accepted", [], "struct-methods"))
        self.assertEqual(observed["snippet_sha256"], sha256(raw.encode()).hexdigest())
        self.assertNotEqual(observed["snippet_sha256"], observed["source_sha256"])

        def first(context, snippet=pump):
            result = check(context, snippet)
            self.assertEqual(result["status"], "blocked", result)
            return tuple(result["diagnostics"][0][key] for key in ("line", "column", "code", "origin"))

        wrong_rate = dict(section, receiver=dict(receiver, fields={"rate": "f64[kg]"}))
        self.assertEqual(first(wrong_rate), (84, 20, "E_UNIT", "source"))
        invalid_field = dict(section, receiver=dict(receiver, fields={"rate": "Missing"}))
        self.assertEqual(first(invalid_field), (4, 11, "E_TYPE", "wrapper"))

        module = (ROOT / fixture["source"]).read_text(encoding="utf-8")
        broken = self.put("pump.sal", module.replace("f64[mL/h]", "Missing"))
        self.assertEqual(first(dict(section, doc_modules=[dict(fixture, source=str(broken))])),
                         (4, 24, "E_TYPE", "linked"))

        wrong_parameter = pump._replace(lines=[pump.lines[0].replace("f64[mL/h]", "f64[kg]"), *pump.lines[1:]])
        with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
            audit.section_for(wrong_parameter, sections)
        # 차원 대조에서는 변경된 사본만 직접 검사기에 넘긴다.
        self.assertEqual(first(section, wrong_parameter), (83, 11, "E_UNIT", "source"))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_tls_listener_checks_its_builder_options_and_units(self):
        path = "docs/05-network-hl7.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 37))
        marker = {"path": path, "line": 37, "kind": "block", "mode": "normal",
                  "detail": "normal", "expectations": []}
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        modules = section["doc_modules"]
        layout = snippet_layout(self.grammar, snippet)
        self.assertEqual(layout.hoisted_imports, 1)
        self.assertIn(("import std.net.{tls, TcpListener};", 0), layout.pieces)

        def check(context):
            return audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, context)

        def reject(report, location, message):
            self.assertEqual((report["status"], len(report["diagnostics"])), ("blocked", 1), report)
            diagnostic = report["diagnostics"][0]
            self.assertEqual(tuple(diagnostic[key] for key in ("line", "column", "code", "origin")),
                             location, report)
            self.assertIn(message, diagnostic["message"])

        exact = check(section)
        self.assertEqual((exact["status"], exact["diagnostics"]), ("accepted", []))
        unregistered = check(None)
        self.assertEqual(exact["source_sha256"], unregistered["source_sha256"])
        reject(unregistered, (37, 8, "E_MODULE_UNSUPPORTED", "source"), "no member list for `std.net`")
        private_child = dict(section, doc_modules=[modules[0], dict(modules[1], public=False)])
        reject(check(private_child), (37, 17, "E_MODULE_PRIVATE", "source"), "`tls` is private")
        reject(check(dict(section, doc_modules=modules[:1])), (2, 8, "E_MODULE_UNSUPPORTED", "linked"),
               "no member list for `std.net.tls`")

        for module, original, changed, location, message in (
            (0, "tls: ServerConfig", "tls: TcpListener", (45, 55, "E_TYPE", "source"), "receives std.net.tls::ServerConfig"),
            (0, "time: f64[s]", "time: f64[kg]", (46, 19, "E_UNIT", "source"), "different quantities"),
            (0, "limit: i32", "limit: bool", (47, 22, "E_TYPE", "source"), "expects bool"),
            (0, "-> Result<TcpListener>", "-> TcpListener", (45, 59, "E_TYPE", "source"), "`?` expects a Result"),
            (1, "Required(ca: str)", "Required(ca: i32)", (42, 48, "E_TYPE", "source"), "`ca`) of"),
            (1, "-> Result<Builder>", "-> Builder", (40, 33, "E_TYPE", "source"), "`?` expects a Result"),
            (1, "-> Result<ServerConfig>", "-> ServerConfig", (43, 13, "E_TYPE", "source"), "`?` expects a Result"),
        ):
            with self.subTest(changed=changed):
                config = [dict(item) for item in modules]
                source = (ROOT / config[module]["source"]).read_text(encoding="utf-8")
                config[module]["source"] = str(self.put("net.sal", source.replace(original, changed, 1)))
                reject(check(dict(section, doc_modules=config)), location, message)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_document_tcp_listener_selection_preserves_the_builtin_live_handle(self):
        section = audit.documented_sections(ROOT)["docs/05-network-hl7.md", 37]
        modules = section["doc_modules"]

        def check(lines, config=modules, document=True):
            args = [SALUS, "check", "--library", *(["--doc-omissions"] if document else []),
                    *self.doc_module_options(config), "--stdin", self.root / "entry.sal"]
            return subprocess.run(args, input="module proof;\n" + lines + "\nfn witness() {}\n", text=True,
                                  capture_output=True, timeout=10)

        for imported, body in (
            ("import std.net;", "fn native(item: TcpListener) -> i32 { tcp::port(item) }"),
            ("import std.net;", "fn shared(item: &net::TcpListener) {}"),
            ("import std.net; import std.net.{TcpListener};", "fn same(item: TcpListener) -> net::TcpListener { item }"),
            ("import std.net; import std.net.TcpListener;", "fn same(item: net::TcpListener) -> TcpListener { item }"),
            ("import std.net; import std.net.{TcpListener as Secure};", "fn same(item: net::TcpListener) -> Secure { item }"),
            ("import std.net.{TcpListener};", "fn native(item: &mut TcpListener) -> i32 { tcp::port(item) }"),
        ):
            with self.subTest(imported=imported, body=body):
                result = check(imported + "\n" + body)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""), result)

        for declaration, message in (
            ("fn cross(doc: net::TcpListener) { let native: TcpListener = doc; }",
             "expects TcpListener but receives std.net::TcpListener"),
            ("fn cross(native: TcpListener) { let doc: net::TcpListener = native; }",
             "expects std.net::TcpListener but receives TcpListener"),
        ):
            result = check("import std.net;\n" + declaration)
            self.assertEqual((result.returncode, result.stdout), (1, ""), result)
            self.assertIn("[E_TYPE]", result.stderr)
            self.assertIn(message, result.stderr)

        callback = self.put("callback.sal", "module std.net; struct TcpListener; export fn TcpListener() {}\n")
        nominal = self.put("nominal.sal", "module std.net; export struct TcpListener { export flag: i32; "
                           "export fn mark(&mut self, flag: i32) { self.flag = flag; } }\n")
        impostor = self.put("impostor.sal", "module med.fake; export struct TcpListener;\n")
        config = [dict(modules[0], source=str(nominal))]
        result = check("import std.net.{TcpListener}; fn adjust() { var item = TcpListener { flag: 0 }; item.mark(1); }",
                       config)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""), result)
        for lines, config, document, message in (
            ("import std.net.*;", modules, True, "selected import `TcpListener` conflicts with a built-in name"),
            ("import std.net.{TcpListener};", [dict(modules[0], source=str(callback))], True,
             "selected import `TcpListener` conflicts with a built-in name"),
            ("import med.fake;", [{"module": "med.fake", "source": str(impostor)}], True,
             "type `TcpListener` conflicts with a built-in type"),
            ("struct TcpListener;", modules, True, "type `TcpListener` conflicts with a built-in type"),
            ("import std.net.{TcpListener};", config, False, "selected import `TcpListener` conflicts with a built-in name"),
        ):
            with self.subTest(lines=lines, config=config, document=document):
                result = check(lines, config, document)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn(message, result.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_deidentify_yields_its_nominal_pseudonymized_dataset(self):
        path = "docs/06-pacs-3d.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 141))
        marker = {"path": path, "line": 141, "kind": "block", "mode": "normal",
                  "detail": "normal", "expectations": []}
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(snippet, sections)
        imports = section["module"] + ".{" + ", ".join(section["prelude_members"]) + "}"
        pieces = audit.compiler_pieces(snippet_layout(self.grammar, snippet), section["parameters"], imports)
        self.assertEqual([piece for piece in pieces if piece[1] >= 0], [("\n".join(snippet.lines), 0)])

        def check(context, example=snippet):
            return audit.check_snippet(ROOT, SALUS, example, marker, self.grammar, [], {}, context)

        def reject(report, location, message):
            self.assertEqual((report["status"], len(report["diagnostics"])), ("blocked", 1), report)
            diagnostic = report["diagnostics"][0]
            self.assertEqual(tuple(diagnostic[key] for key in ("line", "column", "code", "origin")),
                             (*location, "source"), report)
            self.assertIn(message, diagnostic["message"])

        exact = check(section)
        self.assertEqual((exact["status"], exact["diagnostics"]), ("accepted", []))
        reject(check(None), (141, 14, "E_NAME"), "unknown name `ds`")
        no_extension = dict(section, prelude_members=section["prelude_members"][:-1])
        reject(check(no_extension), (143, 10, "E_NAME"), "has no method `.with()`")

        expected_states = dict(section, prelude_members=[*section["prelude_members"], "Pseudonymized", "Anonymized"])
        for tag, declaration, column in (("Pseudonymized", "", None), ("Original", "", 34),
                                         ("Anonymized", "", 36), ("Pseudonymized", "struct Pseudonymized; ", 61)):
            with self.subTest(tag=tag, declaration=declaration):
                line = declaration + f"let witness: Dataset<{tag}> = pseudo;"
                extended = snippet._replace(lines=[*snippet.lines, line], column_offsets=(*snippet.column_offsets, 0))
                with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
                    audit.section_for(extended, sections)
                witness = check(expected_states, extended)
                if column is None:
                    self.assertEqual((witness["status"], witness["diagnostics"]), ("accepted", []))
                else:
                    reject(witness, (148, column, "E_TYPE"), "the struct type arguments must match")

        source = (ROOT / section["source"]).read_text(encoding="utf-8")
        for original, changed, location, message in (
            ("    CleanPixelData,", "", (144, 15, "E_NAME"), "unknown enum variant `DeidOption::CleanPixelData`"),
            ("option: DeidOption) -> Profile", "option: Profile) -> Profile", (143, 15, "E_TYPE"), "of `.with` expects"),
            ("option: DeidOption) -> Profile", "option: DeidOption) -> DeidOption", (143, 10, "E_TYPE"), "of `.with` expects"),
            ("uid_map: &UidMap", "uid_map: &Original", (146, 5, "E_TYPE"), "receives &med.doc_deid::UidMap"),
            ("uid_map: &UidMap", "uid_map: UidMap", (146, 5, "E_TYPE"), "expects med.doc_deid::UidMap but receives &med.doc_deid::UidMap"),
            ("-> Result<Dataset<Pseudonymized>>", "-> Dataset<Pseudonymized>", (147, 2, "E_TYPE"), "expects a Result"),
            ("-> Result<Dataset<Pseudonymized>>", "-> Result<Dataset<Pseudonymized>, Original>",
             (147, 2, "E_TYPE"), "error type expects Error"),
        ):
            with self.subTest(changed=changed):
                alternative = self.put("doc_deid.sal", source.replace(original, changed))
                reject(check(dict(section, source=str(alternative))), location, message)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_patient_audit_event_checks_fields_and_propagates_errors(self):
        path = "docs/05-network-hl7.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 238))
        marker = {"path": path, "line": 238, "kind": "block", "mode": "normal",
                  "detail": "normal", "expectations": []}
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        layout = snippet_layout(self.grammar, snippet)
        pieces = audit.compiler_pieces(layout, section["parameters"], doc_imports=section["doc_imports"])
        raw = "\n".join(snippet.lines)
        self.assertEqual([piece for piece in pieces if piece[1] >= 0], [(raw, 0)])

        def check(context):
            return audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, context)

        observed = check(section)
        self.assertEqual((observed["status"], observed["diagnostics"]), ("accepted", []))
        self.assertEqual(observed["snippet_sha256"], sha256(raw.encode()).hexdigest())
        self.assertNotEqual(observed["snippet_sha256"], observed["source_sha256"])

        def reject(result, line, column, code, message):
            self.assertEqual(result["status"], "blocked", result)
            self.assertEqual(len(result["diagnostics"]), 1, result)
            report = result["diagnostics"][0]
            self.assertEqual((report["line"], report["column"], report["code"], report["origin"]),
                             (line, column, code, "source"), result)
            self.assertIn(message, report["message"])

        reject(check(None), 238, 1, "E_NAME", "unknown function `audit::record`")
        fixture = section["doc_modules"][0]
        source = (ROOT / fixture["source"]).read_text(encoding="utf-8")
        for original, changed, line, column, code, message in (
            ("who: UserId", "who: PatientId", 239, 19, "E_TYPE", "expects PatientId"),
            ("from: PeerAddress", "from: UserId", 240, 22, "E_TYPE", "receives med.audit::PeerAddress"),
            ("patient: PatientId", "patient: UserId", 241, 19, "E_PHI", "receives protected PatientId"),
            ("action: Action", "action: Purpose", 242, 14, "E_TYPE", "field `action` expects med.audit::Purpose"),
            ("purpose: Purpose", "purpose: Action", 243, 14, "E_TYPE", "field `purpose` expects med.audit::Action"),
            ("-> Result<void>", "-> void", 244, 3, "E_TYPE", "`?` expects a Result operand"),
            ("-> Result<void>", "-> Result<void, UserId>", 244, 3, "E_TYPE", "`?` error type expects Error"),
        ):
            with self.subTest(changed=changed):
                alternate = self.put("audit.sal", source.replace(original, changed))
                reject(check(dict(section, doc_modules=[dict(fixture, source=str(alternate))])),
                       line, column, code, message)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_result_examples_distinguish_error_types_from_other_missing_context(self):
        snippets = {(item.path, item.line): item for item in scan(ROOT)[1]}
        def check(snippet):
            marker = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind,
                      "mode": "normal", "detail": "normal", "expectations": []}
            result = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
            self.assertEqual(result["status"], "blocked", result)
            return result["diagnostics"][0]

        rate = snippets["docs/07-regulatory.md", 114]
        # 등록 문맥 없이 검사한 결과다. 등록한 med.doc_rate 문맥의 결과는 별도 시험이 확인한다.
        raw = check(rate)
        self.assertEqual((raw["line"], raw["column"], raw["code"]), (116, 39, "E_TYPE"))
        self.assertIn("unsupported type `RateError`", raw["message"])

        prefix = ["module rates;", "enum RateError { Invalid, AboveLimit }"]
        command = [SALUS, "check", "--library", "--doc-omissions", "--max-errors", "64", "--stdin", rate.path]
        preamble = [*prefix, *([""] * (rate.line - len(prefix) - 1))]
        source = "\n".join([*preamble, *rate.lines, ""])
        restored = subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((restored.returncode, restored.stdout), (1, ""))
        self.assertIn(f"{rate.path}:117:59: [E_NAME] unknown name `MAX_RATE`", restored.stderr)
        self.assertIn(f"{rate.path}:133:23: [E_NAME] unknown name `MAX_RATE`", restored.stderr)
        self.assertNotIn(f"{rate.path}:139:", restored.stderr)

        def line(number):
            return rate.lines[number - rate.line]

        signature = "\n".join([*preamble, "", "", line(116) + " { ... }", ""])
        accepted = subprocess.run(command, input=signature, text=True, capture_output=True, timeout=10)
        self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, "", ""))
        minimal_body = ["", "", line(116), "{", "", "", "    if r < 0.0[mL/h] {",
                        line(121), "    }", "    if r > 5.0[mL/h] {", line(124), "    }", line(126), "}"]
        reduced = subprocess.run(command, input="\n".join([*preamble, *minimal_body, ""]),
                                 text=True, capture_output=True, timeout=10)
        self.assertEqual((reduced.returncode, reduced.stdout, reduced.stderr), (0, "", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_bmi_function_runs_with_its_unit_exponent(self):
        path = "docs/02-syntax.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 114))
        marker = {"path": path, "line": 114, "kind": "block", "mode": "normal",
                  "detail": "normal", "expectations": []}
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        original = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual((original["status"], original["wrapper"], original["diagnostics"]),
                         ("accepted", "async-result-void", []), original)
        raw = "\n".join(snippet.lines)
        self.assertEqual(original["snippet_sha256"], sha256(raw.encode()).hexdigest())
        self.assertEqual([piece for piece in audit.compiler_pieces(snippet_layout(self.grammar, snippet),
                          doc_imports=section["doc_imports"]) if piece[1] >= 0], [(raw, 0)])
        unregistered = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(unregistered["status"], "blocked", unregistered)
        [error] = unregistered["diagnostics"]
        self.assertEqual((error["line"], error["column"], error["origin"], error["code"]),
                         (119, 71, "source", "E_TYPE"))
        self.assertIn("unsupported type `Conn`", error["message"])
        for needle, replacement, location, description in (
            ("30[s]", "0.5[s]", (119, 61), "default for parameter `timeout`"),
            ("port: 11112", "port: true", (120, 37), "argument 2 (`port`)"),
        ):
            with self.subTest(replacement=replacement):
                altered = snippet._replace(lines=[row.replace(needle, replacement) for row in snippet.lines])
                result = audit.check_snippet(ROOT, SALUS, altered, marker, self.grammar, [], {}, section)
                self.assertEqual(result["status"], "blocked", result)
                [diagnostic] = result["diagnostics"]
                self.assertEqual((diagnostic["line"], diagnostic["column"]), location)
                self.assertEqual((diagnostic["origin"], diagnostic["code"]), ("source", "E_TYPE"))
                self.assertIn(description, diagnostic["message"])
        bmi = "\n".join(snippet.lines[:3])
        self.assertEqual(sha256(bmi.encode()).hexdigest(), "a7513900d3f3c3543d9dd707ce372d7a4278e31bf51b7611f80bbf10b88c3b54")
        source = self.put("bmi.sal", "module bmi_witness;\n" + "\n" * 112 + bmi +
                          "\nfn main() { io::println(bmi(80[kg], 2[m])); }\n")
        checked = subprocess.run([SALUS, "check", source], capture_output=True, text=True, timeout=10)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""), checked)
        output = self.root / "bmi"
        built = subprocess.run([SALUS, "build", "-o", output, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        for command in ([SALUS, "run", "--engine", "ast", source], [SALUS, "run", "--engine", "mir", source], [output]):
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "20 kg/m/m\n", ""), result)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_numeric_range_lines_execute(self):
        path = "docs/03-safety.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 129))
        lines = [snippet.lines[row - snippet.line] for row in (129, 130, 132, 133)]
        self.assertEqual(sha256("\n".join(lines).encode()).hexdigest(),
                         "ded9aee8367242d827910880e24821ccc2881b537b41d841ab9e5ddc24e35675")
        reduced = "module range_witness;\n" + "\n" * 127 + "\n".join(lines[:2]) + """
fn check(raw: u16) -> Result<bool> {
""" + "\n".join(lines[2:]) + """
Ok(hr == MAX_HR)
}
fn main() {
    if let Ok(same) = check(300) { io::println(same); }
    if let Ok(same) = check(350) { io::println(same); }
    if let Err(Error::OutOfRange(file, line, column)) = check(351) { io::println(f"{file} {line} {column}"); }
    if let Ok(top) = SpO2::new(100.0[%]) { io::println(top == SpO2::of(100.0[%])); }
    if let Err(Error::OutOfRange(_, _, _)) = SpO2::new(f32::NAN as f32[%]) { io::println("outside"); }
}
"""
        source = self.put("range.sal", reduced)
        binary = self.root / "range"
        built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))
        for command in ([SALUS, "run", "--engine", "ast", source], [SALUS, "run", "--engine", "mir", source], [binary]):
            run = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "true\nfalse\n0 132 10\ntrue\noutside\n", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_loinc_lines_typecheck_and_execute_at_their_source_coordinates(self):
        rows = scan(ROOT)[1]
        def original(path, block, number, digest):
            snippet = next(item for item in rows if (item.path, item.line) == (path, block))
            line = snippet.lines[number - block]
            self.assertEqual(sha256(line.encode()).hexdigest(), digest)
            return line

        untyped = original("docs/02-syntax.md", 312, 316,
                           "824d610c916cf518bb3605f8ce17cee9e9b231e4e6aa93453ff67f0ca357bc3d")
        typed = original("docs/03-safety.md", 129, 135,
                         "3910be6488e8233e10fa1a38bd03381b6d2c016c50b6964e992efb8b2bdc49cd")
        param = original("docs/05-network-hl7.md", 197, 202,
                         "50a1f89d88ab3415558d8eed26ee9af0862dea13283c894b67c597f365ddd2f0")
        self.put("query.sal", """module query;
export struct Search {
    export fn param(&self, key: str, code: Code<Loinc>) -> Code<Loinc> { code }
}
""")
        for index, (line, row, prefix, tail) in enumerate((
            (316, untyped, "", "io::println(same(glucose));"),
            (135, typed, "", "io::println(same(glucose));"),
            (202, param, "let glucose = query::Search {}\n", "; io::println(same(glucose));"),
        )):
            with self.subTest(line=line):
                header = ("module witness;\nimport query;\n"
                          "fn same(code: Code<Loinc>) -> Code<Loinc> { code }\nfn main() {\n")
                source_text = header + "\n" * (line - len((header + prefix).splitlines()) - 1)
                source_text += prefix + row + "\n" + tail + "\n}\n"
                self.assertEqual(source_text.splitlines()[line - 1], row)
                source = self.put(f"loinc-{index}.sal", source_text)
                binary = self.root / f"loinc-{index}"
                built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
                self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
                for command in ([SALUS, "run", "--engine", "ast", source],
                                [SALUS, "run", "--engine", "mir", source], [binary]):
                    ran = subprocess.run(command, capture_output=True, text=True, timeout=10)
                    self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, "2345-7\n", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_snomed_line_and_cross_code_type_error(self):
        path = "docs/03-safety.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 129))
        original = {line: snippet.lines[line - snippet.line] for line in (135, 136, 139, 140)}
        for line, digest in (
            (136, "3be03f4e96e61b70f45a21aa81275250f139e68dd0198e4311b3d1a41d7ba179"),
            (140, "b96c61081c46a3d1b241cb554682472ca251d71c571eaa0e5dd57709b04ddefa"),
        ):
            self.assertEqual(sha256(original[line].encode()).hexdigest(), digest)
        text = "module witness;\nfn main() {\n" + "\n" * 132 + original[135] + "\n" + original[136] + "\n"
        source = self.put("snomed.sal", text + "io::println(finding);\n}\n")
        binary = self.root / "snomed"
        built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        for command in ([SALUS, "run", "--engine", "ast", source],
                        [SALUS, "run", "--engine", "mir", source], [binary]):
            ran = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, "22298006\n", ""))
        mismatch = text + "\n\n" + original[139] + "\n" + original[140] + "\n}\n"
        for line, row in original.items():
            self.assertEqual(mismatch.splitlines()[line - 1], row)
        rejected = subprocess.run([SALUS, "check", "--library", "--doc-omissions", "--stdin", path],
                                  input=mismatch, capture_output=True, text=True, timeout=10)
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn(f"{path}:140:11: [E_TYPE]", rejected.stderr)
        self.assertIn("expects Code<Loinc> but receives Code<Snomed>", rejected.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_kcd_block_uses_only_an_external_raw_parameter(self):
        path = "docs/03-safety.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 129))
        section = audit.section_for(snippet, audit.documented_sections(ROOT))
        self.assertEqual(section["parameters"], "raw: u16")
        raw = "\n".join(snippet.lines)
        digest = "5d740944705f3ed73826db40141cec54c49df9a0bbc1fcedc34a06c3576d0b38"
        self.assertEqual(sha256(raw.encode()).hexdigest(), digest)
        pieces = audit.compiler_pieces(snippet_layout(self.grammar, snippet), parameters=section["parameters"])
        self.assertEqual([(text, offset) for text, offset in pieces if offset >= 0], [(raw, 0)])
        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": [{"line": 140, "code": "E_TYPE"}]}
        full = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual((full["status"], full["wrapper"], full["snippet_sha256"]),
                         ("expected-errors", "async-result-void", digest), full)
        [diagnostic] = full["diagnostics"]
        self.assertEqual((diagnostic["line"], diagnostic["column"], diagnostic["code"], diagnostic["origin"]),
                         (140, 11, "E_TYPE", "source"))
        self.assertIn("expects Code<Loinc> but receives Code<Snomed>", diagnostic["message"])
        self.assertEqual(full["unexpected_diagnostics"], [])
        no_context = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(no_context["status"], "blocked", no_context)
        self.assertEqual(no_context["diagnostics"][0]["code"], "E_NAME")
        self.assertEqual(no_context["diagnostics"][0]["line"], 132)
        mismatch = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {},
                                       dict(section, parameters="raw: i32"))
        self.assertEqual(mismatch["diagnostics"][0]["line"], 132)
        self.assertEqual(mismatch["diagnostics"][0]["code"], "E_TYPE")

        kcd = snippet.lines[137 - snippet.line]
        code = "module witness;\nfn main() {\n" + "\n" * 134 + kcd + "\nio::println(dx);\n}\n"
        self.assertEqual(code.splitlines()[136], kcd)
        source = self.put("kcd.sal", code)
        binary = self.root / "kcd"
        built = subprocess.run([SALUS, "build", "-o", binary, source], capture_output=True, text=True, timeout=10)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        for command in ([SALUS, "run", "--engine", "ast", source],
                        [SALUS, "run", "--engine", "mir", source], [binary]):
            ran = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, "I21.9\n", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_constexpr_crc_signature_is_checked_without_a_compile_time_value(self):
        path = "docs/02-syntax.md"
        snippet = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 114))
        declaration = snippet.lines[130 - snippet.line]
        self.assertEqual(sha256(declaration.encode()).hexdigest(),
                         "1cf368114bb031b683cae468bbc0aeb5c2a58274db4ea46df875043b3258da7c")
        source = "module constexpr_witness;\n" + "\n" * 128 + declaration + "\n"
        doc = [SALUS, "check", "--library", "--doc-omissions", "--stdin", path]
        signature = subprocess.run(doc, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((signature.returncode, signature.stdout, signature.stderr), (0, "", ""))
        ordinary = subprocess.run([SALUS, "check", "--library", "--stdin", path], input=source,
                                  text=True, capture_output=True, timeout=10)
        self.assertEqual((ordinary.returncode, ordinary.stdout), (1, ""))
        self.assertIn(f"{path}:130:42: [E_SYNTAX]", ordinary.stderr)
        no_value = subprocess.run(doc, input=source + "const NO: u32 = crc_table();\n",
                                  text=True, capture_output=True, timeout=10)
        self.assertEqual((no_value.returncode, no_value.stdout), (1, ""))
        self.assertIn(f"{path}:131:17: [E_TYPE] an omitted constexpr function body has no compile-time value",
                      no_value.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_order_example_in_comparable_typed_context(self):
        snippets = {(item.path, item.line): item for item in scan(ROOT)[1]}
        path = "docs/02-syntax.md"
        pattern = snippets[path, 176]
        marker = {"path": path, "line": pattern.line, "kind": pattern.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        original = audit.check_snippet(ROOT, SALUS, pattern, marker, self.grammar, [], {})
        self.assertEqual(original["status"], "blocked", original)
        # 다중 인자 `Map` 제네릭 대여는 파싱되며, 첫 진단은 179행의 미정의 타입 `Percent`다.
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in original["diagnostics"]],
                         [(179, 16, "E_TYPE")])

        command = [SALUS, "check", "--library", "--stdin", path]

        def check(rows):
            source = "\n".join([*(rows.get(i, "") for i in range(1, max(rows) + 1)), ""])
            return subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)

        signature, take, copy, end = pattern.lines[192 - pattern.line:196 - pattern.line]
        signature_head, option_result = signature.split(" -> ", 1)
        reduced_head = "fn order_of(orders: &Lookup, acc: &AccessionNo)"
        order = check({
            1: "module sample;",
            2: "struct AccessionNo { code: i32; }",
            3: "struct Order { n: i32; fn clone(&self) -> Order { Order { n: self.n } } }",
            4: "struct Lookup { fn get(&self, acc: &AccessionNo) -> Order? { Some(Order { n: acc.code }) } }",
            192: reduced_head.ljust(len(signature_head)) + " -> " + option_result,
            193: take, 194: copy, 195: end,
        })
        self.assertEqual((order.returncode, order.stdout, order.stderr), (0, "", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_alarm_guard_dereferences_borrowed_fields_at_the_limit_in_all_engines(self):
        # §2.6 원문 176–189행을 같은 좌표에 둔다. 공유 열거형 매개변수(183행)는 아직 없으므로 183행만 공유 Vec를
        # 순회하는 머리로 바꾼다. `a`는 대여한 원소이고 185행의 가드가 그 필드를 역참조한다.
        path = "docs/02-syntax.md"
        pattern = next(item for item in scan(ROOT)[1] if (item.path, item.line) == (path, 176))
        guard = pattern.lines[185 - pattern.line]
        self.assertEqual(guard, "        Alarm::HighRate { measured, limit } if *measured > *limit * 1.5 => "
                                "AlarmPriority::High,")
        column = guard.index("*measured") + 1
        rows = {line: pattern.lines[line - pattern.line] for line in range(176, 190)}
        rows.update({
            1: "module alarm_priority;",
            2: "enum AlarmPriority { High, Medium, Low }",
            3: "struct Percent { value: i32; fn get(&self) -> i32 { self.value } }",
            4: "fn label(p: AlarmPriority) -> str {",
            5: '    match p { AlarmPriority::High => "High", AlarmPriority::Medium => "Medium", '
               'AlarmPriority::Low => "Low" }',
            6: "}",
            183: "fn show(alarms: Vec<Alarm>) { for a in &alarms { io::println(label(",
            190: ")); } }",
        })
        # 한계 100 mL/h의 1.5배인 150은 넘지 않으므로 다음 갈래다. 150의 binary64 바로 위·아래 값과 먼 위·아래 값을
        # 넣는다. measured와 limit를 바꿔 읽으면 300과 50의 갈래가 뒤집힌다. 다른 변형은 가드와 무관하게 갈린다.
        measured = ("150.0", "150.00000000000003", "149.99999999999997", "300.0", "50.0")
        expected = ["Medium", "High", "Medium", "High", "Medium", "High", "Medium", "Low", "4"]
        tail = [
            "fn alarms() -> Vec<Alarm> {",
            "    var all = Vec::<Alarm>::new();",
            *(f"    all.push(Alarm::HighRate {{ measured: {m}[mL/h], limit: 100.0[mL/h] }});" for m in measured),
            "    all.push(Alarm::Occlusion);",
            "    all.push(Alarm::BatteryLow(Percent { value: 9 }));",
            "    all.push(Alarm::BatteryLow(Percent { value: 10 }));",
            "    all",
            "}",
            # 가드 밖의 갈래 본문과 문장 첫머리에서도 같은 역참조가 읽힌다.
            "fn above_limit(all: Vec<Alarm>) -> i32 {",
            "    var count: i32 = 0;",
            "    for a in &all {",
            "        match a {",
            "            Alarm::HighRate { measured, limit } => {",
            "                *measured;",
            "                if *measured > *limit { count = count + 1; }",
            "            },",
            "            _ => {},",
            "        }",
            "    }",
            "    count",
            "}",
            "fn main() {",
            "    show(alarms());",
            "    io::println(above_limit(alarms()));",
            "}",
        ]

        def source(changes=None):
            lines = {**rows, **(changes or {})}
            return "\n".join([*(lines.get(i, "") for i in range(1, 191)), *tail, ""])

        entry = self.put("alarm.sal", source())
        check = subprocess.run([SALUS, "check", entry], text=True, capture_output=True, timeout=10)
        self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""))
        output = "".join(line + "\n" for line in expected)
        for engine in ("ast", "mir"):
            run = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True, capture_output=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, output, ""), engine)
        binary = self.root / "alarm"
        build = subprocess.run([SALUS, "build", "-o", binary, entry], text=True, capture_output=True, timeout=60)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
        native = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, output, ""))

        # 역참조는 단위를 그대로 둔다. 단위 없는 실수나 차원이 다른 수량과의 비교는 비교 연산자에서 거부한다.
        comparison = guard.index(" > ") + 2
        for name, replacement, code, at in (
                ("bare-f64", "*measured > 1.5", "E_UNIT", comparison),
                ("other-dimension", "*measured > 150.0[mL]", "E_UNIT", comparison),
                # 참조가 아닌 값(역참조한 사본)은 다시 역참조할 수 없다.
                ("double-dereference", "**measured > *limit", "E_TYPE", column),
                # 복사할 수 없는 대여 값(빌린 열거형 자체)은 역참조로 꺼낼 수 없다.
                ("borrowed-enum", "*a == *a", "E_BORROW", column)):
            with self.subTest(guard=name):
                changed = {185: guard.replace("*measured > *limit * 1.5", replacement)}
                result = subprocess.run([SALUS, "check", "--stdin", path], input=source(changed), text=True,
                                        capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertTrue(result.stderr.startswith(f"{path}:185:{at}: [{code}]"), result.stderr)
        # 소유한 값을 match하면 패턴의 바인딩은 참조가 아니다. 같은 가드가 그 위치에서 거부된다.
        owned = {183: "fn show(a: Alarm) { io::println(label(", 190: ")); }"}
        tail_owned = source(owned).replace("    show(alarms());\n", "")
        result = subprocess.run([SALUS, "check", "--stdin", path], input=tail_owned, text=True,
                                capture_output=True, timeout=10)
        self.assertEqual((result.returncode, result.stdout), (1, ""))
        self.assertTrue(result.stderr.startswith(f"{path}:185:{column}: [E_TYPE] cannot dereference a value of type "
                                                 "f64[mL/h] that is not a reference"), result.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_optional_block_uses_builtin_patient_id_and_linked_prelude(self):
        original = next(s for s in scan(ROOT)[1] if s.path == "docs/02-syntax.md" and s.line == 219)
        marker = {"path": original.path, "kind": original.kind, "line": original.line,
                  "mode": "normal", "detail": "normal", "expectations": []}
        unconfigured = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {})
        self.assertEqual(unconfigured["status"], "blocked", unconfigured)
        first = unconfigured["diagnostics"][0]
        self.assertEqual((first["line"], first["column"], first["code"], first["origin"]),
                         (220, 13, "E_NAME", "source"))
        self.assertIn("db::find_patient", first["message"])

        sections = audit.documented_sections(ROOT)
        section = audit.section_for(original, sections)
        self.assertEqual((section["parameters"], section["module"], section["import_prelude"]),
                         ("id: PatientId", "med.db", True))
        layout = snippet_layout(self.grammar, original)
        pieces = audit.compiler_pieces(layout, section["parameters"], section["module"])
        rendered = "".join(text for text, _ in pieces)
        self.assertIn("import med.db;\nasync fn __doc_example(id: PatientId) -> Result<void> {\n", rendered)
        self.assertEqual("".join(text for text, pos in pieces if pos >= 0), "\n".join(original.lines))

        configured = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {}, section)
        self.assertEqual((configured["status"], configured["check_exit"], configured["diagnostics"]),
                         ("accepted", 0, []), configured)
        self.assertEqual(configured["doc_prelude"], section["source"])
        normal = subprocess.run([SALUS, "check", "--library",
                                 "--project", ROOT / section["project"], "--stdin", ROOT / original.path],
                                input=rendered, text=True, capture_output=True, timeout=10)
        self.assertEqual((normal.returncode, normal.stdout), (1, ""))
        self.assertIn("[E_NAME] unknown function `db::find_patient`", normal.stderr)
        changed = original._replace(lines=[*original.lines[:-1], original.lines[-1] + " "])
        with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
            audit.section_for(changed, sections)

        without_id = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {},
                                         dict(section, parameters=""))
        self.assertEqual(without_id["status"], "blocked", without_id)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in without_id["diagnostics"]],
                         [(224, "E_NAME", "source")])
        self.assertIn("unknown name `id`", without_id["diagnostics"][0]["message"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_gateway_result_patterns_in_comparable_typed_contexts(self):
        path = "examples/radiology_gateway.sal"
        snippet = next(item for item in scan(ROOT)[1] if item.path == path)
        marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "requires",
                  "detail": "requires borrowck-2", "expectations": [{"line": 106, "code": "E_BORROW"},
                                                                  {"line": 151, "code": "E_BORROW"}]}
        original = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(original["status"], "blocked", original)
        diagnostics = {(item["line"], item["column"], item["code"]) for item in original["diagnostics"]}
        self.assertNotIn((29, 1, "E_SYNTAX"), diagnostics)
        self.assertIn((45, 27, "E_MODULE_UNSUPPORTED"), diagnostics)
        for line in (180, 366, 425):
            self.assertNotIn((line, 9, "E_SYNTAX"), diagnostics)
        self.assertFalse({197, 216, 254, 383, 436} & {line for line, _, _ in diagnostics}, original)

        self.put("alert.sal", "module alert; export struct Alert; "
                 "export enum Issue { Unavailable } export fn raise(a: Alert) -> Result<void, Issue> { Ok(()) }\n")
        self.put("diag.sal", 'module diag; export fn count(name: str, n: i32) {}\n')
        entry = self.root / "radiology_gateway.sal"
        command = [SALUS, "check", "--library", "--stdin", entry]

        def original_line(number):
            return snippet.lines[number - snippet.line]

        def check(rows):
            source = "\n".join([*(rows.get(i, "") for i in range(1, max(rows) + 1)), ""])
            return subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)

        rows = {1: "module radiology.gateway;", 2: "import alert.{Alert}; import alert; import diag;",
                3: "enum Issue { Broken(i32) }", 4: "enum Claim { Ready(i32), Pending }",
                179: "fn journal(result: Result<void, Issue>) {", 182: "let _ = e; } }",
                196: "fn step(flag: bool) -> Result<void> { match flag { true => Ok(),",
                197: original_line(197), 198: "} }",
                212: "fn decision(result: Result<i32, Issue>) { match result {", 222: "} }",
                253: "fn archive(result: Claim) -> Result<void> {", 255: "let _ = claimed; Ok() }",
                365: "fn outbox(result: Result<void, Issue>) {", 368: "let _ = e; } }",
                382: "fn submit(result: Claim) -> Result<void> {", 384: "let _ = batch; Ok() }"}
        for line in (181, 367):
            rows[line] = original_line(line).split(" = ", 1)[0] + " = result {"
        for line, payload in ((216, "io::println(d)"), (221, "{}")):
            rows[line] = original_line(line).split(" => ", 1)[0] + " => " + payload + ","
        for line in (254, 383):
            pattern, subject = original_line(line).split(" = ", 1)
            call, otherwise = subject.split(" else ", 1)
            rows[line] = pattern + " = " + "result".ljust(len(call)) + " else " + otherwise
        rows.update({line: original_line(line) for line in range(434, 440)})
        accepted = check(rows)
        self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, "", ""))

        alert = self.root / "alert.sal"
        alert.write_text(alert.read_text(encoding="utf-8").replace("Result<void, Issue> { Ok(()) }",
                                                                  "Result<i32, Issue> { Ok(1) }"), encoding="utf-8")
        rejected = check(rows)
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn(f"{entry}:436:12: [E_TYPE] the unit payload pattern", rejected.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_documented_async_handler_borrows_at_original_columns_in_reduced_contexts(self):
        snippets = scan(ROOT)[1]
        prelude = {
            1: "module proof;",
            2: "struct Server; struct Query; struct StoreRequest; struct Message; struct Ctx { db: Store; }",
            3: "struct Store { fn put(&self, item: &Query) {} fn search(&self, q: &Query) {} fn begin(&self) {} }",
            4: "fn ingest(ctx: &Ctx, req: StoreRequest) {}",
            5: "async fn demo() {",
            6: "    let quarantine = Store {}; let archive = Store {}; let index = Store {}; let ctx = Ctx { db: Store {} };",
        }
        for path, start, capture_line, name, body in (
            ("README.md", 65, 67, "quarantine", {66: "let inst = Query {};", 68: "});"}),
            ("docs/06-pacs-3d.md", 92, 94, "archive", {93: "let inst = Query {};", 95: "});"}),
            ("docs/06-pacs-3d.md", 97, 97, "index", {}),
            ("examples/radiology_gateway.sal", 106, 121, "ctx", {122: "});"}),
            ("examples/radiology_gateway.sal", 151, 151, "ctx", {}),
        ):
            with self.subTest(path=path, line=start):
                snippet = next(block for block in snippets if block.path == path and
                               block.line <= start < block.line + len(block.lines))
                header = snippet.lines[start - snippet.line]
                column = header.index("async") + 1
                rows = dict(prelude)
                rows.update(body)
                rows[start - 1] = "    Server {}"
                rows[start] = header
                rows[capture_line] = snippet.lines[capture_line - snippet.line]
                if not body:
                    rows[start + 1] = ";"
                rows[max(rows) + 1] = "}"
                source = "\n".join(rows.get(line, "") for line in range(1, max(rows) + 1)) + "\n"
                entry = self.root / Path(path).with_suffix(".sal").name
                command = [SALUS, "check", "--library", "--stdin", entry]
                result = subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result.stderr)
                self.assertIn(f"{entry}:{start}:{column}: [E_BORROW] an async closure cannot capture a borrow of `{name}`",
                              result.stderr)

                # Move the declaration inside the closure to turn the same use into a local observation.
                declaration = {"ctx": "Ctx { db: Store {} }"}.get(name, "Store {}")
                controlled = source
                if start == capture_line:
                    before, after = header.split("|", 2)[1:]
                    controlled = controlled.replace(header, header.replace("|" + before + "|" + after,
                        "|" + before + "| { let " + name + " = " + declaration + "; " +
                        after.split(" //", 1)[0].rstrip().removesuffix(")") + " })"))
                else:
                    controlled = controlled.replace(header + "\n", header + "\nlet " + name + " = " + declaration + ";\n")
                rejected_callback = subprocess.run(command, input=controlled, text=True, capture_output=True, timeout=10)
                self.assertEqual((rejected_callback.returncode, rejected_callback.stdout), (1, ""), rejected_callback.stderr)
                self.assertIn("[E_TYPE] call a closure directly or bind it", rejected_callback.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_documented_tuple_bindings_execute_the_original_lines_in_reduced_contexts(self):
        snippets = scan(ROOT)[1]
        for path, line, issues, first in (("README.md", 66, "_issues", 52),
                                          ("docs/06-pacs-3d.md", 93, "issues", 81)):
            with self.subTest(path=path):
                snippet = next(block for block in snippets if block.path == path and
                               block.line <= line < block.line + len(block.lines))
                marker = {"path": path, "line": snippet.line, "kind": snippet.kind, "mode": "requires",
                          "detail": "requires borrowck-2", "expectations": [
                              {"line": n, "code": "E_BORROW"} for n in ([65] if line == 66 else [92, 97]) ]}
                original = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(original["status"], "blocked", original)
                diagnostic = original["diagnostics"][0]
                self.assertEqual((diagnostic["line"], diagnostic["column"], diagnostic["code"]),
                                 (first, 8, "E_MODULE_UNSUPPORTED"), original)
                self.assertIn("med.pacs", diagnostic["message"])

                rows = {1: "module proof;", 2: "struct Instance { value: i32; }",
                        3: "struct Issues { diagnostic: i32; }", 4: "struct Request { ok: bool;",
                        5: "    fn dataset(self) -> Dataset { Dataset { ok: self.ok } } }",
                        6: "struct Dataset { ok: bool;", 7: "    fn parse_lenient(self) -> Result<(Instance, Issues)> {",
                        8: "        if self.ok { Ok((Instance { value: 28 }, Issues { diagnostic: 3 })) }",
                        9: "        else { Err(Error::OutOfRange(7, 0, 1)) } } }",
                        line - 1: "fn receive(req: Request) -> Result<i32> {",
                        line: snippet.lines[line - snippet.line],
                        line + 1: f"    io::println({issues}.diagnostic);",
                        line + 2: "    Ok(inst.value) }",
                        line + 3: "fn main() {",
                        line + 4: "    if let Ok(value) = receive(Request { ok: true }) { io::println(value); }",
                        line + 5: "    if let Err(Error::OutOfRange(value, _, _)) = receive(Request { ok: false }) { io::println(value); }",
                        line + 6: "}"}
                entry = self.put("tuple_source.sal", "\n".join(rows.get(i, "") for i in range(1, max(rows) + 1)) + "\n")
                for engine in ("ast", "mir"):
                    result = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True,
                                            capture_output=True, timeout=10)
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "3\n28\n7\n", ""), engine)
                executable = self.root / "tuple_control"
                build = subprocess.run([SALUS, "build", "-o", executable, entry], text=True, capture_output=True, timeout=10)
                self.assertEqual(build.returncode, 0, build.stderr)
                result = subprocess.run([executable], text=True, capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "3\n28\n7\n", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_registered_external_modules_preserve_source_and_reveal_the_next_real_diagnostic(self):
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        for path, line, before, after in (
            ("README.md", 47, (52, 8, "E_MODULE_UNSUPPORTED"), (65, 19, "E_BORROW")),
            ("docs/06-pacs-3d.md", 77, (81, 8, "E_MODULE_UNSUPPORTED"), (92, 19, "E_BORROW")),
            ("docs/05-network-hl7.md", 121, (127, 27, "E_MODULE_UNSUPPORTED"), (144, 21, "E_MATCH")),
        ):
            with self.subTest(path=path):
                snippet = next(block for block in snippets if (block.path, block.line) == (path, line))
                section = audit.section_for(snippet, sections)
                changed = snippet._replace(lines=[*snippet.lines[:-1], snippet.lines[-1] + " "])
                with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
                    audit.section_for(changed, sections)
                layout = snippet_layout(self.grammar, snippet)
                self.assertEqual("".join(part for part, _ in audit.compiler_pieces(layout)), "\n".join(snippet.lines))
                marker = {"path": path, "line": line, "kind": snippet.kind, "mode": "normal",
                          "detail": "normal", "expectations": []}
                plain = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
                linked = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
                self.assertEqual(plain["source_sha256"], linked["source_sha256"])
                self.assertEqual(linked["doc_modules"], section["doc_modules"])
                for item, expected in ((plain, before), (linked, after)):
                    self.assertEqual(item["status"], "blocked", item)
                    first = item["diagnostics"][0]
                    self.assertEqual((first["line"], first["column"], first["code"]), expected, first)
                    self.assertEqual(first["origin"], "source")
                if path == "docs/06-pacs-3d.md":
                    self.assertEqual(len(linked["diagnostics"]), 2, linked["diagnostics"])
                    second = linked["diagnostics"][1]
                    self.assertEqual((second["line"], second["column"], second["code"], second["origin"]),
                                     (97, 18, "E_BORROW", "source"), second)
                if path == "docs/05-network-hl7.md":
                    self.assertIn("unreachable match arm", linked["diagnostics"][0]["message"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_module_graph_resolves_original_pacs_and_hl7_imports(self):
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        entry = self.root / "projection.sal"
        for path, line, import_line, witness in (
            ("README.md", 47, 52, "fn check(scp: Scp, value: sop::SopClass) -> direct::SopClass { value }"),
            ("docs/06-pacs-3d.md", 77, 81, "fn check(q: Query, scp: Scp, value: sop::SopClass, t: ts::TransferSyntax) {}"),
            ("docs/05-network-hl7.md", 121, 127,
             "fn check(msg: v251::Message) { match msg { v251::Message::AdtA01(adt) => accept(&adt) } }"),
        ):
            with self.subTest(path=path):
                snippet = next(block for block in snippets if (block.path, block.line) == (path, line))
                module_args = self.doc_module_options(sections[(path, line)]["doc_modules"])
                original_import = snippet.lines[import_line - snippet.line]
                others = {"README.md": "import med.pacs.sop as direct;",
                          "docs/05-network-hl7.md": "fn accept(value: &v251::AdtA01) {}"}.get(path, "")
                body = "\n".join(["module proof;", *([""] * (import_line - 2)), original_import, others, witness]) + "\n"
                command = [SALUS, "check", "--library", "--doc-omissions", *module_args, "--stdin", entry]
                valid = subprocess.run(command, input=body, text=True, capture_output=True, timeout=10)
                self.assertEqual((valid.returncode, valid.stdout, valid.stderr), (0, "", ""), valid)
                control = body.replace(others, "", 1) if path == "README.md" else body
                unsupported = subprocess.run([SALUS, "check", "--library", "--stdin", entry], input=control,
                                             text=True, capture_output=True, timeout=10)
                self.assertEqual((unsupported.returncode, unsupported.stdout), (1, ""), unsupported)
                self.assertIn(f"{entry}:{import_line}:", unsupported.stderr)
                self.assertIn("[E_MODULE_UNSUPPORTED]", unsupported.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_hl7_fhir_context_resolves_original_imports_and_connection_signatures(self):
        path = "docs/05-network-hl7.md"
        snippet = next(block for block in scan(ROOT)[1] if (block.path, block.line) == (path, 121))
        modules = audit.documented_sections(ROOT)[(path, 121)]["doc_modules"]
        imports = snippet.lines[123 - snippet.line:129 - snippet.line]
        opening = snippet.lines[133 - snippet.line].split("Arc::new(", 1)[1].removesuffix(");")
        binding = snippet.lines[135 - snippet.line].strip()
        acceptance = snippet.lines[142 - snippet.line]
        source = "\n".join(["module proof;", *imports, "import med.hl7.v2.mllp as direct;", f'''
fn connect() -> Result<Client> {{
    let fhir: Client = {opening};
    Ok(fhir)
}}
fn bind() -> Result<direct::Server> {{
    let server: mllp::Server = {binding};
    Ok(server)
}}
fn accept(msg: Message) -> Result<Ack> {{
{acceptance}
}}
fn reject(msg: Message) -> Ack {{ Ack::reject(&msg, "synthetic reason") }}
fn main() {{}}
'''])

        def check(code=source, configured=modules, doc_omissions=True):
            flags = ["--doc-omissions"] if doc_omissions else []
            return subprocess.run([SALUS, "check", "--library", *flags, *self.doc_module_options(configured),
                                   "--stdin", path], input=code, text=True, capture_output=True, timeout=10)

        positive = check()
        self.assertEqual((positive.returncode, positive.stdout, positive.stderr), (0, "", ""))
        child = "med.hl7.v2.mllp"
        for configured, message in (
            ([entry for entry in modules if entry["module"] != child], "[E_NAME] module `med.hl7.v2` has no member `mllp`"),
            ([dict(entry, public=False) if entry["module"] == child else entry for entry in modules],
             "[E_MODULE_PRIVATE] `mllp`"),
            ([entry for entry in modules if entry["module"] != "med.fhir"], "[E_MODULE_UNSUPPORTED] selected imports"),
            ([], "[E_MODULE_UNSUPPORTED] import aliases"),
        ):
            with self.subTest(message=message):
                result = check(configured=configured)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn(message, result.stderr)
        invalid = check(source.replace("auth: Smart::from_env()", "auth: Tls::from_env()"))
        self.assertEqual((invalid.returncode, invalid.stdout), (1, ""), invalid)
        self.assertIn("[E_TYPE]", invalid.stderr)
        self.assertIn("expects med.fhir::Smart but receives std.net::Tls", invalid.stderr)
        ordinary = check(doc_omissions=False)
        self.assertEqual((ordinary.returncode, ordinary.stdout), (1, ""), ordinary)
        self.assertIn("[E_SYNTAX]", ordinary.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_mllp_arc_construction_and_gateway_fields_with_registered_types(self):
        snippets = scan(ROOT)[1]
        hl7 = next(block for block in snippets if (block.path, block.line) == ("docs/05-network-hl7.md", 121))
        gateway = next(block for block in snippets if block.path == "examples/radiology_gateway.sal")
        sections = audit.documented_sections(ROOT)
        hl7_modules = sections[(hl7.path, hl7.line)]["doc_modules"]
        imports = hl7.lines[123 - hl7.line:129 - hl7.line]
        prefix = ["module proof;", *imports, "fn connect() -> Result<Arc<Client>> {"]
        line = hl7.lines[133 - hl7.line]
        source = "\n".join([*prefix, *([""] * (132 - len(prefix))), line, "Ok(fhir)", "}", ""])
        self.assertEqual(source.splitlines()[132], line)

        def check(path, context, source):
            return subprocess.run([SALUS, "check", "--library", "--doc-omissions", *self.doc_module_options(context),
                                   "--stdin", path], input=source, text=True, capture_output=True, timeout=10)

        result = check(hl7.path, hl7_modules, source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""))

        pacs_modules = sections[("README.md", 47)]["doc_modules"]
        modules = [m for m in [*pacs_modules, *hl7_modules]
                   if m["module"] in ("med.pacs.store", "med.workflow", "med.fhir")]
        prefix = ["module proof;", gateway.lines[35 - gateway.line], gateway.lines[43 - gateway.line],
                  "import med.workflow.WorkflowDb;", "import med.fhir.Client;", "struct Ctx {"]
        fields = gateway.lines[55 - gateway.line:59 - gateway.line]
        source = "\n".join([*prefix, *([""] * (54 - len(prefix))), *fields, "}", '''
fn wrap(db: WorkflowDb, quarantine: Quarantine, archive: Archive, fhir: Client) -> Ctx {
    Ctx { db: Arc::new(db), quarantine: Arc::new(quarantine), archive: Arc::new(archive), fhir: Arc::new(fhir) }
}
fn client(ctx: &Ctx) -> Arc<Client> { ctx.fhir.clone() }
'''])
        self.assertEqual(source.splitlines()[54:58], fields)
        result = check(gateway.path, modules, source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""))
        wrong = check(gateway.path, modules, source.replace("-> Arc<Client>", "-> Arc<WorkflowDb>"))
        self.assertEqual((wrong.returncode, wrong.stdout), (1, ""), wrong)
        self.assertIn("expects Arc<med.workflow::WorkflowDb> but receives Arc<med.fhir::Client>", wrong.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_mllp_inline_callback_in_a_scoped_fn_adapter(self):
        path = "docs/05-network-hl7.md"
        fragment = next(block for block in scan(ROOT)[1] if (block.path, block.line) == (path, 121))
        modules = audit.documented_sections(ROOT)[(path, 121)]["doc_modules"]
        header = '''module proof;
import med.hl7.v2.Message;
import med.fhir.Client;
struct Adapter {
    fn repeat<F: Fn>(&self, first: Message, second: Message, callback: F) -> Result<_> {
        Ok((callback(first), callback(second)))
    }
}
fn prepare(first: Message, second: Message, fhir: Arc<Client>) -> Result<_> {
    let adapter = Adapter {};
'''.splitlines()
        literal = fragment.lines[136 - fragment.line].split("(", 1)[1]
        clone = fragment.lines[137 - fragment.line]
        source = "\n".join([*header, *([""] * (135 - len(header))),
                            "    adapter.repeat(first, second, " + literal, clone,
                            "        async move { (fhir, msg) }", "    })", "}", ""])
        args = [SALUS, "check", "--library", "--doc-omissions", *self.doc_module_options(modules), "--stdin", path]
        positive = subprocess.run(args, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((positive.returncode, positive.stdout, positive.stderr), (0, "", ""))
        invalid = subprocess.run(args, input=source.replace("|msg: Message|", "|msg: Client|"),
                                 text=True, capture_output=True, timeout=10)
        self.assertEqual((invalid.returncode, invalid.stdout), (1, ""), invalid)
        self.assertIn("expects med.fhir::Client but receives med.hl7.v2::Message", invalid.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_inline_move_closure_method_argument_matches_bound_closure_and_checks_ownership(self):
        # 이슈 #9: 의료 라이브러리 없이 수신자·핸들러를 만들고, 메서드 인자로 직접 넘긴 move 클로저가
        # 지역 변수에 묶어 넘긴 클로저와 AST·MIR·네이티브에서 같은 출력·소멸 순서를 내는지 대조한다.
        common = '''module inline_move;
struct Client {
    id: i32;
    ~Client() { trace::audit(f"drop client {self.id}"); }
    fn tag(&self) -> i32 { self.id }
}
struct Guard {
    id: i32;
    ~Guard() { trace::audit(f"drop guard {self.id}"); }
    fn tag(&self) -> i32 { self.id }
}
struct Message { value: i32; }
struct Wrong { value: i32; }
struct Counter {
    n: i32;
    fn bump(&mut self) -> i32 { self.n = self.n + 1; self.n }
}
struct Server {
    port: i32;
    fn on_message<F: Fn>(self, first: Message, second: Message, handler: F) -> i32 {
        self.port + handler(first) + handler(second)
    }
    fn run_with<F: Fn>(&self, handler: F, extra: i32) -> i32 {
        handler(Message { value: extra })
    }
}
'''
        inline_main = '''fn main() {
    let client = Arc::new(Client { id: 7 });
    let guard = Guard { id: 10 };
    let server = Server { port: 2575 };
    let total = server.on_message(Message { value: 1 }, Message { value: 2 }, move |msg: Message| -> i32 {
        let local = client.clone();
        local.tag() + guard.tag() + msg.value
    });
    io::println(total);
    io::println("after");
}
'''
        bound_main = '''fn main() {
    let client = Arc::new(Client { id: 7 });
    let guard = Guard { id: 10 };
    let server = Server { port: 2575 };
    let handler = move |msg: Message| -> i32 {
        let local = client.clone();
        local.tag() + guard.tag() + msg.value
    };
    let total = server.on_message(Message { value: 1 }, Message { value: 2 }, handler);
    io::println(total);
    io::println("after");
}
'''
        expected_out = "2612\nafter\n"
        expected_err = "audit:drop guard 10\naudit:drop client 7\n"
        for label, main_src in (("inline", inline_main), ("bound", bound_main)):
            entry = self.put(f"{label}_move.sal", common + main_src)
            check = subprocess.run([SALUS, "check", entry], text=True, capture_output=True, timeout=10)
            self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""), label)
            for engine in ("ast", "mir"):
                run = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True, capture_output=True, timeout=10)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected_out, expected_err), (label, engine))
            binary = self.root / f"{label}_move.bin"
            build = subprocess.run([SALUS, "build", "-o", binary, entry], text=True, capture_output=True, timeout=30)
            self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""), label)
            native = subprocess.run([binary], text=True, capture_output=True, timeout=10)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected_out, expected_err), (label, "native"))

        # 이동한 소유 값을 호출 뒤·같은 호출의 뒤 인자에서 다시 쓰면 E_MOVE, 잘못된 인자 타입·FnMut는 E_TYPE이다.
        rejects = (
            ("reuse_after", '''fn main() {
    let guard = Guard { id: 10 };
    let server = Server { port: 1 };
    io::println(server.run_with(move |m: Message| -> i32 { guard.tag() + m.value }, 2));
    io::println(guard.tag());
}
''', "E_MOVE", "use of moved value 'guard'"),
            ("reuse_same_call", '''fn main() {
    let guard = Guard { id: 10 };
    let server = Server { port: 1 };
    io::println(server.run_with(move |m: Message| -> i32 { guard.tag() + m.value }, guard.tag()));
}
''', "E_MOVE", "use of moved value 'guard'"),
            ("wrong_param", '''fn main() {
    let server = Server { port: 1 };
    io::println(server.run_with(move |m: Wrong| -> i32 { m.value }, 2));
}
''', "E_TYPE", "expects Wrong but receives Message"),
            ("fnmut_inline", '''fn main() {
    var counter = Counter { n: 0 };
    let server = Server { port: 1 };
    io::println(server.run_with(move |m: Message| -> i32 { counter.bump() + m.value }, 2));
}
''', "E_TYPE", "a Fn callback must not mutate or consume its captures"),
        )
        for name, main_src, code, fragment in rejects:
            with self.subTest(reject=name):
                entry = self.put(f"{name}.sal", common + main_src)
                res = subprocess.run([SALUS, "check", entry], text=True, capture_output=True, timeout=10)
                self.assertEqual((res.returncode, res.stdout), (1, ""), res)
                self.assertIn(f"[{code}]", res.stderr)
                self.assertIn(fragment, res.stderr)

        # MLLP 원문: 문서용 Server.on_message를 빼면 136:21 E_TYPE으로 되돌아가고, 있으면 136행을 지나 144:21 E_MATCH에서 멈춘다.
        path = "docs/05-network-hl7.md"
        snippet = next(block for block in scan(ROOT)[1] if (block.path, block.line) == (path, 121))
        section = audit.documented_sections(ROOT)[(path, 121)]
        marker = {"path": path, "line": 121, "kind": snippet.kind, "mode": "normal", "detail": "normal", "expectations": []}
        mllp = (ROOT / "tests/doc/prelude/med/hl7/v2/mllp.sal").read_text(encoding="utf-8")
        rows = [row for row in mllp.splitlines(keepends=True) if "on_message" in row]
        self.assertEqual(len(rows), 1)
        without_on_message = self.put("mllp_no_on_message.sal", mllp.replace(rows[0], "", 1))
        stripped = dict(section, doc_modules=[dict(m, source=str(without_on_message)) if m["module"] == "med.hl7.v2.mllp"
                                              else m for m in section["doc_modules"]])
        before = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, stripped)
        after = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual((before["diagnostics"][0]["line"], before["diagnostics"][0]["column"],
                          before["diagnostics"][0]["code"]), (136, 21, "E_TYPE"), before)
        self.assertEqual((after["diagnostics"][0]["line"], after["diagnostics"][0]["column"],
                          after["diagnostics"][0]["code"]), (144, 21, "E_MATCH"), after)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_module_original_pacs_imports_resolve_documented_signatures_without_values(self):
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        cases = (
            ("README.md", 47, 50, 55,
             "fn observe(keys: MatchKeys, event: Event) -> Result<void> {\n"
             "    let quarantine: Quarantine = Quarantine::open(env::get(\"QUARANTINE_DIR\")?)?;\n"
             "    let workflow: WorkflowDb = WorkflowDb::open(env::get(\"WORKFLOW_DB\")?)?;\n"
             "    let scp: Scp = Scp::bind(\"0.0.0.0:11112\", ae: \"SALUS_GW\", tls: Tls::from_env()?)?;\n"
             "    Ok()\n}\n"),
            ("docs/06-pacs-3d.md", 77, 80, 82,
             "fn observe(query: Query, storage: sop::SopClass, syntax: ts::TransferSyntax) -> Result<void> {\n"
             "    let archive: Archive = Archive::open(\"/data/dicom\")?;\n"
             "    let index: Index = Index::open(\"postgres://pacs@localhost/pacs\")?;\n"
             "    let scp: Scp = Scp::bind(\"0.0.0.0:11112\", ae: \"MINI_PACS\", tls: Tls::from_env()?)?;\n"
             "    Ok()\n}\n"),
        )
        for path, line, start, end, witness in cases:
            with self.subTest(path=path):
                snippet = next(block for block in snippets if (block.path, block.line) == (path, line))
                modules = sections[(path, line)]["doc_modules"]
                args = [SALUS, "check", "--library", "--doc-omissions"]
                for module in modules:
                    args.extend(("--doc-module", f'{module["module"]}={ROOT / module["source"]}'))
                    if module.get("public"):
                        args.extend(("--doc-public", module["module"]))
                imports = snippet.lines[start - line:end - line + 1]
                source = "\n".join(["module proof;", *([""] * (start - 2)), *imports, witness])
                result = subprocess.run([*args, "--stdin", "projection.sal"], input=source, text=True,
                                        capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""), result)
                same = source.replace("import std.net.Tls;", "import std.net.Tls as Alias;\nimport std.net;")
                same += "fn use_same(value: Alias) -> net::Tls { value }\n"
                same = same.replace("Tls::from_env()", "Alias::from_env()")
                matched = subprocess.run([*args, "--stdin", "projection.sal"], input=same, text=True,
                                         capture_output=True, timeout=10)
                self.assertEqual((matched.returncode, matched.stdout, matched.stderr), (0, "", ""), matched)
                unregistered = subprocess.run([SALUS, "check", "--library", "--stdin", "projection.sal"], input=same,
                                              text=True, capture_output=True, timeout=10)
                self.assertEqual(unregistered.returncode, 1, unregistered)
                self.assertIn("[E_MODULE_UNSUPPORTED] import aliases", unregistered.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_module_registration_preserves_privacy_conflicts_and_command_isolation(self):
        base = self.put("med/demo.sal", "module med.demo; export struct Public; struct Private;\n")
        child = self.put("med/demo/part.sal", "module med.demo.part; export struct Marker; "
                         "export fn preserve(value: Marker) -> Marker { value }\n")
        other = self.put("med/demo/other.sal", "module med.demo.other; export struct Marker;\n")
        self.put("med/demo/unregistered.sal", "module med.demo.unregistered; export struct Marker;\n")
        entry = self.root / "proof.sal"
        options = ["--doc-module", f"med.demo={base}", "--doc-module", f"med.demo.part={child}",
                   "--doc-module", f"med.demo.other={other}", "--doc-public", "med.demo.part"]

        def check(code, opts=options):
            source = "module proof;\n" + code + "\nfn main() {}\n"
            return subprocess.run([SALUS, "check", "--library", *opts, "--stdin", entry],
                                  input=source, text=True, capture_output=True, timeout=10)

        valid = check("import med.demo.*; fn probe(a: Public, b: part::Marker) {}")
        self.assertEqual((valid.returncode, valid.stderr), (0, ""), valid)
        ignored = check("import med.unconfigured.unregistered;")
        self.assertEqual((ignored.returncode, ignored.stderr), (0, ""), ignored)
        equiv = check("import med.demo.{part as left}; import med.demo.part as right; "
                      "fn pass(a: left::Marker) -> right::Marker { left::preserve(a) }")
        self.assertEqual((equiv.returncode, equiv.stderr), (0, ""), equiv)
        diff = check("import med.demo.{part as left}; import med.demo.other as right; "
                     "fn wrong(a: left::Marker) -> right::Marker { a }")
        self.assertEqual(diff.returncode, 1, diff)
        self.assertIn("[E_TYPE]", diff.stderr)
        for code, expected in (
            ("import med.demo.{Private};", "[E_MODULE_PRIVATE] `Private`"),
            ("import med.demo.{other};", "[E_MODULE_PRIVATE] `other`"),
            ("import med.demo.{unknown};", "[E_NAME] module `med.demo` has no member `unknown`"),
            ("import med.demo.{unregistered};", "[E_NAME] module `med.demo` has no member `unregistered`"),
            ("import med.demo.{part as io};", "[E_NAME] selected import `io` conflicts with a built-in name"),
            ("import med.demo.{part, part};", "[E_NAME] selected import `part` conflicts"),
            ("import med.demo.{part}; import med.demo.other as part;", "[E_MODULE_QUALIFIER] module qualifier `part`"),
            ("import med.demo.other as part; import med.demo.{part};", "[E_NAME] selected import `part` conflicts"),
            ("import med.demo.{part}; struct part;", "[E_NAME] selected import `part` conflicts"),
            ("import med.demo.unregistered as nope;", "[E_NAME] module `med.demo` has no member `unregistered`"),
            ("import med.unconfigured.unregistered as nope;", "[E_MODULE_UNSUPPORTED] import aliases"),
            ("import med.unregistered.{X};", "[E_MODULE_UNSUPPORTED] selected imports"),
        ):
            with self.subTest(code=code):
                rejected = check(code)
                self.assertEqual((rejected.returncode, rejected.stdout), (1, ""), rejected)
                self.assertIn(expected, rejected.stderr)

        base.write_text("module med.demo; export fn part() {}\n", encoding="utf-8")
        conflict = check("import med.demo.{part};")
        self.assertEqual(conflict.returncode, 1, conflict)
        self.assertIn("[E_NAME] module `med.demo` exports both a member and a submodule named `part`", conflict.stderr)
        child.write_text("module med.demo.other; export struct Marker;\n", encoding="utf-8")
        wrong_name = check("import med.demo.part as part;")
        self.assertEqual(wrong_name.returncode, 1, wrong_name)
        self.assertIn(f"{child}:1:8: [E_MODULE_NAME]", wrong_name.stderr)
        for opts, reason in (
            ([*options, "--doc-module", f"med.demo={base}"], "duplicate --doc-module"),
            ([*options, "--doc-prelude", f"med.demo={base}"], "duplicate documentation module"),
            (["--doc-module", f"med.demo.part={child}", "--doc-public", "med.demo.part"], "immediate parent"),
            (["--doc-module", f"med.geometry={base}"], "cannot replace the med.geometry standard module"),
            (["--doc-module", f"med..demo={base}"], "expects a library module"),
        ):
            with self.subTest(reason=reason):
                invalid = check("", opts)
                self.assertEqual(invalid.returncode, 2, invalid)
                self.assertIn(reason, invalid.stderr)

        entry.write_text("module proof; import med.demo.{part}; fn main() {}\n", encoding="utf-8")
        for action in (["check"], ["run"], ["build", "-o", self.root / "executable"]):
            rejected = subprocess.run([SALUS, *action, entry], text=True, capture_output=True, timeout=10)
            self.assertEqual(rejected.returncode, 1, rejected)
            self.assertIn("[E_MODULE_UNSUPPORTED] selected imports", rejected.stderr)
        file_check = subprocess.run([SALUS, "check", "--library", *options, entry], text=True,
                                    capture_output=True, timeout=10)
        self.assertEqual(file_check.returncode, 2, file_check)
        self.assertIn("require check --library --stdin", file_check.stderr)

    def test_external_module_manifest_validates_public_parents_and_fixture_paths(self):
        self.put("tests/doc/prelude/tiny.sal", "module med.tiny; export struct Witness;\n")
        config = self.put("tests/doc/prelude/sections.json", "[]")
        tiny = {"module": "med.tiny", "source": "tests/doc/prelude/tiny.sal"}
        for modules, message in (
            ([tiny, tiny], "duplicate external module fixture"),
            ([dict(tiny, public=True)], "needs its immediate parent"),
            ([dict(tiny, source="README.md")], "out-of-scope document fixture"),
            ([dict(tiny, module="med.geometry")], "invalid external module name"),
        ):
            with self.subTest(message=message):
                config.write_text(json.dumps([{"path": "README.md", "line": 1, "doc_modules": modules}]), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, message):
                    audit.documented_sections(self.root)

    def test_receiver_manifest_requires_struct_fields_and_registered_imports(self):
        self.put("tests/doc/prelude/tiny.sal", "module med.tiny; export struct Witness;\n")
        config = self.put("tests/doc/prelude/sections.json", "[]")
        base = {"path": "README.md", "line": 1, "doc_modules": [
            {"module": "med.tiny", "source": "tests/doc/prelude/tiny.sal"}]}
        receiver = {"name": "Probe", "fields": {"entry": "Witness"},
                    "module": "med.tiny", "members": ["Witness"]}
        for changes in ({"name": "v::Probe"}, {"fields": {}}, {"fields": {"entry": "Witness; fn other() {}"}},
                        {"module": []}, {"module": "med.other"}, {"members": ["Witness", "Witness"]}):
            with self.subTest(changes=changes):
                section = dict(base, receiver=dict(receiver, **changes))
                config.write_text(json.dumps([section]), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "invalid document receiver fixture"):
                    audit.documented_sections(self.root)

    def test_document_imports_require_registered_modules_and_unique_identifiers(self):
        self.put("tests/doc/prelude/tiny.sal", "module med.tiny; export struct Witness;\n")
        config = self.put("tests/doc/prelude/sections.json", "[]")
        base = {"path": "README.md", "line": 1, "doc_modules": [
            {"module": "med.tiny", "source": "tests/doc/prelude/tiny.sal"}]}
        for imports in ([], {}, {"med.other": ["Witness"]}, {"med.tiny": []},
                        {"med.tiny": ["Witness", "Witness"]}, {"med.tiny": ["Witness as V"]}):
            with self.subTest(imports=imports):
                config.write_text(json.dumps([dict(base, doc_imports=imports)]), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "invalid document imports"):
                    audit.documented_sections(self.root)

    def test_module_imports_require_registered_unique_names_without_other_contexts(self):
        self.put("tests/doc/prelude/tiny.sal", "module med.tiny; export struct Witness;\n")
        config = self.put("tests/doc/prelude/sections.json", "[]")
        base = {"path": "README.md", "line": 1, "snippet_sha256": "0" * 64, "doc_modules": [
            {"module": "med.tiny", "source": "tests/doc/prelude/tiny.sal"}]}
        config.write_text(json.dumps([dict(base, module_imports=["med.tiny"])]), encoding="utf-8")
        self.assertEqual(audit.documented_sections(self.root)[("README.md", 1)]["module_imports"], ["med.tiny"])
        for section in (dict(base, module_imports=[]), dict(base, module_imports="med.tiny"),
                        dict(base, module_imports=["med.other"]), dict(base, module_imports=["med.tiny", "med.tiny"]),
                        dict(base, module_imports=["med.tiny"], doc_imports={"med.tiny": ["Witness"]}),
                        dict(base, module_imports=["med.tiny"], parameters="value: i32")):
            with self.subTest(section=section):
                config.write_text(json.dumps([section]), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "invalid document module imports"):
                    audit.documented_sections(self.root)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_module_imports_add_a_wrapper_import_only_to_module_blocks_that_lack_it(self):
        self.put("tiny.sal", "module med.tiny; export struct Witness;\n")
        modules = [{"module": "med.tiny", "source": "tiny.sal"}]
        section = {"path": "README.md", "line": 1, "doc_modules": modules, "module_imports": ["med.tiny"]}

        def check(text, context):
            snippet = self.snippet("```salus\n" + text + "\n```\n")
            marker = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind, "mode": "normal",
                      "detail": "normal", "expectations": []}
            return audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {}, context)

        block = "fn use_witness(value: &tiny::Witness) {}"
        linked = check(block, section)
        self.assertEqual((linked["status"], linked["module_imports"]), ("accepted", ["med.tiny"]), linked)
        unlinked = check(block, {key: value for key, value in section.items() if key != "module_imports"})
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in unlinked["diagnostics"]], [(2, "E_NAME", "source")])
        # 합성 import가 실패하면 그 진단은 원문이 아니라 래퍼에 속한다.
        failed = check(block, dict(section, doc_modules=[{"module": "med.tiny", "source": "missing.sal"}]))
        self.assertEqual([(d["code"], d["origin"]) for d in failed["diagnostics"]], [("E_MODULE_NOT_FOUND", "wrapper")])
        for text, message in (("let value: i32 = 1;", "need a standalone module block"),
                              ("import med.tiny;\n" + block, "repeat an original import")):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, message):
                check(text, section)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_fhir_await_line_in_a_minimal_shared_receiver_context(self):
        snippet = next(item for item in scan(ROOT)[1] if item.path == "docs/05-network-hl7.md" and item.line == 121)
        marker = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind,
                  "mode": "normal", "detail": "normal", "expectations": []}
        original = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(original["status"], "blocked", original)
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in original["diagnostics"]],
                         [(127, 27, "E_MODULE_UNSUPPORTED", "source")])

        prefix = '''module interface.adt;
struct AdtA01 { n: i32; }
struct Patient { n: i32; }
struct Client {
    async fn upsert(&self, patient: Patient) -> Result<void> {
        time::sleep_until(1).await;
    }
}
fn adt_to_patient(adt: &AdtA01) -> Result<Patient> { Result::Ok(Patient { n: adt.n }) }
async fn handle() -> Result<void> {
    let fhir = Client {};
    let adt = AdtA01 { n: 1 };
'''.splitlines()
        line = 141
        call = snippet.lines[line - snippet.line]
        source = "\n".join([*prefix, *([""] * (line - len(prefix) - 1)), call, "}", ""])
        command = [SALUS, "check", "--library", "--stdin", snippet.path]
        accepted = subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, "", ""))
        without_await = subprocess.run(command, input=source.replace(").await?;", ")?;"),
                                       text=True, capture_output=True, timeout=10)
        self.assertEqual((without_await.returncode, without_await.stdout), (1, ""))
        self.assertIn(f"{snippet.path}:{line}:{call.index('upsert') + 1}: [E_TYPE]", without_await.stderr)
        self.assertIn("await the call directly", without_await.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_finite_checks_with_comparable_test_helpers(self):
        def original_lines(path, *rows):
            lines = (ROOT / path).read_text(encoding="utf-8").splitlines()
            return {row: lines[row - 1] for row in rows}

        def source_at(prefix, fragments):
            lines = prefix.strip().splitlines()
            for row, fragment in fragments.items():
                self.assertLess(len(lines), row)
                lines.extend([""] * (row - len(lines) - 1))
                lines.extend(fragment.splitlines())
            return "\n".join(lines) + "\n"

        regulatory = original_lines("docs/07-regulatory.md", 120, 139, 140)
        infusion = original_lines("examples/infusion_rate.sal", 50, 87, 88)
        helpers = """module proof;
struct Observation {
    invalid: bool;
    fn is_err(&self) -> bool { self.invalid }
}
"""
        regulatory_source = source_at(helpers + "fn check_rate(r: f64[mL/h]) -> Observation {", {
            120: regulatory[120] + """
        return Observation { invalid: true };
    }
    Observation { invalid: false }
}
fn main() {
""",
            139: regulatory[139],
            140: regulatory[140] + """
    assert(check_rate(-f64::INFINITY as f64[mL/h]).is_err());
    assert(check_rate(-1.0[mL/h]).is_err());
    assert(!check_rate(0.0[mL/h]).is_err());
    assert(!check_rate(-0.0[mL/h]).is_err());
}
""",
        })
        infusion_source = source_at(helpers + """
struct Dose {
    fn new(r: f64[mg/kg/h]) -> Observation {
        Observation { invalid: !r.is_finite() || r < 0.0[mg/kg/h] }
    }
}
""", {
            49: "fn raw_rate(r: f64[mL/h]) -> f64[mL/h]",
            50: infusion[50] + """
{
    r
}
fn main() {
    assert(raw_rate(-0.0[mL/h]) == 0.0[mL/h]);
    assert(raw_rate(1.0[mL/h]) == 1.0[mL/h]);
""",
            87: infusion[87],
            88: infusion[88] + """
    assert(Dose::new(-f64::INFINITY as f64[mg/kg/h]).is_err());
    assert(!Dose::new(0.0[mg/kg/h]).is_err());
}
""",
        })
        for label, source, original in (
            ("regulatory", regulatory_source, regulatory),
            ("infusion", infusion_source, infusion),
        ):
            with self.subTest(example=label):
                for row, line in original.items():
                    self.assertEqual(source.splitlines()[row - 1], line)
                entry = self.put(label + ".sal", source)
                for engine in ("ast", "mir"):
                    result = subprocess.run([SALUS, "run", "--engine", engine, entry],
                                            capture_output=True, text=True, timeout=10)
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""), result)
                binary = self.root / label
                build = subprocess.run([SALUS, "build", "-o", binary, entry],
                                       capture_output=True, text=True, timeout=30)
                self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""), build)
                result = subprocess.run([binary], capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""), result)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_match_binding_lines_and_their_separate_contexts(self):
        snippets = scan(ROOT)[1]
        hl7 = next(block for block in snippets if (block.path, block.line) == ("docs/05-network-hl7.md", 121))
        gateway = next(block for block in snippets if block.path == "examples/radiology_gateway.sal")
        modules = audit.documented_sections(ROOT)[(hl7.path, hl7.line)]["doc_modules"]
        head = '''module proof;
import med.hl7.v2.{Message, Ack};
import med.hl7.v2.v251 as v251;
fn event(message: v251::Message) -> str { "event" }
fn decide(msg: Message, message: v251::Message) -> Result<Ack> {
    match message {
'''.splitlines()
        original = hl7.lines[144 - hl7.line]
        source = "\n".join([*head, *([""] * (143 - len(head))), original, "    }", "}", ""])
        command = [SALUS, "check", "--library", "--doc-omissions", *self.doc_module_options(modules),
                   "--stdin", hl7.path]
        missing_method = subprocess.run(command, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((missing_method.returncode, missing_method.stdout), (1, ""), missing_method)
        self.assertIn(f"{hl7.path}:144:{original.index('event()') + 1}: [E_NAME]", missing_method.stderr)
        typed = subprocess.run(command, input=source.replace("other.event()", "event(other)"),
                               text=True, capture_output=True, timeout=10)
        self.assertEqual((typed.returncode, typed.stdout, typed.stderr), (0, "", ""))

        head = '''module proof;
struct Envelope;
struct Ack { reason: str; fn reject(msg: &Envelope, reason: str) -> Ack { Ack { reason } } }
fn decide(msg: Envelope, code: i32) -> Result<Ack> {
    match code {
        0 => Ok(Ack { reason: "accepted" }),
'''.splitlines()
        original = gateway.lines[134 - gateway.line]
        source = "\n".join([*head, *([""] * (133 - len(head))), original, "    }", "}", '''
fn main() -> Result<void> {
    let rejected = decide(Envelope {}, 7)?;
    io::println(rejected.reason);
    let accepted = decide(Envelope {}, 0)?;
    io::println(accepted.reason);
    Ok(())
}
'''])
        self.assertEqual(source.splitlines()[133], original)
        command = [SALUS, "check", "--library", "--stdin", gateway.path]
        wrapped = source.replace("=> return ", "=> { return ").replace('")),   //', '")); },   //')
        for key, witness in (("unbraced", source), ("braced", wrapped)):
            with self.subTest(form=key):
                accepted = subprocess.run(command, input=witness, text=True, capture_output=True, timeout=10)
                self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, "", ""))
                entry = self.put(key + ".sal", witness)
                expected = (0, "지원하지 않는 ORC-1 7\naccepted\n", "")
                for engine in ("ast", "mir"):
                    run = subprocess.run([SALUS, "run", "--engine", engine, entry],
                                         text=True, capture_output=True, timeout=10)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), expected, engine)
                native = self.root / key
                build = subprocess.run([SALUS, "build", "-o", native, entry], text=True, capture_output=True, timeout=30)
                self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
                run = subprocess.run([native], text=True, capture_output=True, timeout=10)
                self.assertEqual((run.returncode, run.stdout, run.stderr), expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_hl7_and_fhir_explicit_method_calls_with_nominal_context(self):
        path = "docs/05-network-hl7.md"
        snippets = {block.line: block for block in scan(ROOT)[1] if block.path == path}
        call = snippets[121].lines[139 - 121]
        modules = audit.documented_sections(ROOT)[(path, 121)]["doc_modules"]
        alternative = self.put("med/hl7/v2/v231.sal", '''module med.hl7.v2.v231;
export struct AdtA01;
export enum Message { AdtA01(AdtA01) }
''')
        commands = [SALUS, "check", "--library", "--doc-omissions", *self.doc_module_options(modules),
                    "--doc-module", f"med.hl7.v2.v231={alternative}"]
        prefix = '''module proof;
import med.hl7.v2.Message;
import med.hl7.v2.v251 as v251;
import med.hl7.v2.v231 as v231;
fn accept(adt: &v251::AdtA01) {}
fn check(msg: &Message) -> Result<void> {
'''.splitlines()
        body = "\n".join([*prefix, *([""] * (138 - len(prefix))), call,
                          "v251::Message::AdtA01(adt) => accept(&adt)", "}", "Ok(())", "}", ""])
        positive = subprocess.run([*commands, "--stdin", path], input=body, text=True, capture_output=True, timeout=10)
        self.assertEqual((positive.returncode, positive.stdout, positive.stderr), (0, "", ""))
        result_pattern = body.replace("()? {", "() {").replace(
            "v251::Message::AdtA01(adt) => accept(&adt)",
            "Result::Ok(v251::Message::AdtA01(adt)) => accept(&adt), Result::Err(_) => {}")
        typed_result = subprocess.run([*commands, "--stdin", path], input=result_pattern, text=True,
                                      capture_output=True, timeout=10)
        self.assertEqual((typed_result.returncode, typed_result.stdout, typed_result.stderr), (0, "", ""))
        for arm, message in (("v231::Message::AdtA01(adt)", "expected a variant of `v251::Message`"),
                             ("Result::Ok(adt)", "expected a variant of `v251::Message`")):
            invalid = subprocess.run([*commands, "--stdin", path], text=True, capture_output=True, timeout=10,
                                     input=body.replace("v251::Message::AdtA01(adt)", arm))
            self.assertEqual((invalid.returncode, invalid.stdout), (1, ""), invalid)
            self.assertIn(f"{path}:140:1: [E_TYPE]", invalid.stderr)
            self.assertIn(message, invalid.stderr)
        wrong_result = body + "fn mismatched(msg: &Message) -> Result<Message> { msg.typed::<v251::Message>() }\n"
        invalid = subprocess.run([*commands, "--stdin", path], input=wrong_result, text=True,
                                 capture_output=True, timeout=10)
        self.assertEqual((invalid.returncode, invalid.stdout), (1, ""), invalid)
        self.assertIn("[E_TYPE]", invalid.stderr)
        self.assertIn("expects Result<med.hl7.v2::Message> but receives Result<med.hl7.v2.v251::Message>", invalid.stderr)
        denied = subprocess.run([SALUS, "check", "--library", ROOT / "tests/doc/prelude/med/hl7/v2.sal"],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(denied.returncode, 1, denied.stderr)
        self.assertIn("[E_SYNTAX]", denied.stderr)

        rest = snippets[197]
        call = rest.lines[200 - 197]
        self.put("r4.sal", "module r4; export struct Observation;\n")
        prefix = '''module proof;
import r4;
struct Client {
    fn search<T>(&self) -> Result<T?> { Ok(None) }
}
fn check(fhir: &Client) -> Result<void> {
'''.splitlines()
        source = "\n".join([*prefix, *([""] * (199 - len(prefix))), call + ";",
                            "let typed: Result<r4::Observation?> = labs;", "let _ = typed;", "Ok(())", "}", ""])
        linked = subprocess.run([SALUS, "check", "--library", "--stdin", self.root / "rest.sal"], input=source,
                                text=True, capture_output=True, timeout=10)
        self.assertEqual((linked.returncode, linked.stdout, linked.stderr), (0, "", ""))
        marker = {"path": path, "line": rest.line, "kind": rest.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        original = audit.check_snippet(ROOT, SALUS, rest, marker, self.grammar, [], {})
        self.assertEqual(original["status"], "blocked", original)
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in original["diagnostics"]],
                         [(197, 12, "E_NAME")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_module_constants_keep_original_pacs_lines_and_opaque_types(self):
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        for path, line, start, end, declaration in (
            ("README.md", 47, 64, 64,
             "struct Probe { fn accept(self, value: [sop::SopClass; 2]) {} }"),
            ("docs/06-pacs-3d.md", 77, 89, 90,
             "struct Probe { fn accept(self, value: sop::StorageSopClasses) -> Probe { self } "
             "fn accept_transfer_syntaxes(self, options: ts::PreferredLosslessSyntaxes) {} }"),
        ):
            with self.subTest(path=path):
                fragment = next(block for block in snippets if (block.path, block.line) == (path, line))
                section = sections[(path, line)]
                args = [SALUS, "check", "--library", "--doc-omissions"]
                imports = [row for row in fragment.lines if row.startswith("import ")]
                for module in section["doc_modules"]:
                    args.extend(("--doc-module", f'{module["module"]}={ROOT / module["source"]}'))
                    if module.get("public"):
                        args.extend(("--doc-public", module["module"]))
                prefix = ["module proof;", *imports, declaration]
                if path == "README.md":
                    prefix.append("fn openings() -> Result<void> {")
                    prefix += [""] * (59 - len(prefix))
                    prefix.extend(fragment.lines[60 - line:62 - line])
                    prefix.append("}")
                prefix += [""] * (start - 2 - len(prefix))
                prefix.append("fn probe() { Probe {}")
                exact = fragment.lines[start - line:end - line + 1]
                project = "\n".join([*prefix, *exact, "; }", ""])
                for control, status, diagnostic in (
                    (project, 0, ""),
                    (project.replace("sop::SopClass; 2", "sop::SopClass; 3")
                     .replace("value: sop::StorageSopClasses", "value: sop::SopClass"), 1, "[E_TYPE]"),
                ):
                    check = subprocess.run([*args, "--stdin", "projection.sal"], input=control,
                                           text=True, capture_output=True, timeout=10)
                    self.assertEqual((check.returncode, check.stdout), (status, ""), check.stderr)
                    self.assertIn(diagnostic, check.stderr)
                    if status == 0:
                        self.assertEqual(check.stderr, "")
                    else:
                        self.assertIn(f"projection.sal:{start}:", check.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_scp_accept_line_takes_only_its_documented_argument_and_returns_scp(self):
        # 원문 .accept 줄을 같은 행에 두고 등록된 문서용 Scp로 검사한다. 반환 타입 Scp를 요구해 연쇄 수신자를 확인한다.
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        for path, line, row, argument, rejected in (
            ("README.md", 47, 64, "[sop::CT_IMAGE_STORAGE, sop::MR_IMAGE_STORAGE]",
             ("sop::STORAGE_ALL", '["CT", "MR"]')),
            ("docs/06-pacs-3d.md", 77, 89, "sop::STORAGE_ALL",
             ("[sop::CT_IMAGE_STORAGE, sop::MR_IMAGE_STORAGE]", "ts::PREFERRED_LOSSLESS", '"CT"')),
        ):
            with self.subTest(path=path):
                fragment = next(block for block in snippets if (block.path, block.line) == (path, line))
                original = fragment.lines[row - line]
                self.assertIn(f".accept({argument})", original)
                imports = [text for text in fragment.lines if text.startswith("import ")]
                prefix = ["module proof;", *imports]
                prefix += [""] * (row - 2 - len(prefix))
                body = "\n".join([*prefix, "fn probe(scp: Scp) -> Scp { scp", original, "}", ""])
                args = [SALUS, "check", "--library", "--doc-omissions",
                        *self.doc_module_options(sections[(path, line)]["doc_modules"]), "--stdin", "projection.sal"]
                valid = subprocess.run(args, input=body, text=True, capture_output=True, timeout=10)
                self.assertEqual((valid.returncode, valid.stdout, valid.stderr), (0, "", ""), valid)
                for other in rejected:
                    with self.subTest(argument=other):
                        control = body.replace(f".accept({argument})", f".accept({other})", 1)
                        check = subprocess.run(args, input=control, text=True, capture_output=True, timeout=10)
                        self.assertEqual((check.returncode, check.stdout), (1, ""), check.stderr)
                        self.assertIn(f"projection.sal:{row}:", check.stderr)
                        self.assertIn("[E_TYPE]", check.stderr)

    def test_split_pacs_declarations_keep_one_scp_bind_signature(self):
        # 두 문서의 med.pacs 선언 파일은 accept만 다르다. bind가 어긋나면 두 원문이 서로 다른 서명으로 검사된다.
        sections = audit.documented_sections(ROOT)
        binds = []
        for key in (("README.md", 47), ("docs/06-pacs-3d.md", 77)):
            source = next(module["source"] for module in sections[key]["doc_modules"] if module["module"] == "med.pacs")
            rows = [row.strip() for row in (ROOT / source).read_text(encoding="utf-8").splitlines() if "fn bind(" in row]
            self.assertEqual(len(rows), 1, (source, rows))
            binds.append((source, rows[0]))
        self.assertNotEqual(binds[0][0], binds[1][0])
        self.assertEqual(binds[0][1], binds[1][1], binds)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_pacs_servers_pass_accept_and_record_whether_borrow_markers_are_reached(self):
        sections = audit.documented_sections(ROOT)
        snippets = scan(ROOT)[1]
        items = {(item["path"], item["line"]): item for item in markers.check(ROOT, snippets)[0]["items"]}
        # 문서용 Quarantine에서 공유 수신자 put만 뺀 사본이다. README 65행 표지의 일치가 이 선언에 기대는지 대조한다.
        store = (ROOT / "tests/doc/prelude/med/pacs/store.sal").read_text(encoding="utf-8")
        rows = [row for row in store.splitlines(keepends=True) if "fn put(" in row and "Result<StoredInstance>" in row]
        self.assertEqual(len(rows), 1, "문서용 Quarantine.put 선언이 없다")
        unput = self.put("store.sal", store.replace(rows[0], "", 1))
        readme = sections[("README.md", 47)]
        without_put = dict(readme, doc_modules=[dict(module, source=str(unput)) if module["module"] == "med.pacs.store"
                                                else module for module in readme["doc_modules"]])
        for path, line, context, expected_diagnostics, status, reached in (
            # README: .accept를 지나 65행에서 지역 quarantine의 공유 대여 캡처가 표지대로 E_BORROW다.
            ("README.md", 47, readme,
             [((65, 19, "E_BORROW"), "an async closure cannot capture a borrow of `quarantine`")],
             "expected-errors", {65: "matched"}),
            # put이 없으면 67행 호출 위치에서 없는 메서드의 E_NAME으로 막히고 65행 표지에 닿지 않는다(ANO-011 수정).
            ("README.md", 47, without_put,
             [((67, 37, "E_NAME"), "med.pacs.store::Quarantine has no method `.put()`")],
             "blocked", {65: "missing"}),
            # §6.2: .accept_transfer_syntaxes·.allow_callers를 지나 92·97행 표지 두 개가 모두 E_BORROW로 일치한다.
            ("docs/06-pacs-3d.md", 77, sections[("docs/06-pacs-3d.md", 77)],
             [((92, 19, "E_BORROW"), "an async closure cannot capture a borrow of `archive`"),
              ((97, 18, "E_BORROW"), "an async closure cannot capture a borrow of `index`")],
             "expected-errors", {92: "matched", 97: "matched"}),
        ):
            with self.subTest(path=path, status=status):
                snippet = next(block for block in snippets if (block.path, block.line) == (path, line))
                audit.section_for(snippet, sections)
                result = audit.check_snippet(ROOT, SALUS, snippet, items[(path, line)], self.grammar, [], {}, context)
                self.assertEqual(result["status"], status, result)
                self.assertEqual(len(result["diagnostics"]), len(expected_diagnostics), result["diagnostics"])
                for head, (first, message) in zip(result["diagnostics"], expected_diagnostics):
                    self.assertEqual((head["line"], head["column"], head["code"], head["origin"]), (*first, "source"))
                    self.assertIn(message, head["message"])
                self.assertEqual({e["line"]: e["status"] for e in result["expectations"]}, reached)
                self.assertEqual({e["code"] for e in result["expectations"]}, {"E_BORROW"})

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_fhir_conversion_resolves_v251_only_through_its_registered_module_import(self):
        path, line = "docs/05-network-hl7.md", 165
        sections = audit.documented_sections(ROOT)
        snippet = next(block for block in scan(ROOT)[1] if (block.path, block.line) == (path, line))
        section = audit.section_for(snippet, sections)
        self.assertEqual(section["module_imports"], ["med.hl7.v2.v251"])
        marker = {"path": path, "line": line, "kind": snippet.kind, "mode": "normal",
                  "detail": "normal", "expectations": []}
        renamed = self.put("v251.sal", (ROOT / "tests/doc/prelude/med/hl7/v2/v251.sal")
                           .read_text(encoding="utf-8").replace("AdtA01", "AdtA02"))
        unlinked = {key: value for key, value in section.items() if key != "module_imports"}
        moved = dict(section, doc_modules=[{"module": "med.hl7.v2.v251", "source": str(renamed)}])
        for context, expected, message in (
            # 같은 서명의 v251::AdtA01(24열)을 지나 등록하지 않은 r4::Patient(42열)에서 멈춘다.
            (section, (167, 42), "unknown type `r4::Patient`"),
            (unlinked, (167, 24), "unknown type `v251::AdtA01`; `v251` is not the qualifier"),
            (moved, (167, 24), "module `med.hl7.v2.v251` has no struct or enum `AdtA01`"),
        ):
            with self.subTest(expected=message):
                result = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, context)
                self.assertEqual(result["status"], "blocked", result)
                head = result["diagnostics"][0]
                self.assertEqual((head["line"], head["column"], head["code"], head["origin"]),
                                 (*expected, "E_NAME", "source"), head)
                self.assertIn(message, head["message"])
        linked = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {}, section)
        self.assertEqual(linked["snippet_sha256"], section["snippet_sha256"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_external_module_opaque_constant_is_only_for_registered_document_source(self):
        fixture = self.root / "opaque.sal"
        fixture.write_text("module med.opaque; export struct Shape; export const VALUE: Shape = ...;\n")
        entry = self.root / "proof.sal"
        flags = [SALUS, "check", "--library", "--doc-omissions", "--doc-module", f"med.opaque={fixture}"]
        consumer = ("module proof; import med.opaque.{Shape, VALUE as X}; "
                    "fn take(value: Shape) {} fn use_value() { take(X); }\n")
        allowed = subprocess.run([*flags, "--stdin", entry], input=consumer, text=True, capture_output=True, timeout=10)
        self.assertEqual((allowed.returncode, allowed.stdout, allowed.stderr), (0, "", ""), allowed.stderr)
        for argv, text in (([SALUS, "check", "--library", fixture], None),
                           ([*flags, "--stdin", entry], fixture.read_text())):
            rejected = subprocess.run(argv, input=text, text=True, capture_output=True, timeout=10)
            self.assertEqual((rejected.returncode, rejected.stdout), (1, ""), rejected.stderr)
            self.assertIn("[E_SYNTAX]", rejected.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_infusion_rate_module_constant_uses_original_typed_declaration(self):
        original = (ROOT / "examples/infusion_rate.sal").read_text().splitlines()[26]
        self.assertEqual(original, "export const MAX_RATE: f64[mL/h] = 999.9[mL/h];")
        (self.root / "limit.sal").write_text("module limit;\n" + "\n" * 25 + original + "\n")
        entry = self.root / "entry.sal"
        entry.write_text("module proof; import limit; fn main() { io::println(limit::MAX_RATE); }\n")
        expected = (0, "999.9 mL/h\n", "")
        for engine in ("ast", "mir"):
            ran = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True, capture_output=True, timeout=10)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), expected)
        binary = self.root / "main"
        built = subprocess.run([SALUS, "build", "-o", binary, entry], text=True, capture_output=True, timeout=30)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))
        ran = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_struct_update_preserves_the_original_fhir_and_volume_lines(self):
        snippets = scan(ROOT)[1]
        fhir = next(s for s in snippets if (s.path, s.line) == ("docs/05-network-hl7.md", 165))
        volume = next(s for s in snippets if (s.path, s.line) == ("docs/06-pacs-3d.md", 192))
        (self.root / "probe").mkdir()
        (self.root / "probe/r4.sal").write_text(
            "module probe.r4; export struct Patient { export index: i32; export label: str; "
            "export fn default() -> Patient { Patient { index: 0, label: \"inherited\" } } }\n")
        for snippet, first, last, header, tail, expected in (
            (fhir, 172, 172,
             ["module witness;", "import probe.r4;", "fn main() {", "    let patient = r4::Patient { index: 12,"],
             ["    };", "    io::println(patient.index);", "    io::println(patient.label);", "}"],
             "12\ninherited\n"),
            (volume, 194, 196,
             ["module witness;", "enum TiltPolicy { Resample, Keep }",
              "struct VolumeOptions { spacing_tolerance: f64[mm]; gantry_tilt: TiltPolicy; inherited: bool;",
              "    fn default() -> VolumeOptions { "
              "VolumeOptions { spacing_tolerance: 1[mm], gantry_tilt: TiltPolicy::Keep, inherited: true } }",
              "}", "fn main() {", "    let options = VolumeOptions {"],
             ["    };", "    io::println(options.spacing_tolerance);",
              "    match options.gantry_tilt { TiltPolicy::Resample => io::println(true), "
              "TiltPolicy::Keep => io::println(false) };", "    io::println(options.inherited);", "}"],
             "0.01 mm\ntrue\ntrue\n"),
        ):
            with self.subTest(path=snippet.path):
                prefix = [*header[:-1], *([""] * (first - 1 - len(header))), header[-1]]
                exact = snippet.lines[first - snippet.line:last - snippet.line + 1]
                source = "\n".join([*prefix, *exact, *tail, ""])
                self.assertEqual(source.splitlines()[first - 1:last], exact)
                entry = self.root / "entry.sal"
                entry.write_text(source)
                for engine in ("ast", "mir"):
                    run = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True,
                                         capture_output=True, timeout=10)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))
                native = self.root / "native"
                build = subprocess.run([SALUS, "build", "-o", native, entry], text=True, capture_output=True, timeout=30)
                self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
                run = subprocess.run([native], text=True, capture_output=True, timeout=10)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_struct_update_does_not_hide_the_next_fhir_original_diagnostic(self):
        snippet = next(s for s in scan(ROOT)[1] if (s.path, s.line) == ("docs/05-network-hl7.md", 165))
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                  "mode": "normal", "detail": "normal", "expectations": []}
        result = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual(result["status"], "blocked", result)
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in result["diagnostics"]],
                         [(167, 24, "E_NAME", "source")])
        self.assertIn("unknown type `v251::AdtA01`", result["diagnostics"][0]["message"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_owned_async_move_executes_original_mllp_handler_opening_in_a_witness(self):
        snippet = next(s for s in scan(ROOT)[1] if (s.path, s.line) == ("docs/05-network-hl7.md", 121))
        exact = snippet.lines[137 - snippet.line:139 - snippet.line]
        prefix = ["module witness;", "struct Message { label: str; value: i32; }",
                  "async fn main() {", "    let handler = move |msg: Message| {",
                  "        let fhir = String::from(msg.label);", "        {"]
        tail = ["            time::sleep_until(1).await;", "            let byte = u8::try_from(msg.value)?;",
                "            io::println(fhir);", "            Ok(byte)", "        }", "        }", "    };",
                '    let first = handler(Message { label: "first", value: -1 });',
                '    let second = handler(Message { label: "second", value: 7 });',
                '    io::println("created");',
                '    match second.await { Ok(v) => io::println(v), Err(_) => io::println("unexpected") };',
                '    match first.await { Ok(_) => io::println("unexpected"), Err(_) => io::println("failed") };', "}"]
        source = "\n".join([*prefix, *([""] * (136 - len(prefix))), *exact, *tail, ""])
        self.assertEqual(source.splitlines()[136:138], exact)
        entry = self.root / "mllp_witness.sal"
        entry.write_text(source)
        expected = (0, "created\nsecond\n7\nfailed\n", "")
        for engine in ("ast", "mir"):
            run = subprocess.run([SALUS, "run", "--engine", engine, entry], text=True, capture_output=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
        binary = self.root / "native"
        build = subprocess.run([SALUS, "build", "-o", binary, entry], text=True, capture_output=True, timeout=30)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, "", ""))
        run = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout, run.stderr), expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_omissions_are_limited_to_the_explicit_document_prelude(self):
        fixture = ROOT / "tests/doc/prelude/med/doc_ownership.sal"
        entry = self.root / "proof.sal"
        options = [SALUS, "check", "--library", "--doc-prelude", f"med.doc_ownership={fixture}"]
        options += ["--stdin", entry]
        source = ("module proof; import med.doc_ownership.{Series, Volume};\n"
                  "fn read(series: &Series) -> Result<Volume> { Volume::load(series) }\n")
        # 생략은 일반 로딩에서 거부되고, 지정한 문서 전용 프렐류드만 옵션을 받는다.
        normal = subprocess.run(options, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual(normal.returncode, 1, normal)
        self.assertIn(f"{fixture}:3:", normal.stderr)
        self.assertIn("[E_SYNTAX]", normal.stderr)

        options.insert(3, "--doc-omissions")
        enabled = subprocess.run(options, input=source, text=True, capture_output=True, timeout=10)
        self.assertEqual((enabled.returncode, enabled.stdout, enabled.stderr), (0, "", ""))
        other = self.put("other.sal", "module other; export fn omitted() -> i32 { ... }\n")
        linked = subprocess.run(options, input=source.replace("module proof;", "module proof; import other;"),
                                text=True, capture_output=True, timeout=10)
        self.assertEqual(linked.returncode, 1, linked)
        self.assertIn(f"{other}:1:", linked.stderr)
        self.assertIn("[E_SYNTAX]", linked.stderr)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_original_connect_signature_checks_nominal_result_and_duration(self):
        path = ROOT / "docs/02-syntax.md"
        connect = path.read_text(encoding="utf-8").splitlines()[118]
        self.assertIn("-> Result<Conn> { ... }", connect)
        args = [SALUS, "check", "--library", "--doc-omissions", "--stdin", path]
        prefix = "module connection_example;\nstruct Conn;\n"
        original = subprocess.run(args, input=prefix + "\n" * 116 + connect + "\n", text=True,
                                  capture_output=True, timeout=10)
        self.assertEqual((original.returncode, original.stdout, original.stderr), (0, "", ""))

        scoped = prefix + '''fn connect(host: &str, port: u16 = 104) -> Result<Conn> { ... }
fn read() -> Result<Conn> { connect("pacs.local", port: 11112) }
'''
        accepted = subprocess.run(args, input=scoped, text=True, capture_output=True, timeout=10)
        self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, "", ""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_named_arguments_remove_the_original_colon_diagnostics(self):
        original = {(s.path, s.line): s for s in scan(ROOT)[1]}
        for path, line in (("docs/03-safety.md", 221), ("docs/05-network-hl7.md", 197),
                           ("docs/06-pacs-3d.md", 129)):
            with self.subTest(path=path, line=line):
                snippet = original[path, line]
                marker = {"path": path, "kind": snippet.kind, "line": line,
                          "mode": "normal", "detail": "normal", "expectations": []}
                result = audit.check_snippet(ROOT, SALUS, snippet, marker, self.grammar, [], {})
                self.assertFalse(any(d["code"] == "E_SYNTAX" and "argument list, found ':'" in d["message"]
                                     for d in result["diagnostics"]), result)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_parameter_defaults_accept_the_declaration_and_map_its_type_error(self):
        raw = "> fn connect(host: &str, port: u16 = 104, timeout: f64[s] = 30[s]) -> f64[s] { timeout }"
        call = '> fn main() { let wait = connect("pacs.local", port: 11112); }'
        for unit, status, expectations in (("s", "accepted", []),
                                           ("mg", "expected-errors", [{"line": 3, "code": "E_UNIT"}])):
            with self.subTest(unit=unit):
                declaration = raw.replace("30[s]", f"30[{unit}]")
                snippet = self.snippet("> ~~~salus\n> module proof;\n" + declaration + "\n" + call + "\n> ~~~\n")
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line, "mode": "normal",
                          "detail": "normal", "expectations": expectations}
                result = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(result["status"], status, result)
                expected = [] if not expectations else [(3, declaration.index("30[") + 1, "E_UNIT", "source")]
                self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in result["diagnostics"]],
                                 expected)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_general_parameter_default_maps_a_failed_declaration_name(self):
        for helper, expected in (("compute", []), ("unknown", [{"line": 4, "code": "E_NAME"}])):
            with self.subTest(helper=helper):
                raw = f'> fn distance(x: i32 = {helper}(2)) -> i32 {{ x }}'
                snippet = self.snippet("> ~~~salus\n> module proof;\n> fn compute(x: i32) -> i32 { 3 * x }\n"
                                       + raw + "\n> fn main() { let result = distance(9); }\n> ~~~\n")
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                          "mode": "normal", "detail": "normal", "expectations": expected}
                result = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
                self.assertEqual(result["status"], "expected-errors" if expected else "accepted", result)
                diagnostics = [(4, raw.index(helper) + 1, "E_NAME", "source")] if expected else []
                self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in result["diagnostics"]],
                                 diagnostics)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_value_tail_preserves_section_parameters_import_and_coordinates(self):
        project = self.put("fixture.salproj", 'entry "entry.sal";\n')
        self.put("entry.sal", "module fixture;\n")
        fixture = self.put("sensor.sal", """module med.units;
export struct Sensor { raw: f64; }
export fn read_f64(sensor: Sensor) -> f64 { sensor.raw }
""")
        section = {"project": project.name, "source": fixture.name, "module": "med.units",
                   "import_prelude": True, "parameters": "sensor: units::Sensor, n: i32"}
        prefix = '> let label = "한글";'
        for before, tail, code, token in (
            ("", "sensor.read_f64() as f64[mm[Hg]]", None, None),
            ("", "u8::try_from(n)?", None, None),
            ("", "unknown + 1", "E_NAME", "unknown"),
            ("", "sensor.read_f64() + true", "E_TYPE", "+"),
            (" let bad: i32 = true;", "n", "E_TYPE", "true"),
        ):
            with self.subTest(tail=tail):
                raw = f"{prefix}{before} {tail}"
                snippet = self.snippet("> ~~~salus\n> import med.units.{read_f64};\n" + raw + "\n> ~~~\n")
                marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                          "mode": "normal", "detail": "normal",
                          "expectations": [] if code is None else [{"line": 3, "code": code}]}
                result = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {}, section)
                self.assertEqual(result["wrapper"], "async-result-inferred", result)
                self.assertEqual(result["doc_prelude"], fixture.name, result)
                self.assertEqual(result["status"], "accepted" if code is None else "expected-errors", result)
                self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in result["diagnostics"]],
                                 [] if code is None else [(3, raw.index(token) + 1, code, "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_inferred_result_executes_value_and_propagation_in_all_engines(self):
        snippet = self.snippet("~~~salus\nlet byte = u8::try_from(n)?;\n2.5[mg]\n~~~\n")
        layout = snippet_layout(self.grammar, snippet)
        wrapped = "".join(text for text, _ in audit.compiler_pieces(layout, "n: i32"))
        source = self.put("proof.sal", wrapped + '''
async fn main() {
    match choose(true).await {
        Result::Ok(value) => io::println(value),
        Result::Err(_) => io::println("unexpected"),
    };
    match choose(false).await {
        Result::Ok(_) => io::println("unexpected"),
        Result::Err(Error::OutOfRange(_, _, _)) => io::println("range"),
    };
    match empty() {
        Result::Ok => io::println("ok"),
        Result::Err(_) => io::println("unexpected"),
    };
}
async fn choose(valid: bool) -> Result<_> {
    if valid { return __doc_example(1).await; }
    if valid { other() } else { __doc_example(300).await }
}
fn other() -> Result<_> { Result::Ok(1.0[mg]) }
fn empty() -> Result<_> { Result::Ok(io::println("effect")) }
''')
        native = self.root / "proof"
        build = subprocess.run([SALUS, "build", "-o", native, source], capture_output=True, timeout=30)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, b"", b""))
        for command in ([SALUS, "run", source], [SALUS, "run", "--engine", "mir", source], [native]):
            with self.subTest(command=command):
                result = subprocess.run(command, capture_output=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"2.5 mg\nrange\neffect\nok\n", b""))


    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_binding_example_uses_typed_result_wrapper(self):
        original = next(s for s in scan(ROOT)[1] if s.path == "docs/02-syntax.md" and s.line == 83)
        wrong = 88 - original.line
        self.assertIn("let y: u8 = x as u8;", original.lines[wrong])
        self.assertIn("expect-error: E_TYPE", original.lines[wrong])
        marker = {"path": original.path, "kind": original.kind, "line": original.line,
                  "mode": "normal", "detail": "normal",
                  "expectations": [{"line": 88, "code": "E_TYPE"}]}
        negative = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {})
        self.assertEqual((negative["status"], negative["wrapper"], negative["expectations"]),
                         ("expected-errors", "async-result-void",
                          [{"line": 88, "code": "E_TYPE", "status": "matched"}]))
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in negative["diagnostics"]],
                         [(88, 15, "E_TYPE", "source")])

        positive = original._replace(lines=original.lines[:wrong] + original.lines[wrong + 1:],
                                     column_offsets=original.column_offsets[:wrong] + original.column_offsets[wrong + 1:])
        accepted = audit.check_snippet(ROOT, SALUS, positive, dict(marker, expectations=[]),
                                       self.grammar, [], {})
        self.assertEqual((accepted["status"], accepted["wrapper"], accepted["diagnostics"]),
                         ("accepted", "async-result-void", []))
        pieces = audit.compiler_pieces(snippet_layout(self.grammar, positive))
        body = "".join(text for text, _ in pieces)
        driver = ('\nasync fn main() {\n'
                  '    match __doc_example().await {\n'
                  '        Result::Ok => io::println("ok"),\n'
                  '        Result::Err(Error::OutOfRange(_, _, _)) => io::println("range"),\n'
                  '    };\n'
                  '}\n')
        source = self.put("binding.sal", body + driver)
        native = self.root / "binding"
        build = subprocess.run([SALUS, "build", "-o", native, source], capture_output=True, timeout=30)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, b"", b""))
        for command in ([SALUS, "run", source], [SALUS, "run", "--engine", "mir", source], [native]):
            result = subprocess.run(command, capture_output=True, timeout=10)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"range\n", b""))

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_doc_prelude_links_typed_receiver_only_for_library_check(self):
        fixture = self.put("sensor.sal", """module med.units;
export struct Sensor { raw: f64; }
export fn read_f64(sensor: Sensor) -> f64 { sensor.raw }
""")
        source = self.put("proof.sal", """module proof;
import med.units.*;
async fn proof(sensor: Sensor) -> Result<void> {
    let p = sensor.read_f64() as f64[mm[Hg]];
}
""")

        def check(action, *flags):
            return subprocess.run([SALUS, action, *flags, source], capture_output=True, timeout=10)

        def rejected(result, code, reason):
            self.assertEqual(result.returncode, 1, result)
            self.assertIn(code, result.stderr)
            self.assertIn(reason, result.stderr)

        flags = ("--library", "--doc-prelude", f"med.units={fixture}")
        accepted = check("check", *flags)
        self.assertEqual((accepted.returncode, accepted.stdout, accepted.stderr), (0, b"", b""))
        rejected(check("check", "--library"), b"E_MODULE_UNSUPPORTED", b"med.units")
        for action, options in (("check", flags[1:]), ("run", flags[1:]), ("build", flags[1:])):
            with self.subTest(action=action):
                self.assertEqual(check(action, *options).returncode, 2)
        original = source.read_text(encoding="utf-8")
        for old, new, code, reason in (
            ("sensor.read_f64()", "sensor.missing()", b"E_NAME", b"missing"),
            ("sensor.read_f64()", "sensor.read_f64(1)", b"E_TYPE", b"argument"),
            ("sensor: Sensor", "sensor: i32", b"E_NAME", b"read_f64"),
            ("import med.units.*;", """import med.units.{Sensor as FixtureSensor, read_f64};
struct Sensor { raw: f64; }""", b"E_NAME", b"read_f64"),
            ("med.units.*", "med.other.*", b"E_MODULE_UNSUPPORTED", b"med.other"),
            ("as f64[mm[Hg]];", "as f64[mm[Hg]]; let moved = sensor;", b"E_MOVE", b"sensor"),
        ):
            with self.subTest(new=new):
                self.put("proof.sal", original.replace(old, new))
                rejected(check("check", *flags), code, reason)
        self.put("proof.sal", original)
        self.put("sensor.sal", fixture.read_text(encoding="utf-8").replace("-> f64 { sensor.raw }",
                                                                         "-> bool { true }"))
        rejected(check("check", *flags), b"E_TYPE", b"bool")

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_unit_example_and_blank_only_diagnostic_counterpart(self):
        original = next(s for s in scan(ROOT)[1] if s.path == "docs/03-safety.md" and s.line == 98)
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(original, sections)
        wrong = 106 - original.line
        self.assertIn("dose / weight;", original.lines[wrong])
        operator = original.lines[wrong].index(" / ") + 2
        self.assertIn("sensor.read_f64() as f64[mm[Hg]];", original.lines[wrong + 1])
        marker = {"path": original.path, "kind": original.kind, "line": original.line,
                  "mode": "normal", "detail": "normal",
                  "expectations": [{"line": 106, "code": "E_UNIT"}]}
        matched = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {}, section)
        self.assertEqual((matched["status"], matched["wrapper"], matched["expectations"]),
                         ("expected-errors", "async-result-void",
                          [{"line": 106, "code": "E_UNIT", "status": "matched"}]))
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in matched["diagnostics"]],
                         [(106, operator, "E_UNIT", "source")])
        self.assertIn("the units measure different quantities", matched["diagnostics"][0]["message"])
        self.assertEqual(matched["doc_prelude"], section["source"])
        self.assertEqual(matched["project"], section["project"])

        positive = original._replace(lines=original.lines[:wrong] + [""] + original.lines[wrong + 1:])
        with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
            audit.section_for(positive, sections)
        self.assertIsNone(audit.section_for(original._replace(line=99), sections))
        accepted = audit.check_snippet(ROOT, SALUS, positive, dict(marker, expectations=[]),
                                       self.grammar, [], {}, section)
        self.assertEqual((accepted["status"], accepted["check_exit"], accepted["diagnostics"]),
                         ("accepted", 0, []), accepted)

        unbound = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {})
        self.assertEqual(unbound["status"], "blocked")
        self.assertEqual([(d["line"], d["column"], d["code"]) for d in unbound["diagnostics"]],
                         [(98, 8, "E_MODULE_UNSUPPORTED")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_root_readme_uses_its_own_import_directory(self):
        self.put("tools/round.sal", "module tools.round; export fn value() -> i32 { 8 }\n")
        snippet = self.snippet("> ~~~salus\n> import tools.round;\n> let n = round::value();\n> ~~~\n")
        marker = {"path": snippet.path, "kind": snippet.kind, "line": snippet.line,
                  "mode": "normal", "detail": "normal", "expectations": []}
        item = audit.check_snippet(self.root, SALUS, snippet, marker, self.grammar, [], {})
        self.assertEqual((item["status"], item["wrapper"], item["diagnostics"]),
                         ("accepted", "async-result-void", []), item)

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_actual_coordinate_example_imports_standard_frames_and_accepts_blank_only_counterpart(self):
        original = next(s for s in scan(ROOT)[1] if s.path == "docs/06-pacs-3d.md" and s.line == 173)
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(original, sections)
        layout = snippet_layout(self.grammar, original)
        pieces = audit.compiler_pieces(layout, section["parameters"], section["module"])
        source = "".join(text for text, _ in pieces)
        wrapper = source.index("async fn __doc_example")
        self.assertLess(source.index("import med.geometry.{Lps, Ras};"), wrapper)
        self.assertLess(wrapper, source.index("struct Voxel;"))
        marker = {"path": original.path, "kind": original.kind, "line": original.line,
                  "mode": "normal", "detail": "normal",
                  "expectations": [{"line": 182, "code": "E_SPACE"}]}
        item = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {}, section)
        self.assertEqual((item["status"], item["wrapper"], item["expectations"]),
                         ("expected-errors", "async-result-void", [{"line": 182, "code": "E_SPACE", "status": "matched"}]))
        self.assertEqual([(d["path"], d["line"], d["column"], d["code"], d["origin"]) for d in item["diagnostics"]],
                         [(original.path, 182, 20, "E_SPACE", "source")])
        self.assertIn("Point3<Lps> and Point3<Ras>", item["diagnostics"][0]["message"])

        wrong = 182 - original.line
        self.assertIn("p.distance(q);", original.lines[wrong])
        corrected = original._replace(lines=original.lines[:wrong] + [""] + original.lines[wrong + 1:])
        with self.assertRaisesRegex(ValueError, "document fixture source has changed"):
            audit.section_for(corrected, sections)
        accepted = audit.check_snippet(ROOT, SALUS, corrected, dict(marker, expectations=[]),
                                       self.grammar, [], {}, section)
        self.assertEqual((accepted["status"], accepted["check_exit"], accepted["diagnostics"]), ("accepted", 0, []))

        # 같은 수정 본문을 실제 값으로 실행해 마지막 거리 결과를 관찰한다.
        fixture = (ROOT / section["source"]).read_text(encoding="utf-8")
        self.put("fixture/doc_coordinates.sal", fixture.replace("module med.doc_coordinates;",
                                                               "module fixture.doc_coordinates;"))
        execution = audit.compiler_pieces(snippet_layout(self.grammar, corrected), section["parameters"],
                                         "fixture.doc_coordinates")
        body = "".join(text for text, _ in execution[:-1])
        driver = """
    io::println(d);
}
async fn main() {
    let slice = doc_coordinates::Slice { position: Point3::<Lps>::new(1[mm], 2[mm], 3[mm]) };
    let nifti = doc_coordinates::Nifti { origin: Point3::<Ras>::new(-1[mm], -2[mm], 3[mm]) };
    let _ = __doc_example(slice, nifti).await;
}
"""
        program = self.put("coordinates.sal", body + driver)
        native = self.root / "coordinates"
        build = subprocess.run([SALUS, "build", "-o", native, program], capture_output=True, timeout=30)
        self.assertEqual((build.returncode, build.stdout, build.stderr), (0, b"", b""))
        for command in ([SALUS, "run", program], [SALUS, "run", "--engine", "mir", program], [native]):
            result = subprocess.run(command, capture_output=True, timeout=10)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"0 mm\n", b""), result)

        unbound = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {})
        self.assertEqual([(d["path"], d["line"], d["column"], d["code"], d["origin"]) for d in unbound["diagnostics"]],
                         [(original.path, 180, 22, "E_NAME", "source")])
        self.assertIn("unknown name `slice`", unbound["diagnostics"][0]["message"])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_3_7_hoists_patient_struct_and_matches_phi_expectation(self):
        original = next(s for s in scan(ROOT)[1] if s.path == "docs/03-safety.md" and s.line == 159)
        sections = audit.documented_sections(ROOT)
        section = audit.section_for(original, sections)
        layout = snippet_layout(self.grammar, original)
        self.assertEqual((layout.wrapper, layout.hoisted_imports, bool(layout.hoisted_items)),
                         ("async-body", 0, True))
        pieces = audit.compiler_pieces(layout, section["parameters"], doc_imports=section["doc_imports"])
        source = "".join(text for text, _ in pieces)
        self.assertLess(source.index("import med.doc_phi.{PersonName, Date, ResidentNo, Secret};"),
                        source.index("struct Patient"))
        self.assertLess(source.index("struct Patient"), source.index("async fn __doc_example"))

        marker = {"path": original.path, "kind": original.kind, "line": original.line,
                  "mode": "normal", "detail": "normal",
                  "expectations": [{"line": 166, "code": "E_PHI"}]}
        item = audit.check_snippet(ROOT, SALUS, original, marker, self.grammar, [], {}, section)
        self.assertEqual((item["status"], item["wrapper"], item["expectations"]),
                         ("expected-errors", "async-result-void", [{"line": 166, "code": "E_PHI", "status": "matched"}]))
        self.assertEqual([(d["line"], d["column"], d["code"], d["origin"]) for d in item["diagnostics"]],
                         [(166, 18, "E_PHI", "source")])

        broken_field = original._replace(lines=[
            line.replace("Phi<Date>", "MissingType") for line in original.lines
        ])
        broken_item = audit.check_snippet(ROOT, SALUS, broken_field, dict(marker, expectations=[]),
                                          self.grammar, [], {}, section)
        self.assertEqual(broken_item["status"], "blocked")
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in broken_item["diagnostics"][:1]],
                         [(162, "E_TYPE", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_3_10_supervisor_callback_bound_checks_closure_body(self):
        path, line = "docs/03-safety.md", 221
        full = self.registered_block(path, line)
        self.assertEqual((full["status"], self.observed(full)), ("accepted", []), full)

        wrong_method = self.registered_block(path, line, replace={226: ("cause.code()", "cause.missing()")})
        self.assertEqual(wrong_method["status"], "blocked", wrong_method)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in wrong_method["diagnostics"][:1]],
                         [(226, "E_NAME", "source")])

        wrong_arity = self.registered_block(path, line, replace={224: ("|cause|", "|cause, extra|")})
        self.assertEqual(wrong_arity["status"], "blocked", wrong_arity)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in wrong_arity["diagnostics"][:1]],
                         [(224, "E_TYPE", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_6_3_dicomweb_temp_array_slice_borrow_accepts_and_checks_types(self):
        path, line = "docs/06-pacs-3d.md", 129
        full = self.registered_block(path, line)
        self.assertEqual((full["status"], self.observed(full)), ("accepted", []), full)

        bad_slice_elem = self.registered_block(path, line, replace={133: ("&[ds1, ds2]", "&[1, 2]")})
        self.assertEqual(bad_slice_elem["status"], "blocked", bad_slice_elem)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in bad_slice_elem["diagnostics"][:1]],
                         [(133, "E_TYPE", "source")])

        mut_slice = self.registered_block(path, line, replace={133: ("&[ds1, ds2]", "&mut [ds1, ds2]")})
        self.assertEqual(mut_slice["status"], "blocked", mut_slice)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in mut_slice["diagnostics"][:1]],
                         [(133, "E_BORROW", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_section_6_2_scu_checks_fn_bounds_through_line_117_before_temp_borrow(self):
        path, line = "docs/06-pacs-3d.md", 110
        full = self.registered_block(path, line)
        self.assertEqual(full["status"], "blocked", full)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in full["diagnostics"][:1]],
                         [(118, "E_BORROW", "source")])

        bad_retain_ret = self.registered_block(path, line, replace={117: ("s.modalities().contains(Modality::CT)", "42")})
        self.assertEqual(bad_retain_ret["status"], "blocked", bad_retain_ret)
        self.assertEqual([(d["line"], d["code"], d["origin"]) for d in bad_retain_ret["diagnostics"][:1]],
                         [(117, "E_TYPE", "source")])

    @unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
    def test_repository_doc_compiler_non_regression_ratchet(self):
        """Non-regression ratchet across all repository doc examples without mutating frozen snippets."""
        snippets = scan(ROOT)[1]
        marker_summary, _ = markers.check(ROOT, snippets)
        report, _ = audit.check(ROOT, SALUS, snippets, marker_summary["items"])
        statuses = report["statuses"]
        self.assertEqual(statuses["tool-error"], 0, statuses)
        self.assertEqual(statuses["design-invalid"], 0, statuses)
        self.assertEqual(statuses["body-only"], 0, statuses)
        self.assertEqual(statuses["diagnostic-mismatch"], 0, statuses)
        self.assertLessEqual(statuses["blocked"], 11, statuses)
        self.assertGreaterEqual(statuses["accepted"], 241, statuses)
        self.assertGreaterEqual(statuses["expected-errors"], 17, statuses)


if __name__ == "__main__":
    unittest.main()
