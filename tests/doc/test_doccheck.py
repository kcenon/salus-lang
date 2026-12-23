"""문서 검사기의 공개 CLI를 통한 독립적인 인수 테스트이다."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]
COMMAND = REPO / "tools/doccheck/check.py"
TERMINOLOGY_COMMAND = REPO / "tools/doccheck/terminology.py"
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
        self.assertGreaterEqual(report["terminology"]["rules"], 30)
        self.assertEqual(report["terminology"]["violations"], 0)
        self.assertGreaterEqual(report["parity"]["checked_en_docs"], 50)
        self.assertEqual(report["parity"]["violations"], 0)


def run_terminology(root, *args):
    return subprocess.run(
        [sys.executable, "-IB", str(TERMINOLOGY_COMMAND), "--root", str(root), "--json", *args],
        cwd=root.parent,
        capture_output=True,
        text=True,
        timeout=20,
    )


class KoreanTerminologyChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        for name in ("diagrams", "docs", "examples", "spec"):
            (self.root / name).mkdir(parents=True)
        self.put("spec/claims.md", HEADER + "| CL-01 | 보장 | 타입 규칙 | safe 코드 | 정적 검사 | P1a | 설계만 | README §1 |\n")
        self.put("spec/diagnostics.md", "# 진단\n| ID | 의미 | 구현 범위 |\n|---|---|---|\n| @E_TYPE@ | 타입 | 시제품 |\n")
        self.put("README.md", "# Design\n## 1. Rule\nRule [CL-01].\n")
        self.put("docs/korean-terminology.ko.md", "# 한국어 용어집\n- `KT-01` lowering\n- `KT-34` 프로토타입\n")
        self.glossary = {
            "version": 1,
            "guide_doc": "docs/korean-terminology.ko.md",
            "scope": {
                "include_markdown_suffix": ".ko.md",
                "include_svg_dir": "diagrams",
                "include_svg_suffix": ".ko.svg",
                "skip_dirs": [".git", "build", "node_modules", ".salus-build"],
                "exclude_files": ["docs/korean-terminology.ko.md", "docs/anomalies.ko.md"],
                "exclude_prefixes": ["frozen/", "review/", "spec/", "tests/"],
            },
            "categories": {"compiler-ir": {"ko": "컴파일러", "en": "Compiler"}},
            "terms": [
                {
                    "id": "KT-01",
                    "category": "compiler-ir",
                    "en": "Lowering",
                    "preferred": "lowering / MIR lowering",
                    "policy": "keep-english",
                    "severity": "error",
                    "avoid": ["MIR 하강"],
                    "patterns": [r"(?:MIR|IR)\s*하강"],
                    "note": "use lowering",
                },
                {
                    "id": "KT-34",
                    "category": "compiler-ir",
                    "en": "Prototype",
                    "preferred": "프로토타입",
                    "policy": "contextual-korean",
                    "severity": "advisory",
                    "avoid": ["시제품"],
                    "patterns": [r"시제품"],
                    "note": "prefer 프로토타입",
                },
            ],
        }
        self.write_glossary(self.glossary)

    def put(self, rel, data):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data.replace("@", chr(96)), encoding="utf-8")

    def write_glossary(self, payload):
        self.put("spec/korean-terminology.json", json.dumps(payload, indent=2, ensure_ascii=False) + "\n")

    def test_detects_awkward_terms_in_ko_markdown_and_svg(self):
        self.put("docs/sample.ko.md", "# 안내\n컴파일러가 MIR 하강을 수행합니다.\n")
        self.put("diagrams/flow.ko.svg", '<svg><text x="10" y="20">MIR 하강 단계</text></svg>\n')

        term_res = run_terminology(self.root)
        self.assertEqual(term_res.returncode, 1, term_res.stdout + term_res.stderr)
        term_data = json.loads(term_res.stdout)
        self.assertEqual(term_data["terminology"]["violations"], 2)
        self.assertEqual(
            {(e["path"], e["line"], e["rule"]) for e in term_data["errors"]},
            {("docs/sample.ko.md", 2, "KT-01"), ("diagrams/flow.ko.svg", 1, "KT-01")},
        )

        check_res = check(self.root)
        self.assertEqual(check_res.returncode, 1, check_res.stdout + check_res.stderr)
        check_data = json.loads(check_res.stdout)
        codes = {e["code"] for e in check_data["errors"]}
        self.assertIn("awkward-terminology", codes)

    def test_ignores_code_blocks_inline_code_link_targets_comments_and_english_docs(self):
        self.put("docs/english.md", "# Note\nMIR 하강 wording inside English doc is not scanned.\n")
        self.put(
            "docs/safe.ko.md",
            "# 정상 문서\n"
            "인라인 코드 `MIR 하강`과 링크 [설명](other.ko.md#mir-하강)는 무시됩니다.\n"
            "<!-- 주석 안의 MIR 하강 표현도 무시됩니다 -->\n"
            "```text\n"
            "MIR 하강\n"
            "```\n"
            "~~~\n"
            "IR 하강\n"
            "~~~\n"
            "본문에서는 MIR lowering을 사용합니다.\n",
        )
        self.put(
            "diagrams/clean.ko.svg",
            '<svg><!-- MIR 하강 comment --><text x="1" y="2">MIR lowering</text></svg>\n',
        )
        res = run_terminology(self.root)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        data = json.loads(res.stdout)
        self.assertEqual(data["terminology"]["violations"], 0)
        self.assertEqual(data["errors"], [])

    def test_allow_directives_and_excluded_scopes(self):
        # Add KT-02 rule to test selective suppression (KT-01 allowed, KT-02 still caught).
        glossary = json.loads(json.dumps(self.glossary))
        glossary["terms"].append(
            {
                "id": "KT-02",
                "category": "compiler-ir",
                "en": "Monomorphization",
                "preferred": "monomorphization",
                "policy": "keep-english",
                "severity": "error",
                "avoid": ["단형화"],
                "patterns": [r"단형화"],
                "note": "use monomorphization",
            }
        )
        self.write_glossary(glossary)
        self.put("docs/korean-terminology.ko.md", "# 한국어 용어집\n- `KT-01`\n- `KT-02`\n- `KT-34`\n")
        self.put(
            "docs/legacy.ko.md",
            "# 레거시\n"
            "<!-- terminology-allow: KT-01 (legacy anchor) -->\n"
            "## MIR 하강\n"
            "같은 줄 예외 MIR 하강 <!-- terminology-allow: KT-01 -->\n"
            "<!-- terminology-allow: KT-01 -->\n"
            "이 줄은 단형화를 검사해야 합니다.\n",
        )
        self.put("docs/anomalies.ko.md", "# 이상 목록\nMIR 하강\n")
        self.put("frozen/record.ko.md", "# 사전 등록\nMIR 하강\n")
        self.put("review/frozen.ko.md", "# 검토\nMIR 하강\n")
        self.put("spec/legacy.ko.md", "# 명세\nMIR 하강\n")
        self.put("tests/fixture.ko.md", "# 시험\nMIR 하강\n")

        res = run_terminology(self.root)
        self.assertEqual(res.returncode, 1)
        data = json.loads(res.stdout)
        self.assertEqual(
            [(e["path"], e["line"], e["rule"]) for e in data["errors"]],
            [("docs/legacy.ko.md", 6, "KT-02")],
        )

    def test_advisory_rules_visibility_and_strict_mode(self):
        self.put("docs/adv.ko.md", "# 안내\n현재 시제품은 실험용입니다.\n")
        default_res = run_terminology(self.root)
        self.assertEqual(default_res.returncode, 0, default_res.stdout)
        default_data = json.loads(default_res.stdout)
        self.assertEqual(default_data["terminology"]["advisory"], 1)
        self.assertEqual(default_data["errors"], [])

        adv_res = run_terminology(self.root, "--advisory")
        self.assertEqual(adv_res.returncode, 0, adv_res.stdout)
        adv_data = json.loads(adv_res.stdout)
        self.assertEqual(len(adv_data["errors"]), 1)
        self.assertEqual(adv_data["errors"][0]["code"], "advisory-terminology")

        strict_res = run_terminology(self.root, "--advisory", "--strict-advisory")
        self.assertEqual(strict_res.returncode, 1, strict_res.stdout)
        self.assertEqual(json.loads(strict_res.stdout)["errors"][0]["rule"], "KT-34")

    def test_sync_and_invalid_glossary_reporting(self):
        self.put("docs/korean-terminology.ko.md", "# 한국어 용어집\n- `KT-01`\n- `KT-99`\n")
        sync_res = run_terminology(self.root)
        self.assertEqual(sync_res.returncode, 1)
        sync_data = json.loads(sync_res.stdout)
        self.assertEqual([e["code"] for e in sync_data["errors"]], ["glossary-out-of-sync", "glossary-out-of-sync"])

        bad_regex = json.loads(json.dumps(self.glossary))
        bad_regex["terms"][0]["patterns"] = ["[unclosed"]
        self.write_glossary(bad_regex)
        regex_res = run_terminology(self.root)
        self.assertEqual(regex_res.returncode, 1)
        self.assertEqual(json.loads(regex_res.stdout)["errors"][0]["code"], "invalid-terminology-glossary")

        self.put("spec/korean-terminology.json", "{invalid-json")
        json_res = run_terminology(self.root)
        self.assertEqual(json_res.returncode, 1)
        self.assertEqual(json.loads(json_res.stdout)["errors"][0]["code"], "invalid-terminology-glossary")

    def test_repository_glossary_consistency_and_self_check(self):
        glossary_path = REPO / "spec/korean-terminology.json"
        self.assertTrue(glossary_path.is_file())
        glossary = json.loads(glossary_path.read_text(encoding="utf-8"))
        terms = glossary["terms"]
        error_terms = [t for t in terms if t["severity"] == "error"]
        advisory_terms = [t for t in terms if t["severity"] == "advisory"]
        self.assertGreaterEqual(len(error_terms), 30)
        self.assertGreaterEqual(len(advisory_terms), 5)

        guide_path = REPO / glossary["guide_doc"]
        self.assertTrue(guide_path.is_file())
        for term in terms:
            regexes = [re.compile(pat) for pat in term["patterns"]]
            for literal in term["avoid"]:
                self.assertTrue(
                    any(rx.search(literal) for rx in regexes),
                    f"{term['id']}: avoid term {literal!r} not matched by patterns {term['patterns']!r}",
                )
            self.assertFalse(
                any(rx.search(term["preferred"]) for rx in regexes),
                f"{term['id']}: preferred wording {term['preferred']!r} matches its own avoid patterns",
            )

        res = run_terminology(REPO)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        data = json.loads(res.stdout)
        self.assertEqual(data["terminology"]["violations"], 0)
        self.assertEqual(data["errors"], [])


class ParityChecks(unittest.TestCase):
    EN_HEADER = ("| ID | Kind | Claim | Conditions and Limits | Verification Method | Testable Phase | Status (Ceiling) | Declaration |\n"
                 "|---|---|---|---|---|---|---|---|\n")

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        for name in ("docs", "examples", "spec"):
            (self.root / name).mkdir(parents=True)
        sys.path.insert(0, str(REPO / "tools/doccheck"))
        import parity as parity_mod
        self.parity = parity_mod

    def put(self, rel, text):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def write_claims_pair(self, en_ev="Evidenced", ko_second="설계만", en_summary="Current totals across all 2 items: **1 `Evidenced`, 0 `Tested`, and 1 `Design only`**."):
        self.put(
            "spec/claims.md",
            "# Claim Registry\n\n"
            f"> - {en_summary}\n\n"
            + self.EN_HEADER
            + f"| CL-01 | Guarantee | C1 | L | V | P1a | {en_ev} | README |\n"
            + "| CL-02 | Guarantee | C2 | L | V | P1a | Design only | README |\n",
        )
        self.put(
            "spec/claims.ko.md",
            "# 주장 대장\n\n"
            "> - 현재 전체 2개 항목 분포는 **증거 확보 1건, 시험함 0건, 설계만 1건**이다.\n\n"
            + HEADER
            + "| CL-01 | 보장 | C1 | L | V | P1a | 증거 확보 | README |\n"
            + f"| CL-02 | 보장 | C2 | L | V | P1a | {ko_second} | README |\n",
        )

    def test_claims_total_consistency_and_drift_detection(self):
        self.write_claims_pair()
        self.put("README.md", "> **Language**: **English** | [한국어](README.ko.md)\n1 `Evidenced`, 0 `Tested`, 1 `Design only`.\n")
        self.put("README.ko.md", "> **언어**: [English](README.md) | **한국어**\n증거 확보 1건, 시험함 0건, 설계만 1건.\n")
        stats, issues = self.parity.check(self.root)
        self.assertEqual(issues, [], stats)

        # Header breakdown disagrees with table rows
        self.write_claims_pair(en_summary="Current totals across all 2 items: **2 `Evidenced`, 0 `Tested`, and 0 `Design only`**.")
        _, issues = self.parity.check(self.root)
        self.assertIn("claims-total-mismatch", {i["code"] for i in issues})
        self.assertTrue(any(i["path"] == "spec/claims.md" for i in issues))

        # EN/KO table status mismatch + drifted README.md summary (and allowlisted KO line)
        self.write_claims_pair(ko_second="시험함")
        self.put("README.md", "2 `Evidenced`, 0 `Tested`, 0 `Design only`.\n")
        self.put("docs/guide/status.ko.md", "증거 확보 0건, 시험함 0건, 설계만 2건 <!-- doccheck-allow: claims-total -->\n")
        _, issues = self.parity.check(self.root)
        paths = {i["path"] for i in issues if i["code"] == "claims-total-mismatch"}
        self.assertEqual(paths, {"spec/claims.ko.md", "README.md"})

    def test_stale_doc_fact_checks(self):
        self.put("docs/tui-architecture.md", "Uses Windows Console API.\n")
        self.put("docs/07-regulatory.md", "Requires salus 0.20.0.\n")
        self.put("stdlib/salus/a.sal", "#![safety_class(B)]\n")
        self.put("stdlib/salus/b.sal", "#![safety_class(B)]\n")
        self.put("docs/safety-manual.md", "Class B: 22/23; tool_version 0.1.6\n")
        self.put("runtime/abi/salus_rt_one.h", "#pragma once\n")
        self.put("runtime/abi/salus_rt_two.h", "#pragma once\n")
        self.put("docs/architecture.md", "Uses 6 C ABI headers.\n")
        self.put("docs/architecture.ko.md", "6개의 C ABI 헤더를 사용합니다.\n")
        _, issues = self.parity.check(self.root)
        stale_paths = {i["path"] for i in issues if i["code"] == "stale-doc-fact"}
        self.assertEqual(stale_paths, {
            "docs/tui-architecture.md",
            "docs/07-regulatory.md",
            "docs/safety-manual.md",
            "docs/architecture.md",
            "docs/architecture.ko.md",
        })

        # Matching counts + allow directive produce 0 stale-doc-fact findings
        self.put("docs/tui-architecture.md", "POSIX only. <!-- doccheck-allow: stale-fact --> Windows Console API note\n")
        self.put("docs/07-regulatory.md", "Baseline prototype.\n")
        self.put("docs/safety-manual.md", "Class B: 2/2; VERSION\n")
        self.put("docs/architecture.md", "Uses 2 C ABI headers.\n")
        self.put("docs/architecture.ko.md", "2개의 C ABI 헤더를 사용합니다.\n")
        _, issues = self.parity.check(self.root)
        self.assertEqual(issues, [])

    def test_runtime_stdlib_and_expanded_abi_count_checks(self):
        self.put("compiler/prototype/Makefile", "RT_SOURCES := a.cpp b.cpp c.cpp\n")
        self.put("stdlib/salus/one.sal", "#![safety_class(B)]\n")
        self.put("stdlib/salus/two.sal", "#![safety_class(B)]\n")
        self.put("stdlib/salus/three.sal", "#![safety_class(B)]\n")
        self.put("stdlib/salus/four.sal", "#![safety_class(B)]\n")
        self.put("runtime/abi/salus_rt_a.h", "#pragma once\n")
        self.put("runtime/abi/salus_rt_b.h", "#pragma once\n")
        self.put(
            "CLAUDE.md",
            "- `libsalus_rt.a`: 2 C++20 runtime core sources + Monocypher\n"
            "- `stdlib/salus/`: 3 standard library modules\n",
        )
        self.put("docs/guide/status.md", 'Runs behind 5 `extern "C"` ABI headers with 2 C++20 runtime core `.cpp` files.\n')
        self.put("docs/guide/status.ko.md", '5종 `extern "C"` C ABI 헤더와 C++20 런타임 코어 `.cpp` 2개, 3개 표준 라이브러리 모듈.\n')
        _, issues = self.parity.check(self.root)
        stale = [(i["path"], i["message"]) for i in issues if i["code"] == "stale-doc-fact"]
        self.assertEqual(
            {p for p, _ in stale},
            {"CLAUDE.md", "docs/guide/status.md", "docs/guide/status.ko.md"},
        )
        self.assertTrue(any("RT_SOURCES .cpp count is 3" in m for _, m in stale))
        self.assertTrue(any("stdlib/salus/*.sal count is 4" in m for _, m in stale))
        self.assertTrue(any("salus_rt_*.h count is 2" in m for _, m in stale))

        self.put(
            "CLAUDE.md",
            "- `libsalus_rt.a`: 3 C++20 runtime core sources + Monocypher\n"
            "- `stdlib/salus/`: 4 standard library modules\n",
        )
        self.put("docs/guide/status.md", 'Runs behind 2 `extern "C"` ABI headers with 3 C++20 runtime core `.cpp` files.\n')
        self.put("docs/guide/status.ko.md", '2종 `extern "C"` C ABI 헤더와 C++20 런타임 코어 `.cpp` 3개, 4개 표준 라이브러리 모듈.\n')
        _, issues = self.parity.check(self.root)
        self.assertEqual(issues, [])

    def test_hangul_in_english_doc_enforcement(self):
        # Without a .ko.md sibling, Hangul in EN docs is ignored (preserves DocumentChecks)
        self.put("docs/solo.md", "# Solo\n임시 한국어 본문\n")
        self.assertEqual(self.parity.check(self.root)[1], [])

        # Adding .ko.md sibling enables enforcement, respecting allow markers & roadmap whitelist
        self.put("docs/pair.ko.md", "# 한글\n번역본입니다.\n")
        self.put(
            "docs/pair.md",
            "> **Language**: **English** | [한국어](pair.ko.md)\n"
            "Clean English text.\n"
            "// doc: roadmap(Class C 제품 적용, \"ok reason\", QA)\n"
            "// doc: roadmap(3D 렌더링, \"ok reason\", QA)\n"
            "// doc: roadmap(미허용 키, \"bad reason\", QA)\n"
            "Literal quote 한글 <!-- doccheck-allow: hangul -->\n"
            "# doccheck-allow: hangul\n"
            "printf '한글'\n"
            "<!-- doccheck-allow-start: hangul -->\n"
            "Fenced or quoted 한글 block\n"
            "<!-- doccheck-allow-end: hangul -->\n"
            "Leftover 한국어 prose\n",
        )
        # Excluded paths should never report hangul-in-english-doc
        self.put("review/frozen.ko.md", "# 동결\n")
        self.put("review/frozen.md", "원문\n")
        self.put("docs/korean-terminology.ko.md", "# 용어\n")
        self.put("docs/korean-terminology.md", "Preferred: 소멸자\n")

        _, issues = self.parity.check(self.root)
        flagged = [(i["path"], i["line"]) for i in issues if i["code"] == "hangul-in-english-doc"]
        self.assertEqual(flagged, [("docs/pair.md", 5), ("docs/pair.md", 12)])

    def test_word_abi_retired_script_ucum_and_svg_checks(self):
        self.write_claims_pair()
        self.put("README.md", "> **Language**: **English** | [한국어](README.ko.md)\n1 `Evidenced`, 0 `Tested`, 1 `Design only`.\n")
        self.put("README.ko.md", "> **언어**: [English](README.md) | **한국어**\n증거 확보 1건, 시험함 0건, 설계만 1건.\n")
        for n in ("pool", "net", "bytes", "db", "obs", "pacs", "sha", "ksx"):
            self.put(f"runtime/abi/salus_rt_{n}.h", "#pragma once\n")
        for i in range(4):
            self.put(f"stdlib/salus/m{i}.sal", "#![safety_class(B)]\n")
        self.put("compiler/prototype/frontend/units.cpp", "constexpr std::array<Atom, 31> kAtoms{};\n")
        self.put("runtime/adapters/kcenon_ecosystem.json", '{"repositories":{"a":{},"b":{}}}\n')
        self.put("docs/README.md", 'Nine exception-free extern "C" ABI headers.\n')
        self.put("SECURITY.md", "Runs python3 tools/salus_sbom_provenance.py in CI.\n")
        self.put("spec/diagnostics.md", "Supports 30 curated UCUM atoms.\n")
        self.put("spec/diagnostics.ko.md", "정규 단위 30종을 지원한다.\n")
        self.put(
            "docs/images/diagrams/system-overview-layers.svg",
            '<svg xmlns="http://www.w3.org/2000/svg">'
            '<text>23 Standard Library Modules</text>'
            '<text>Six exception-free headers</text>'
            '<text>23 Evidenced</text>'
            '</svg>\n',
        )
        self.put(
            "docs/images/diagrams/stdlib-module-architecture.svg",
            '<svg xmlns="http://www.w3.org/2000/svg">'
            '<text>Pure-Salus Core (9 Modules)</text>'
            '<text>All nine kcenon ecosystem systems</text>'
            '<text>Bridges 8 repos: thread</text>'
            '</svg>\n',
        )
        self.put("docs/images/diagrams/broken.svg", "<svg><broken></svg>\n")

        _, issues = self.parity.check(self.root)
        stale_msgs = {(i["path"], i["message"]) for i in issues if i["code"] == "stale-doc-fact"}
        self.assertTrue(any(p == "docs/README.md" and "stated 9 C ABI headers" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "SECURITY.md" and "salus_sbom_provenance.py" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "spec/diagnostics.md" and "30 UCUM unit atoms" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "spec/diagnostics.ko.md" and "30 UCUM unit atoms" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "docs/images/diagrams/system-overview-layers.svg" and "23 stdlib" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "docs/images/diagrams/system-overview-layers.svg" and "6 C ABI" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "docs/images/diagrams/system-overview-layers.svg" and "23 Evidenced" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "docs/images/diagrams/stdlib-module-architecture.svg" and "9 kcenon" in m for p, m in stale_msgs), issues)
        self.assertTrue(any(p == "docs/images/diagrams/stdlib-module-architecture.svg" and "8 kcenon" in m for p, m in stale_msgs), issues)
        # Tier sub-header "(9 Modules)" must not false-positive against 4 total stdlib modules
        self.assertFalse(any("9 stdlib" in m for _, m in stale_msgs), issues)
        invalid_svgs = [i for i in issues if i["code"] == "invalid-svg-xml"]
        self.assertEqual([i["path"] for i in invalid_svgs], ["docs/images/diagrams/broken.svg"])

        # Fix all reported items and verify clean pass
        (self.root / "docs/images/diagrams/broken.svg").unlink()
        self.put("docs/README.md", 'Eight exception-free extern "C" ABI headers.\n')
        self.put("SECURITY.md", "Runs salus sbom.\n")
        self.put("spec/diagnostics.md", "Supports 31 curated UCUM atoms.\n")
        self.put("spec/diagnostics.ko.md", "정규 단위 31종을 지원한다.\n")
        self.put(
            "docs/images/diagrams/system-overview-layers.svg",
            '<svg xmlns="http://www.w3.org/2000/svg">'
            '<text>4 Standard Library Modules</text>'
            '<text>Eight exception-free headers</text>'
            '<text>1 Evidenced</text>'
            '</svg>\n',
        )
        self.put(
            "docs/images/diagrams/stdlib-module-architecture.svg",
            '<svg xmlns="http://www.w3.org/2000/svg">'
            '<text>Pure-Salus Core (9 Modules)</text>'
            '<text>All two kcenon ecosystem systems</text>'
            '<text>Bridges 2 repos: a, b</text>'
            '</svg>\n',
        )
        _, issues = self.parity.check(self.root)
        self.assertEqual(issues, [])


class AnchorChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        for name in ("docs", "docs/prereg", "examples", "spec", "compiler/prototype"):
            (self.root / name).mkdir(parents=True, exist_ok=True)
        sys.path.insert(0, str(REPO / "tools/doccheck"))
        import anchors as anchors_mod
        self.anchors = anchors_mod

    def put(self, rel, text):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def test_non_md_links_backtick_links_historical_exemptions_and_flat_proto(self):
        self.put("docs/images/diagrams/ok.svg", "<svg/>\n")
        self.put("compiler/prototype/version.hpp", "#pragma once\n")
        self.put("docs/active.md", (
            "[valid svg](images/diagrams/ok.svg)\n"
            "[missing svg](images/diagrams/nope.svg)\n"
            "Syntax example: `[ignored](missing.md#heading)`\n"
            "Allowed: [old](missing.sh) <!-- doccheck-allow: stale-path -->\n"
            "Existing header `compiler/prototype/version.hpp` and moved `compiler/prototype/cli_sbom.cpp`\n"
        ))
        self.put("docs/prereg/hist.md", "[old](missing.py) `compiler/prototype/cli_sbom.cpp`\n")
        self.put("docs/anomalies.md", "[old](missing.py) `compiler/prototype/foo.cpp`\n")

        _, issues = self.anchors.check(self.root)
        broken = [(i["path"], i["line"], i["message"]) for i in issues if i["code"] == "broken-link"]
        self.assertEqual(len(broken), 2, broken)
        self.assertEqual(broken[0][:2], ("docs/active.md", 2))
        self.assertEqual(broken[1][:2], ("docs/active.md", 5))
        self.assertIn("compiler/prototype/cli_sbom.cpp", broken[1][2])
        self.assertEqual([i for i in issues if i["code"] == "broken-anchor"], [])


if __name__ == "__main__":
    unittest.main()
