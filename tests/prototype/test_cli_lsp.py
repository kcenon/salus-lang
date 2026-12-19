"""Tests for Unit E3 (#219): built-in stdio JSON-RPC 2.0 `salus lsp` server."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


def _frame(msg: dict) -> bytes:
    body = json.dumps(msg).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def _read_messages(raw: bytes) -> list[dict]:
    msgs = []
    pos = 0
    while pos < len(raw):
        sep = raw.find(b"\r\n\r\n", pos)
        if sep < 0:
            break
        headers = raw[pos:sep].decode("ascii", errors="replace")
        length = None
        for line in headers.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        if length is None:
            break
        start = sep + 4
        end = start + length
        msgs.append(json.loads(raw[start:end].decode("utf-8")))
        pos = end
    return msgs


class NativeLspTests(unittest.TestCase):
    def test_lsp_session_diagnostics_symbols_hover_definition_and_formatting(self) -> None:
        uri = "file:///tmp/salus_lsp_test.sal"
        valid_src = (
            "module demo;\n"
            "\n"
            "fn double_it(n: i32) -> i32 { n * 2 }\n"
            "\n"
            "export fn main() -> i32 {\n"
            "    let dose: i32 = double_it(21);\n"
            "    return dose;\n"
            "}\n"
        )
        broken_src = (
            "module demo;\n"
            "export fn main() -> i32 {\n"
            "    let bad: i32 = \"not-an-int\";\n"
            "    return bad;\n"
            "}\n"
        )

        requests = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
            {"jsonrpc": "2.0", "method": "initialized", "params": {}},
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": valid_src}},
            },
            {"jsonrpc": "2.0", "id": 2, "method": "textDocument/documentSymbol", "params": {"textDocument": {"uri": uri}}},
            {
                "jsonrpc": "2.0",
                "id": 3,
                "method": "textDocument/hover",
                "params": {"textDocument": {"uri": uri}, "position": {"line": 6, "character": 12}},
            },
            {
                "jsonrpc": "2.0",
                "id": 4,
                "method": "textDocument/definition",
                "params": {"textDocument": {"uri": uri}, "position": {"line": 6, "character": 12}},
            },
            {
                "jsonrpc": "2.0",
                "id": 5,
                "method": "textDocument/formatting",
                "params": {"textDocument": {"uri": uri}, "options": {"tabSize": 4, "insertSpaces": True}},
            },
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": broken_src}]},
            },
            {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
            {"jsonrpc": "2.0", "method": "exit", "params": None},
        ]

        stdin_bytes = b"".join(_frame(m) for m in requests)
        proc = subprocess.run(
            [str(SALUS), "lsp"],
            input=stdin_bytes,
            capture_output=True,
            timeout=15,
        )
        self.assertEqual(proc.returncode, 0, f"stderr:\n{proc.stderr.decode('utf-8', errors='replace')}")

        messages = _read_messages(proc.stdout)
        by_id = {m["id"]: m for m in messages if "id" in m}
        notifs = [m for m in messages if "method" in m]

        # 1) initialize capabilities
        caps = by_id[1]["result"]["capabilities"]
        self.assertTrue(caps["hoverProvider"])
        self.assertTrue(caps["definitionProvider"])
        self.assertTrue(caps["referencesProvider"])
        self.assertTrue(caps["documentSymbolProvider"])
        self.assertTrue(caps["documentFormattingProvider"])
        self.assertIn("triggerCharacters", caps["completionProvider"])

        # 2) documentSymbol includes double_it, main, and dose
        sym_names = {s["name"] for s in by_id[2]["result"]}
        self.assertIn("double_it", sym_names)
        self.assertIn("main", sym_names)
        self.assertIn("dose", sym_names)

        # 3) hover on `dose` (line 6, col 12) returns its Salus type
        hover = by_id[3]["result"]
        self.assertIsNotNone(hover)
        self.assertIn("dose", hover["contents"]["value"])
        self.assertIn("i32", hover["contents"]["value"])

        # 4) definition on `dose` jumps to line 5 declaration
        defn = by_id[4]["result"]
        self.assertIsNotNone(defn)
        self.assertEqual(defn["uri"], uri)
        self.assertEqual(defn["range"]["start"]["line"], 5)

        # 5) formatting returns a valid TextEdit
        edits = by_id[5]["result"]
        self.assertEqual(len(edits), 1)
        self.assertIn("module demo;", edits[0]["newText"])

        # 6) publishDiagnostics: first didOpen -> 0 errors; didChange -> E_TYPE error
        diag_notifs = [n["params"]["diagnostics"] for n in notifs if n["method"] == "textDocument/publishDiagnostics"]
        self.assertGreaterEqual(len(diag_notifs), 2)
        self.assertEqual(diag_notifs[0], [])
        self.assertGreaterEqual(len(diag_notifs[1]), 1)
        self.assertEqual(diag_notifs[1][0]["code"], "E_TYPE")

        # 7) shutdown returns null
        self.assertIsNone(by_id[6]["result"])

    def test_lsp_completion_references_and_cross_file_definition(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            helper_path = root / "helper.sal"
            main_path = root / "main.sal"
            helper_path.write_text(
                "module helper;\n"
                "\n"
                "fn secret_fn() -> i32 { 1 }\n"
                "\n"
                "export fn add(a: i32, b: i32) -> i32 { a + b }\n"
                "export const FACTOR: i32 = 10;\n",
                encoding="utf-8",
            )
            main_src = (
                "module app;\n"
                "import helper;\n"
                "\n"
                "export fn main() -> i32 {\n"
                "    let total: i32 = helper::add(20, 22);\n"
                "    let doubled: i32 = total + total;\n"
                "    return doubled;\n"
                "}\n"
            )
            main_path.write_text(main_src, encoding="utf-8")
            main_uri = main_path.as_uri()
            helper_uri = helper_path.as_uri()

            # Mid-edit buffer with incomplete `helper::` and `import salus.` lines
            edit_src = (
                "module app;\n"
                "import helper;\n"
                "import salus.ht\n"
                "\n"
                "export fn main() -> i32 {\n"
                "    let x: i32 = helper::a\n"
                "    return tot\n"
                "}\n"
            )

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": main_uri, "languageId": "salus", "version": 1, "text": main_src}},
                },
                # Cross-file definition on `helper::add` (line 4, col 30)
                {
                    "jsonrpc": "2.0",
                    "id": 2,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 4, "character": 30}},
                },
                # References on `total` (line 5, col 25) with includeDeclaration=true
                {
                    "jsonrpc": "2.0",
                    "id": 3,
                    "method": "textDocument/references",
                    "params": {
                        "textDocument": {"uri": main_uri},
                        "position": {"line": 5, "character": 25},
                        "context": {"includeDeclaration": True},
                    },
                },
                # References on `total` with includeDeclaration=false
                {
                    "jsonrpc": "2.0",
                    "id": 4,
                    "method": "textDocument/references",
                    "params": {
                        "textDocument": {"uri": main_uri},
                        "position": {"line": 5, "character": 25},
                        "context": {"includeDeclaration": False},
                    },
                },
                # General completion for prefix `tot` on valid buffer
                {
                    "jsonrpc": "2.0",
                    "id": 5,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 5, "character": 26}},
                },
                # Switch to mid-edit buffer for `import salus.ht` and `helper::a`
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {"textDocument": {"uri": main_uri, "version": 2}, "contentChanges": [{"text": edit_src}]},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 6,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 2, "character": 15}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 7,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 5, "character": 26}},
                },
                {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]

            proc = subprocess.run(
                [str(SALUS), "lsp"],
                input=b"".join(_frame(m) for m in requests),
                capture_output=True,
                timeout=15,
            )
            self.assertEqual(proc.returncode, 0, f"stderr:\n{proc.stderr.decode('utf-8', errors='replace')}")
            by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}

            # Cross-file definition jumps to helper.sal line 4 (`export fn add`)
            defn = by_id[2]["result"]
            self.assertIsNotNone(defn)
            self.assertEqual(defn["uri"], helper_uri)
            self.assertEqual(defn["range"]["start"]["line"], 4)

            # References with and without declaration
            refs_all = by_id[3]["result"]
            refs_uses = by_id[4]["result"]
            self.assertEqual(len(refs_all), 3)
            self.assertEqual(len(refs_uses), 2)

            # General completion includes local symbol `total`
            gen_labels = {item["label"] for item in by_id[5]["result"]}
            self.assertIn("total", gen_labels)

            # `import salus.ht` suggests `http`
            std_labels = {item["label"] for item in by_id[6]["result"]}
            self.assertIn("http", std_labels)

            # `helper::a` suggests exported `add` and NOT private `secret_fn`
            mod_labels = {item["label"] for item in by_id[7]["result"]}
            self.assertIn("add", mod_labels)
            self.assertNotIn("secret_fn", mod_labels)

    def test_lsp_rename_and_code_actions(self) -> None:
        uri = "file:///tmp/salus_lsp_rename.sal"
        unformatted_src = (
            "module demo;\n"
            "export fn main() -> i32 {\n"
            "let count: i32 = 1;\n"
            "let next: i32 = count + count;\n"
            "return next;\n"
            "}\n"
        )
        no_module_uri = "file:///tmp/salus_lsp_nomod.sal"
        no_module_src = "export fn main() -> i32 { 0 }\n"

        requests = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": unformatted_src}},
            },
            # prepareRename on `count` (line 3, col 18)
            {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/prepareRename",
                "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 18}},
            },
            # rename `count` -> `total_count`
            {
                "jsonrpc": "2.0",
                "id": 3,
                "method": "textDocument/rename",
                "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 18}, "newName": "total_count"},
            },
            # codeAction on unformatted valid document -> offers Format Salus document
            {
                "jsonrpc": "2.0",
                "id": 4,
                "method": "textDocument/codeAction",
                "params": {
                    "textDocument": {"uri": uri},
                    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 5, "character": 1}},
                    "context": {"diagnostics": []},
                },
            },
            # didOpen missing-module doc + codeAction with E_SYNTAX diagnostic -> offers Add module declaration
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": no_module_uri, "languageId": "salus", "version": 1, "text": no_module_src}},
            },
            {
                "jsonrpc": "2.0",
                "id": 5,
                "method": "textDocument/codeAction",
                "params": {
                    "textDocument": {"uri": no_module_uri},
                    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 6}},
                    "context": {"diagnostics": [{"code": "E_SYNTAX", "message": "expected 'module' declaration"}]},
                },
            },
            {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
            {"jsonrpc": "2.0", "method": "exit", "params": None},
        ]

        proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
        by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}

        caps = by_id[1]["result"]["capabilities"]
        self.assertTrue(caps["renameProvider"]["prepareProvider"])
        self.assertTrue(caps["codeActionProvider"])

        prep = by_id[2]["result"]
        self.assertIsNotNone(prep)
        self.assertEqual(prep["placeholder"], "count")

        ren = by_id[3]["result"]
        self.assertIsNotNone(ren)
        edits = ren["changes"][uri]
        self.assertEqual(len(edits), 3)
        self.assertTrue(all(e["newText"] == "total_count" for e in edits))

        fmt_actions = by_id[4]["result"]
        self.assertTrue(any(a["kind"] == "source.formatDocument" for a in fmt_actions))

        mod_actions = by_id[5]["result"]
        self.assertTrue(any(a["kind"] == "quickfix" and "module" in a["title"].lower() for a in mod_actions))

    def test_lsp_workspace_symbol_signature_help_and_cross_file_rename(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp).resolve()
            helper_path = tmp_path / "helper.sal"
            main_path = tmp_path / "main.sal"
            helper_src = (
                "module helper;\n"
                "\n"
                "export fn compute_dose(weight_kg: i32, factor: i32) -> i32 {\n"
                "    return weight_kg * factor;\n"
                "}\n"
                "\n"
                "export struct DoseRecord { value: i32; }\n"
            )
            main_src = (
                "module app;\n"
                "import helper;\n"
                "\n"
                "export fn main() -> i32 {\n"
                "    let d: i32 = helper::compute_dose(70, 2);\n"
                "    return d;\n"
                "}\n"
            )
            helper_path.write_text(helper_src, encoding="utf-8")
            main_path.write_text(main_src, encoding="utf-8")
            helper_uri = helper_path.as_uri()
            main_uri = main_path.as_uri()

            requests = [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {"rootUri": tmp_path.as_uri(), "capabilities": {}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": main_uri, "languageId": "salus", "version": 1, "text": main_src}},
                },
                # workspace/symbol query for "dose"
                {
                    "jsonrpc": "2.0",
                    "id": 2,
                    "method": "workspace/symbol",
                    "params": {"query": "dose"},
                },
                # signatureHelp inside helper::compute_dose(70, 2) on 2nd param (line 4, char 43)
                {
                    "jsonrpc": "2.0",
                    "id": 3,
                    "method": "textDocument/signatureHelp",
                    "params": {"textDocument": {"uri": main_uri}, "position": {"line": 4, "character": 43}},
                },
                # cross-file references from usage `helper::compute_dose` (line 4, char 30)
                {
                    "jsonrpc": "2.0",
                    "id": 4,
                    "method": "textDocument/references",
                    "params": {
                        "textDocument": {"uri": main_uri},
                        "position": {"line": 4, "character": 30},
                        "context": {"includeDeclaration": True},
                    },
                },
                # cross-file rename from usage `helper::compute_dose` -> `calc_dose`
                {
                    "jsonrpc": "2.0",
                    "id": 5,
                    "method": "textDocument/rename",
                    "params": {
                        "textDocument": {"uri": main_uri},
                        "position": {"line": 4, "character": 30},
                        "newName": "calc_dose",
                    },
                },
                {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]

            proc = subprocess.run(
                [str(SALUS), "lsp"],
                input=b"".join(_frame(m) for m in requests),
                capture_output=True,
                timeout=15,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}

            caps = by_id[1]["result"]["capabilities"]
            self.assertTrue(caps["workspaceSymbolProvider"])
            self.assertIn("(", caps["signatureHelpProvider"]["triggerCharacters"])

            ws_names = {s["name"] for s in by_id[2]["result"]}
            self.assertIn("compute_dose", ws_names)
            self.assertIn("DoseRecord", ws_names)

            sig = by_id[3]["result"]
            self.assertIsNotNone(sig)
            self.assertEqual(sig["activeParameter"], 1)
            self.assertIn("compute_dose(weight_kg: i32, factor: i32) -> i32", sig["signatures"][0]["label"])

            refs = by_id[4]["result"]
            ref_uris = {r["uri"] for r in refs}
            self.assertIn(main_uri, ref_uris)
            self.assertIn(helper_uri, ref_uris)

            ren = by_id[5]["result"]
            self.assertIsNotNone(ren)
            self.assertIn(main_uri, ren["changes"])
            self.assertIn(helper_uri, ren["changes"])
            self.assertEqual(ren["changes"][main_uri][0]["newText"], "calc_dose")
            self.assertEqual(ren["changes"][helper_uri][0]["newText"], "calc_dose")

    def test_salus_test_glob_filter_and_junit_report(self) -> None:
        import xml.etree.ElementTree as ET

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            suite = tmp_path / "suite.sal"
            suite.write_text(
                "module suite;\n\n"
                "#[test]\nfn math_add_ok() -> i32 { return 0; }\n\n"
                "#[test]\nfn math_sub_fail() -> i32 { assert(1 == 2); return 0; }\n\n"
                "#[test]\nfn other_case() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            junit_path = tmp_path / "junit.xml"
            res = subprocess.run(
                [str(SALUS), "test", "--filter", "math_*", "--junit", str(junit_path), str(suite)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 1)
            self.assertIn("passed math_add_ok", res.stdout)
            self.assertIn("failed math_sub_fail", res.stdout)
            self.assertNotIn("other_case", res.stdout)

            tree = ET.parse(junit_path)
            root = tree.getroot()
            self.assertEqual(root.tag, "testsuites")
            ts = root.find("testsuite")
            self.assertIsNotNone(ts)
            self.assertEqual(ts.attrib["tests"], "2")
            self.assertEqual(ts.attrib["failures"], "1")
            cases = {tc.attrib["name"]: tc for tc in ts.findall("testcase")}
            self.assertEqual(set(cases.keys()), {"math_add_ok", "math_sub_fail"})
            self.assertIsNone(cases["math_add_ok"].find("failure"))
            self.assertIsNotNone(cases["math_sub_fail"].find("failure"))

            # H8 regression (#241): --filter + unmatched --verifies must fail with E_TEST_NONE (never false green)
            unmatched = subprocess.run(
                [str(SALUS), "test", "--filter", "math_add_ok", "--verifies", "REQ-999", str(suite)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(unmatched.returncode, 1)
            self.assertIn("E_TEST_NONE", unmatched.stderr)

    def test_index_assign_rejects_moving_container_on_rhs(self) -> None:
        # C0 regression (#241): v[0] = consume(v) must be rejected by ownership checker with E_MOVE
        with tempfile.TemporaryDirectory() as tmp:
            prog = Path(tmp) / "uaf.sal"
            prog.write_text(
                "module uaf;\n"
                "fn consume(x: Vec<i32>) -> i32 { return x.len(); }\n"
                "fn main() -> i32 {\n"
                "    var v = Vec::<i32>::new();\n"
                "    v.push(1);\n"
                "    v[0] = consume(v);\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            chk = subprocess.run([str(SALUS), "check", str(prog)], capture_output=True, text=True)
            self.assertEqual(chk.returncode, 1)
            self.assertIn("E_MOVE", chk.stderr)

    def test_lsp_rejects_negative_content_length_and_deep_json_and_param_rename_scope(self) -> None:
        # H6 regression (#241): negative Content-Length must exit cleanly without crashing
        bad_len = subprocess.run(
            [str(SALUS), "lsp"],
            input=b"Content-Length: -1\r\n\r\n{}",
            capture_output=True,
            timeout=10,
        )
        self.assertEqual(bad_len.returncode, 0)

        # H6 regression (#241): deeply nested JSON (>64) must not stack-overflow
        deep = b"[" * 120 + b"]" * 120
        deep_frame = f"Content-Length: {len(deep)}\r\n\r\n".encode("ascii") + deep
        deep_run = subprocess.run([str(SALUS), "lsp"], input=deep_frame, capture_output=True, timeout=10)
        self.assertEqual(deep_run.returncode, 0)

        # H7 regression (#241): renaming parameter `weight_kg` on `export fn compute_dose(...)` line
        # must NOT touch `main.sal`, and comments/strings mentioning `helper::compute_dose` must NOT be renamed.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp).resolve()
            helper_path = tmp_path / "helper.sal"
            main_path = tmp_path / "main.sal"
            helper_src = "module helper;\nexport fn compute_dose(weight_kg: i32) -> i32 { return weight_kg * 2; }\n"
            main_src = (
                "module app;\nimport helper;\n"
                "// comment: helper::compute_dose\n"
                "export fn main() -> i32 {\n"
                "    let note: str = \"helper::compute_dose\";\n"
                "    return helper::compute_dose(10);\n"
                "}\n"
            )
            helper_path.write_text(helper_src, encoding="utf-8")
            main_path.write_text(main_src, encoding="utf-8")
            helper_uri = helper_path.as_uri()
            main_uri = main_path.as_uri()

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": tmp_path.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_uri, "languageId": "salus", "version": 1, "text": helper_src}}},
                # Rename parameter `weight_kg` at line 1, char 25 (same line as `export fn compute_dose`)
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": helper_uri}, "position": {"line": 1, "character": 25}, "newName": "mass_kg"}},
                # Rename `compute_dose` itself at line 1, char 12
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/rename", "params": {"textDocument": {"uri": helper_uri}, "position": {"line": 1, "character": 12}, "newName": "calc_dose"}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0)
            by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}

            # Param rename must only edit helper.sal, NOT main.sal
            param_ren = by_id[2]["result"]
            self.assertIsNotNone(param_ren)
            self.assertNotIn(main_uri, param_ren["changes"])

            # Exported fn rename must edit main.sal ONLY on line 5 (call), NOT line 2 (comment) or line 4 (string)
            fn_ren = by_id[3]["result"]
            self.assertIsNotNone(fn_ren)
            self.assertIn(main_uri, fn_ren["changes"])
            edited_lines = [e["range"]["start"]["line"] for e in fn_ren["changes"][main_uri]]
            self.assertEqual(edited_lines, [5])

    def test_lsp_utf16_column_offsets_with_korean_prefix(self) -> None:
        # Q6 regression (#247): non-ASCII (Korean) characters before a qualified call must report UTF-16 columns,
        # not UTF-8 byte offsets.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp).resolve()
            helper_path = tmp_path / "helper.sal"
            main_path = tmp_path / "main.sal"
            helper_src = "module helper;\nexport fn dose(x: i32) -> i32 { return x; }\n"
            call_line = '    let s: str = "환자"; return helper::dose(1);'
            main_src = f"module app;\nimport helper;\nexport fn main() -> i32 {{\n{call_line}\n}}\n"
            helper_path.write_text(helper_src, encoding="utf-8")
            main_path.write_text(main_src, encoding="utf-8")
            helper_uri = helper_path.as_uri()
            main_uri = main_path.as_uri()

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": tmp_path.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_uri, "languageId": "salus", "version": 1, "text": helper_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/rename", "params": {"textDocument": {"uri": helper_uri}, "position": {"line": 1, "character": 11}, "newName": "calc"}},
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0)
            by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}
            edits = by_id[2]["result"]["changes"][main_uri]
            self.assertEqual(len(edits), 1)
            expected_start = call_line.index("dose")  # Python str index == UTF-16 code units for BMP Korean
            expected_end = expected_start + len("dose")
            self.assertEqual(edits[0]["range"]["start"]["character"], expected_start)
            self.assertEqual(edits[0]["range"]["end"]["character"], expected_end)

    def test_lsp_publishes_safety_class_diagnostics(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            main_path = root / "safety.sal"
            uri = main_path.as_uri()
            class_b_missing_req = (
                "#![safety_class(B)]\n"
                "module app.lsp_b;\n"
                "export fn f() -> i32 { 1 }\n"
                "fn main() {}\n"
            )
            class_c_unsafe = (
                "#![safety_class(C)]\n"
                "module app.lsp_c;\n"
                "fn main() { let x = #[safety(\"test\")] unsafe { 1 }; io::println(x); }\n"
            )
            class_b_valid_stdlib = (
                "#![safety_class(B)]\n"
                "module app.lsp_b_ok;\n"
                "import salus.math;\n"
                "fn main() { io::println(math::clamp_i32(9, 0, 5)); }\n"
            )
            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": root.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": class_b_missing_req}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": class_c_unsafe}]}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 3}, "contentChanges": [{"text": class_b_valid_stdlib}]}},
                {"jsonrpc": "2.0", "id": 2, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            diag_notifs = [
                m["params"]["diagnostics"]
                for m in _read_messages(proc.stdout)
                if m.get("method") == "textDocument/publishDiagnostics"
            ]
            self.assertEqual(len(diag_notifs), 3)
            self.assertEqual(diag_notifs[0][0]["code"], "E_PROFILE")
            self.assertIn("[CL-13]", diag_notifs[0][0]["message"])
            self.assertEqual(diag_notifs[1][0]["code"], "E_TYPE")
            self.assertEqual(diag_notifs[2], [])


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
