"""문서 검사기의 공개 CLI를 통한 독립적인 인수 테스트이다."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]
COMMAND = REPO / "tools/doccheck/check.py"
HEADER = ("| ID | 구분 | 주장 | 조건과 한계 | 검증 수단 | 시험할 수 있는 단계 | 상태(상한) | 선언 위치 |\n"
          "|---|---|---|---|---|---|---|---|\n")


def row(cid, location, claim="타입 규칙"):
    return f"| {cid} | 보장 | {claim} | safe 코드 | 정적 검사 | P1a | 설계만 | {location} |\n"


def block(lines, delimiter="~~~"):
    return f"{delimiter}salus\n{lines}\n{delimiter}\n"


def check(root, *args):
    return subprocess.run([sys.executable, "-B", str(COMMAND), "--root", str(root), "--json", *args],
                          cwd=root.parent, capture_output=True, text=True, timeout=20)


class DocumentChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        for name in ("docs", "examples", "spec"):
            (self.root / name).mkdir()
        self.ledger = HEADER + row("CL-01", "README 머리말·§1") + row("CL-02", "03 3.1")
        self.put("spec/claims.md", self.ledger)
        self.put("spec/diagnostics.md", "# 진단\n| ID | 의미 | 구현 범위 |\n|---|---|---|\n"
                 "| @E_UNIT@ | 단위 | 시제품 |\n| @E_TYPE@ | 타입 | 시제품 |\n")
        self.put("README.md", "# 설계\n소개 [CL-01].\n## 1. 실험\n선언 [CL-01].\n")
        self.put("docs/03-safety.md", "# 03. 모델\n## 3.1 소개\n선언 [CL-02].\n"
                 "## 3.10 다른 절\n다른 설명.\n")

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data.replace("@", chr(96)), encoding="utf-8")

    def run_check(self, *, ok=True):
        result = check(self.root)
        try:
            report = json.loads(result.stdout)
        except ValueError:
            self.fail(f"invalid JSON output: {result.stdout}\n{result.stderr}")
        self.assertEqual(result.returncode, 0 if ok else 1, (report, result.stderr))
        self.assertEqual(bool(report["errors"]), not ok, report)
        return report

    def finding(self, report, code, path=None, line=None):
        matching = [e for e in report["errors"] if e["code"] == code
                    and (path is None or e["path"] == path) and (line is None or e["line"] == line)]
        self.assertTrue(matching, (code, path, line, report["errors"]))
        return matching[0]

    def test_bidirectional_locations_and_table_pipes(self):
        self.put("spec/claims.md", HEADER + row("CL-01", "README 머리말·§1", "연산 @A | B@ 및 A\\|B")
                 + row("CL-02", "03 3.1", "관련 [CL-01]"))
        self.put("README.md", "# 개요\n서두 [CL-01]\n## 1. 선언\n" +
                 block('io::println("literal"); // 선언 [CL-01]') + "## 2. 참고\n[CL-02]\n")
        self.put("docs/03-safety.md", "# 문서\n## 3.1 원칙\n### 세부 규칙\n부모 절 선언 [CL-02]\n")
        report = self.run_check()
        self.assertEqual((report["claims"]["registered"], report["claims"]["declarations"]), (2, 3))
        self.assertEqual(report["examples"]["markdown_blocks"], 1)

    def test_missing_declaration_not_satisfied_by_another_section_or_literal(self):
        self.put("docs/03-safety.md", "# 문서\n## 3.1 원칙\n@[CL-02]@ <!-- [CL-02] -->\n" +
                 block('let s = "[CL-02]";') +
                 "## 3.10 다른 절\n여기에만 있는 태그 [CL-02]\n")
        self.put("docs/extra.md", "# 참고\n외부 참조 [CL-02]\n")
        error = self.finding(self.run_check(ok=False), "missing-declaration", "spec/claims.md", 4)
        self.assertIn("3.1", error["message"])

    def test_unknown_and_malformed_references_keep_original_lines(self):
        self.put("docs/notes/extra.md", "# 메모\n정상 [CL-01][CL-99]\n잘못 적은 [CL-1]\n")
        self.put("examples/demo.sal", 'module demo;\n// 시연 [CL-97]\n')
        self.put("spec/claims.md", self.ledger + row("CL-03", "README §1", "당겨온 [CL-98]"))
        report = self.run_check(ok=False)
        self.finding(report, "unknown-claim", "docs/notes/extra.md", 2)
        self.finding(report, "invalid-claim", "docs/notes/extra.md", 3)
        self.finding(report, "unknown-claim", "examples/demo.sal", 2)
        self.finding(report, "unknown-claim", "spec/claims.md", 5)

    def test_rejects_duplicate_ledger_and_unknown_declaring_document(self):
        self.put("spec/claims.md", self.ledger + row("CL-01", "README §1"))
        self.finding(self.run_check(ok=False), "duplicate-claim", "spec/claims.md")
        self.put("spec/claims.md", HEADER + row("CL-01", "README 머리말·§1") + row("CL-02", "77 7.1"))
        report = self.run_check(ok=False)
        self.assertTrue(any(e["path"] == "spec/claims.md" for e in report["errors"]))

    def test_real_headings_and_fences_only(self):
        txt = ("# 예\n<!--\n## 3.5 가짜 [CL-99]\n~~~salus\nx\n~~~\n-->\n"
               "@@@@text\n@@@salus\nlet fake;\n@@@\n[CL-98]\n@@@@\n"
               "  ~~~~salus\nlet article = 4;\n  ~~~\n  ~~~~~\n")
        self.put("docs/nested/guide.md", txt)
        report = self.run_check()
        items = report["examples"]["items"]
        self.assertEqual([(i["path"], i["line"]) for i in items], [("docs/nested/guide.md", 15)])

    def test_unclosed_salus_block(self):
        self.put("docs/sample.md", "# 예\n@@@@salus\nlet x = 1;\n@@@\n")
        self.finding(self.run_check(ok=False), "unclosed-fence", "docs/sample.md")

    def test_quote_and_list_container_examples(self):
        self.put("docs/containers.md", "# 예\n> > ~~~~salus\n> > let x; // expect-error: E_TYPE\n"
                 "> > ~~~~\n\n- @@@salus\n  let y; // expect-error: E_UNIT\n  @@@\n\n"
                 "> ~~~~text\n> @@@salus\n> not_a_sample();\n> @@@\n> ~~~~\n")
        items = self.run_check()["examples"]["items"]
        self.assertEqual([(i["line"], i["expectations"][0]["line"]) for i in items], [(3, 3), (7, 7)])

    def test_a_child_cannot_create_a_missing_parent_heading(self):
        self.put("docs/03-safety.md", "# 설계\n## 3.0 시작\n### 3.1.9 세부\n참조 [CL-02]\n")
        self.finding(self.run_check(ok=False), "invalid-claim", "spec/claims.md", 4)
        self.put("docs/03-safety.md", "# 설계\n## 3.1 시작\n### 3.1.9 세부\n참조 [CL-02]\n")
        self.run_check()

    # 대장 표가 중간에 끊긴 경우 행이 통계에서 사라지는 대신 원래 위치의 오류로 남아야 한다.
    def test_disconnected_ledger_rows_cannot_silently_disappear(self):
        self.put("spec/claims.md", self.ledger + "\n" + row("CL-59", "README §1"))
        self.finding(self.run_check(ok=False), "invalid-claim", "spec/claims.md", 6)

    def test_codes_must_belong_to_the_diagnostic_table(self):
        self.put("spec/diagnostics.md", "# 진단\n| ID | 의미 | 구현 범위 |\n|---|---|---|\n"
                 "| @E_UNIT@ | 단위 | 시제품 |\n\n~~~text\n| @E_FAKE@ | 예 | 예 |\n~~~\n")
        self.put("examples/sample.sal", "let n; // expect-error: E_FAKE\n")
        self.finding(self.run_check(ok=False), "invalid-expectation", "examples/sample.sal", 1)
        self.put("examples/sample.sal", "module test;\n")
        self.put("spec/diagnostics.md", "# 진단\n")
        self.finding(self.run_check(ok=False), "invalid-diagnostics", "spec/diagnostics.md")
        (self.root / "spec/diagnostics.md").unlink()
        self.finding(self.run_check(ok=False), "invalid-diagnostics", "spec/diagnostics.md")

    def test_literals_and_nested_comments_cannot_supply_markers_or_claims(self):
        self.put("examples/sample.sal",
                 "module sample;\n"
                 'let a = "text // doc: fragment(no,yes) [CL-91]";\n'
                 'let b = r#"import cpp // expect-error: E_UNKNOWN [CL-92]"#;\n'
                 'let c = f"Displayed // ❌";\n'
                 "/* /* nested */ // doc: roadmap\n [CL-93] */\n"
                 "fn tag<'a>(value: &'a str) { // reference [CL-01]\n"
                 '    io::println("x"); // 설명 // expect-error: E_TYPE\n}\n')
        item, = self.run_check()["examples"]["items"]
        self.assertEqual(item["mode"], "normal")
        self.assertEqual([(e["line"], e["code"]) for e in item["expectations"]], [(8, "E_TYPE")])

    # 독립 예제를 추가해서 문서 조각의 비율이 낮아진 것처럼 보일 수 없도록 분모를 문서 블록으로 제한한다.
    def test_fragment_ceiling_excludes_standalone_examples(self):
        text = block("// doc: fragment(앞 문맥이 필요하다, QA)\nlet body = 1;")
        self.put("docs/snippets.md", text + block("let ok = 1;") * 4)
        for i in range(3):
            self.put(f"examples/e{i}.sal", "module a;\n")
        report = self.run_check()
        self.assertEqual((report["examples"]["markdown_blocks"], report["examples"]["fragment_blocks"],
                          report["examples"]["example_files"]), (5, 1, 3))
        self.put("docs/snippets.md", text * 2 + block("let ok = 1;") * 3)
        self.finding(self.run_check(ok=False), "fragment-limit")

    def test_invalid_fragment_fields_and_misplaced_or_duplicate_modes(self):
        for content in ("// doc: fragment(, QA)\nlet x;", "// doc: fragment(누락, )\nlet x;",
                        "let a;\n// doc: requires borrowck-2\nlet b;",
                        "// doc: requires borrowck-2\nlet a; // doc: requires borrowck-2"):
            with self.subTest(content=content):
                self.put("docs/s.md", block(content))
                self.finding(self.run_check(ok=False), "invalid-marker", "docs/s.md")

    def test_roadmap_needs_code_evidence_and_matching_task(self):
        for task, feature in (("import cpp", 'import cpp "example.h" as api;'),
                              ("3D 렌더링", "import med.render.*;"),
                              ("Class C 제품 적용", "#![safety_class(C)]")):
            with self.subTest(task=task):
                self.put("examples/feature.sal", f"// doc: roadmap({task}, 도구 계약, QA)\n{feature}\n")
                self.assertEqual(self.run_check()["examples"]["items"][0]["mode"], "roadmap")
                self.put("examples/feature.sal", f"{feature}\n")
                self.finding(self.run_check(ok=False), "roadmap-required", "examples/feature.sal")
                self.put("examples/feature.sal", f'// doc: roadmap({task}, 도구 계약, QA)\n'
                         'let note = "import cpp / med.render / #![safety_class(C)]"; // import med.render\n')
                self.finding(self.run_check(ok=False), "roadmap-evidence", "examples/feature.sal")

    def test_expectation_attached_to_code_with_known_id(self):
        for content, code in (("let x; // ❌ 오류", "missing-expectation"),
                              ("// old(); ❌ 오류", "missing-expectation"),
                              ("// expect-error: E_UNIT", "invalid-expectation"),
                              ("let x; // expect-error: E_INVENTED", "invalid-expectation"),
                              ("let x; // expect-error:", "invalid-expectation")):
            with self.subTest(content=content):
                self.put("docs/sample.md", "설명\n" + block(content))
                self.finding(self.run_check(ok=False), code, "docs/sample.md", 3)

    def test_feature_tokens_can_span_lines_or_have_similar_identifiers(self):
        self.put("examples/feature.sal", "module q;\nlet Displayed = 2;\nlet r = Volume::from_series_name;\n")
        self.run_check()
        self.put("examples/feature.sal", "// start\n#![safety_class(\nC)]\nmodule q;\n")
        self.finding(self.run_check(ok=False), "roadmap-required", "examples/feature.sal", 2)
        self.put("examples/feature.sal", "// doc: roadmap(import cpp, 예시, QA)\nmodule q;\n"
                 'import\ncpp "v.h" as v;\nimport med.render.View;\n')
        self.run_check()

    def test_inline_markup_does_not_assemble_a_tag(self):
        self.put("docs/text.md", "중간 표기 [CL-@설명@85] 및 [CL-<!-- 주석 -->86]\n")
        report = check(self.root)
        issues = json.loads(report.stdout)["errors"]
        self.assertFalse(any(e["code"] == "unknown-claim" for e in issues), issues)

    def test_advisory_candidates_do_not_fail_ci(self):
        self.put("docs/03-safety.md", "# 모델\n## 3.1 원칙\n선언 [CL-02]\n"
                 "수량은 항상 검사한다.\n" + block('// 항상 검사한다.'))
        self.put("docs/09-archive.md", "# 보관\n항상 검사한다.\n")
        candidates = self.run_check()["claims"]["candidates"]
        hits = [(x["path"], x["line"]) for x in candidates]
        self.assertIn(("docs/03-safety.md", 4), hits)
        self.assertNotIn(("docs/03-safety.md", 6), hits)
        self.assertNotIn(("docs/09-archive.md", 2), hits)

    def test_unrelated_tag_does_not_hide_the_next_sentence(self):
        self.put("docs/03-safety.md", "# 설명\n## 3.1 절\n소유 규칙 [CL-02]. @Sample@은 항상 검사한다.\n")
        hits = [c for c in self.run_check()["claims"]["candidates"] if c["path"] == "docs/03-safety.md"]
        self.assertTrue(any(c["line"] == 3 and "Sample" in c["text"] for c in hits), hits)

    def test_repository_public_inputs(self):
        result = check(REPO)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout[:1500])
        report = json.loads(result.stdout)
        items = report["examples"]["items"]
        self.assertEqual({i["path"] for i in items if i["kind"] == "file"},
                         {p.relative_to(REPO).as_posix() for p in (REPO / "examples").rglob("*.sal")})
        expectations = [(i["path"], e["line"], e["code"]) for i in items for e in i["expectations"]]
        for file, line, code in expectations:
            self.assertIn(f"expect-error: {code}", (REPO / file).read_text().splitlines()[line-1])
        self.assertTrue({"E_UNIT", "E_PHI", "E_SPACE", "E_PROFILE"}.issubset({e[2] for e in expectations}))


if __name__ == "__main__":
    unittest.main()
