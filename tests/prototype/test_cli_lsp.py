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
    def test_salproj_checks_source_config_lint_foreign_rename_imports_and_formatting(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "app.salproj").write_text('entry "main.sal";\nchecks "checks";\n', encoding="utf-8")
            (root / "lib").mkdir()
            (root / "checks").mkdir()
            helper_p = root / "lib/helper.sal"
            helper_p.write_text("module lib.helper;\n\nexport fn answer() -> i32 { 42 }\n", encoding="utf-8")
            reexp_p = root / "lib/reexp.sal"
            reexp_p.write_text("module lib.reexp;\n\nexport import lib.helper;\n", encoding="utf-8")
            shared_p = root / "lib/shared.sal"
            shared_p.write_text("module lib.shared;\n\nexport fn ping() -> i32 { 7 }\n", encoding="utf-8")
            main_p = root / "main.sal"
            main_p.write_text("module app;\n\nimport lib.helper;\n\nexport fn main() -> i32 { helper::answer() }\n", encoding="utf-8")
            checks_p = root / "checks/test_ok.sal"
            checks_src = (
                "module checks.test_ok;\n"
                "\n"
                "import lib.helper.{ answer };\n"
                "\n"
                "/* import bogus.commented; */\n"
                "#[test]\n"
                "fn ok() {\n"
                "    let n: i32 = answer();\n"
                "    assert(n == 42);\n"
                "}\n"
            )
            checks_p.write_text(checks_src, encoding="utf-8")
            imp_a = root / "imp_a.sal"
            imp_a.write_text("module imp_a;\n\nimport lib.shared;\n\nexport fn a() -> i32 { shared::ping() }\n", encoding="utf-8")
            imp_b = root / "imp_b.sal"
            imp_b.write_text("module imp_b;\n\nimport lib.shared;\n\nexport fn b() -> i32 { shared::ping() }\n", encoding="utf-8")

            c_uri = checks_p.resolve().as_uri()
            a_uri = imp_a.resolve().as_uri()
            b_uri = imp_b.resolve().as_uri()
            s_uri = shared_p.resolve().as_uri()
            no_mod_p = root / "checks/no_mod.sal"
            no_mod_p.write_text("fn f() {\n    return;\n}\n", encoding="utf-8")
            nm_uri = no_mod_p.resolve().as_uri()

            # Break shared.sal on disk to test multi-importer foreign diagnostic preservation.
            shared_p.write_text("module lib.shared;\n\nexport fn ping() -> i32 { \"bad\" }\n", encoding="utf-8")

            reqs = [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "rootUri": root.resolve().as_uri(),
                        "workspaceFolders": [{"uri": root.resolve().as_uri(), "name": "app"}],
                        "initializationOptions": {
                            "lint": {"enabled": True, "requireMain": True, "maxErrors": 16},
                            "formatting": {"insertSpaces": True, "tabSize": 2},
                        },
                        "capabilities": {},
                    },
                },
                {"jsonrpc": "2.0", "method": "initialized", "params": {}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": c_uri, "languageId": "salus", "version": 1, "text": checks_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/definition",
                 "params": {"textDocument": {"uri": c_uri}, "position": {"line": 7, "character": 18}}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/formatting",
                 "params": {"textDocument": {"uri": c_uri}, "options": {"tabSize": 4, "insertSpaces": True}}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/rename",
                 "params": {"textDocument": {"uri": c_uri}, "position": {"line": 7, "character": 18}, "newName": "fn"}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename",
                 "params": {"textDocument": {"uri": c_uri}, "position": {"line": 7, "character": 18}, "newName": "isize"}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": nm_uri, "languageId": "salus", "version": 1, "text": no_mod_p.read_text(encoding="utf-8")}}},
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/codeAction",
                 "params": {"textDocument": {"uri": nm_uri}, "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 1}},
                            "context": {"diagnostics": [{"code": "E_SYNTAX", "message": "expected module"}]}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": a_uri, "languageId": "salus", "version": 1, "text": imp_a.read_text(encoding="utf-8")}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": b_uri, "languageId": "salus", "version": 1, "text": imp_b.read_text(encoding="utf-8")}}},
                {"jsonrpc": "2.0", "method": "salus/configurationChanged",
                 "params": {"lint": {"enabled": False, "requireMain": True, "maxErrors": 16}}},
                {"jsonrpc": "2.0", "method": "salus/configurationChanged",
                 "params": {"lint": {"enabled": True, "requireMain": True, "maxErrors": 16}}},
                {"jsonrpc": "2.0", "id": 7, "method": "salus/lintDocument", "params": {"uri": a_uri}},
                {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in reqs),
                                  capture_output=True, timeout=15, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            msgs = _read_messages(proc.stdout)
            by_id = {m["id"]: m for m in msgs if "id" in m}
            diags_by_uri = [m["params"] for m in msgs if m.get("method") == "textDocument/publishDiagnostics"]

            # checks/ file resolves lib.helper & skips E_NO_MAIN cleanly despite requireMain=True.
            c_diags = [p["diagnostics"] for p in diags_by_uri if p["uri"] == c_uri]
            self.assertEqual(c_diags[0], [])
            self.assertTrue(by_id[2]["result"]["uri"].endswith("/lib/helper.sal"))
            # Already formatted document returns [].
            self.assertEqual(by_id[3]["result"], [])
            # Reserved keywords & unsupported primitives rejected with -32602.
            self.assertEqual(by_id[4]["error"]["code"], -32602)
            self.assertEqual(by_id[5]["error"]["code"], -32602)
            # Quick fix includes module declaration edit.
            self.assertTrue(any("module " in json.dumps(a) for a in by_id[6]["result"]))
            # Foreign & importer diagnostics carry source == "Salus" and shared.sal foreign error is preserved.
            s_diags = [p["diagnostics"] for p in diags_by_uri if p["uri"] == s_uri and p["diagnostics"]]
            self.assertTrue(s_diags)
            self.assertTrue(all(d.get("source") == "Salus" for d in s_diags[-1]))
            a_diags = [p["diagnostics"] for p in diags_by_uri if p["uri"] == a_uri and p["diagnostics"]]
            self.assertTrue(a_diags)
            self.assertEqual(a_diags[-1][0]["range"], {"start": {"line": 2, "character": 7}, "end": {"line": 2, "character": 17}})
            self.assertEqual(
                a_diags[-1][0]["relatedInformation"][0]["location"],
                {"uri": s_uri, "range": s_diags[-1][0]["range"]},
            )
            self.assertTrue(by_id[7]["result"])

    def test_client_handles_missing_module_quick_fix_and_commented_import_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lib").mkdir()
            shared_p = root / "lib/shared.sal"
            shared_p.write_text('module lib.shared;\n\nexport fn ping() -> i32 { "bad" }\n', encoding="utf-8")
            importer_p = root / "other.sal"
            imp_line = "import /* normal comment */ lib.shared;"
            importer_src = f"module other;\n{imp_line}\nfn main() {{}}\n"
            importer_p.write_text(importer_src, encoding="utf-8")
            no_mod_src = "fn main() {}\n"
            unfmt_src = "module unfmt; fn main(){}\n"

            s_uri = shared_p.as_uri()
            o_uri = importer_p.as_uri()
            nm_uri = (root / "no_mod.sal").as_uri()
            uf_uri = (root / "unfmt.sal").as_uri()

            reqs = [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "rootUri": root.as_uri(),
                        "initializationOptions": {
                            "lint": {"enabled": True, "requireMain": True, "maxErrors": 50},
                            "clientHandlesMissingModuleQuickFix": True,
                        },
                        "capabilities": {},
                    },
                },
                {"jsonrpc": "2.0", "method": "initialized", "params": {}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": nm_uri, "languageId": "salus", "version": 1, "text": no_mod_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "salus/missingModule", "params": {"uri": nm_uri, "version": 1}},
                {
                    "jsonrpc": "2.0",
                    "id": 3,
                    "method": "textDocument/codeAction",
                    "params": {
                        "textDocument": {"uri": nm_uri},
                        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 2}},
                        "context": {"diagnostics": [{"code": "E_SYNTAX", "message": "expected 'module' declaration"}]},
                    },
                },
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": uf_uri, "languageId": "salus", "version": 1, "text": unfmt_src}}},
                {
                    "jsonrpc": "2.0",
                    "id": 4,
                    "method": "textDocument/codeAction",
                    "params": {
                        "textDocument": {"uri": uf_uri},
                        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 6}},
                        "context": {"diagnostics": []},
                    },
                },
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": o_uri, "languageId": "salus", "version": 1, "text": importer_src}}},
                {"jsonrpc": "2.0", "id": 5, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in reqs),
                                  capture_output=True, timeout=15, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            msgs = _read_messages(proc.stdout)
            by_id = {m["id"]: m for m in msgs if "id" in m}
            diags = [m["params"] for m in msgs if m.get("method") == "textDocument/publishDiagnostics"]

            self.assertEqual(by_id[2]["result"], {"line": 0, "character": 0})
            self.assertFalse(any(a.get("title") == "Add module declaration" for a in by_id[3]["result"]))
            self.assertTrue(any(a.get("kind") == "source.formatDocument" for a in by_id[4]["result"]))

            foreign = [p["diagnostics"] for p in diags if p["uri"] == s_uri and p["diagnostics"]][-1]
            summary = [p["diagnostics"] for p in diags if p["uri"] == o_uri and p["diagnostics"]][-1][0]
            col = imp_line.index("lib.shared")
            self.assertEqual(summary["range"], {"start": {"line": 1, "character": col}, "end": {"line": 1, "character": col + len("lib.shared")}})
            self.assertEqual(summary["relatedInformation"][0]["location"], {"uri": s_uri, "range": foreign[0]["range"]})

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

            # prepareRename at imported call site `helper::dose` in main.sal with UTF-16 Korean prefix
            dose_char = expected_start + 1
            cross_reqs = [
                {"jsonrpc": "2.0", "id": 10, "method": "initialize", "params": {"rootUri": tmp_path.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": main_uri, "languageId": "salus", "version": 1, "text": main_src}}},
                {"jsonrpc": "2.0", "id": 11, "method": "textDocument/prepareRename", "params": {"textDocument": {"uri": main_uri}, "position": {"line": 3, "character": dose_char}}},
                {"jsonrpc": "2.0", "id": 12, "method": "textDocument/rename", "params": {"textDocument": {"uri": main_uri}, "position": {"line": 3, "character": dose_char}, "newName": "calc_dose"}},
                {"jsonrpc": "2.0", "id": 13, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            cproc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in cross_reqs), capture_output=True, timeout=15)
            self.assertEqual(cproc.returncode, 0)
            cby_id = {m["id"]: m for m in _read_messages(cproc.stdout) if "id" in m}
            prep = cby_id[11]["result"]
            self.assertIsNotNone(prep)
            self.assertEqual(prep["placeholder"], "dose")
            self.assertEqual(prep["range"]["start"], {"line": 3, "character": expected_start})
            self.assertEqual(prep["range"]["end"], {"line": 3, "character": expected_end})
            cedits = cby_id[12]["result"]["changes"][main_uri]
            self.assertEqual(len(cedits), 1)
            self.assertEqual(cedits[0]["range"], prep["range"])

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

    def test_lsp_dot_completion_and_live_stdlib_builtins(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            main_path = root / "dot_app.sal"
            uri = main_path.as_uri()
            env_mod_path = root / "env_app.sal"
            env_uri = env_mod_path.as_uri()

            src = "\n".join([
                "module dot_app;",
                "concept Tagged {",
                "    fn get_tag(&self) -> str;",
                "}",
                "struct Dose {",
                "    mg: f64;",
                "    tag: str;",
                "    fn double_mg(&self) -> f64 { self.mg * 2.0 }",
                "}",
                "impl Tagged for Dose {",
                "    fn get_tag(&self) -> str { self.tag }",
                "}",
                "fn make_dose() -> Dose { Dose { mg: 5.0, tag: \"ok\" } }",
                "fn check_members(xs: Vec<i32>, opt: Option<i32>, phi: Phi<str>) {",
                "    let inferred = make_dose();",
                "    inferred.",
                "}",
            ]) + "\n"
            src_prefix = src.replace("    inferred.\n", "    inferred.do\n")
            src_xs = src.replace("    inferred.\n", "    xs.\n")
            src_opt = src.replace("    inferred.\n", "    opt.\n")
            src_phi = src.replace("    inferred.\n", "    phi.\n")
            src_io = src.replace("    inferred.\n", "    io::\n")
            src_time = src.replace("    inferred.\n", "    time::\n")
            src_env = src.replace("    inferred.\n", "    env::\n")
            src_gen = src.replace("    inferred.\n", "    let \n")
            src_stdlib = "module dot_app;\nimport salus.\nfn main() {}\n"
            env_src = "module env_app;\nimport salus.env;\nfn f() {\n    env::\n}\n"

            def complete(doc_uri: str, req_id: int, line: int, text_before: str) -> dict:
                char = len(text_before.encode("utf-16-le")) // 2
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": doc_uri}, "position": {"line": line, "character": char}},
                }

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": root.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": src_stdlib}}},
                complete(uri, 2, 1, "import salus."),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": src}]}},
                complete(uri, 3, 15, "    inferred."),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 3}, "contentChanges": [{"text": src_prefix}]}},
                complete(uri, 4, 15, "    inferred.do"),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 4}, "contentChanges": [{"text": src_xs}]}},
                complete(uri, 5, 15, "    xs."),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 5}, "contentChanges": [{"text": src_opt}]}},
                complete(uri, 6, 15, "    opt."),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 6}, "contentChanges": [{"text": src_phi}]}},
                complete(uri, 7, 15, "    phi."),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 7}, "contentChanges": [{"text": src_io}]}},
                complete(uri, 8, 15, "    io::"),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 8}, "contentChanges": [{"text": src_time}]}},
                complete(uri, 9, 15, "    time::"),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 9}, "contentChanges": [{"text": src_env}]}},
                complete(uri, 10, 15, "    env::"),
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 10}, "contentChanges": [{"text": src_gen}]}},
                complete(uri, 11, 15, "    let "),
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": env_uri, "languageId": "salus", "version": 1, "text": env_src}}},
                complete(env_uri, 12, 3, "    env::"),
                {"jsonrpc": "2.0", "id": 13, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m["result"] for m in _read_messages(proc.stdout) if "id" in m}

            stdlib_labels = {x["label"] for x in by_id[2]}
            for real_mod in ("http", "hl7", "fhir", "audit", "workflow"):
                self.assertIn(real_mod, stdlib_labels)
            for fake_mod in ("obs", "pacs", "text"):
                self.assertNotIn(fake_mod, stdlib_labels)

            dose_dot = {x["label"]: x for x in by_id[3]}
            self.assertIn("mg", dose_dot)
            self.assertIn("tag", dose_dot)
            self.assertIn("double_mg", dose_dot)
            self.assertIn("get_tag", dose_dot)
            self.assertEqual(dose_dot["mg"]["kind"], 5)
            self.assertEqual(dose_dot["double_mg"]["kind"], 2)

            dose_prefix = {x["label"] for x in by_id[4]}
            self.assertIn("double_mg", dose_prefix)
            self.assertNotIn("tag", dose_prefix)

            self.assertTrue({"len", "push", "pop"}.issubset({x["label"] for x in by_id[5]}))
            self.assertTrue({"is_some", "unwrap_or"}.issubset({x["label"] for x in by_id[6]}))
            self.assertTrue({"reveal", "map", "clone"}.issubset({x["label"] for x in by_id[7]}))

            io_labels = {x["label"] for x in by_id[8]}
            self.assertTrue({"println", "eprintln", "read_line"}.issubset(io_labels))
            self.assertNotIn("print", io_labels)

            time_labels = {x["label"] for x in by_id[9]}
            self.assertTrue({"now", "sleep_until", "now_unix_ms", "monotonic_ms"}.issubset(time_labels))
            self.assertNotIn("now_ms", time_labels)
            self.assertNotIn("sleep_ms", time_labels)

            builtin_env_labels = {x["label"] for x in by_id[10]}
            self.assertTrue({"arg_count", "arg", "has", "get"}.issubset(builtin_env_labels))
            self.assertNotIn("arg_at", builtin_env_labels)
            self.assertNotIn("var_get", builtin_env_labels)

            general_labels = {x["label"] for x in by_id[11]}
            self.assertNotIn("Map", general_labels)
            self.assertIn("Phi", general_labels)

            imported_env_labels = {x["label"] for x in by_id[12]}
            self.assertGreater(len(imported_env_labels), 0)

    def test_lsp_utf16_diag_span_non_root_clearing_incremental_and_hierarchy(self) -> None:
        def u16_len(s: str) -> int:
            return len(s.encode("utf-16-le")) // 2

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            helper = root / "helper.sal"
            app = root / "app.sal"
            class_c = root / "class_c.sal"
            helper_uri = helper.as_uri()
            app_uri = app.as_uri()
            class_c_uri = class_c.as_uri()

            helper_broken = "module helper;\nexport fn val() -> i32 { let bad_var: i32 = true; 0 }\n"
            helper_fixed = "module helper;\nexport fn val() -> i32 { 42 }\n"
            helper.write_text(helper_broken, encoding="utf-8")

            bad_line = '    let lbl: str = "한글😀"; return missing_tok;'
            app_err = f"module app;\nimport helper;\nfn f() -> i32 {{\n{bad_line}\n}}\n"
            app_ok = "module app;\nimport helper;\nstruct Dose { mg: f64; }\nfn main() -> i32 { helper::val() }\n"
            class_c_bad = "#![safety_class(C)]\nmodule class_c;\nimport helper;\nfn main() -> i32 { helper::val() }\n"

            win_uri = "file:///c%3A/proj/app.sal"
            missing_mod_src = "/* 😀 */ fn f() -> i32 { 1 }\n"

            requests = [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "rootUri": root.as_uri(),
                        "capabilities": {"textDocument": {"documentSymbol": {"hierarchicalDocumentSymbolSupport": True}}},
                    },
                },
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_uri, "languageId": "salus", "version": 1, "text": app_err}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": win_uri, "languageId": "salus", "version": 1, "text": missing_mod_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "salus/missingModule", "params": {"uri": win_uri, "version": 1}},
                # Incremental change replacing missing_tok -> 1 on line 3
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {
                        "textDocument": {"uri": app_uri, "version": 2},
                        "contentChanges": [{
                            "range": {
                                "start": {"line": 3, "character": u16_len(bad_line.split("missing_tok")[0])},
                                "end": {"line": 3, "character": u16_len(bad_line.split("missing_tok")[0]) + len("missing_tok")},
                            },
                            "text": "1",
                        }],
                    },
                },
                # Fix helper, then switch app_uri to app_ok -> clears helper diagnostics to []
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": app_uri, "version": 3}, "contentChanges": [{"text": app_ok}]}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/documentSymbol", "params": {"textDocument": {"uri": app_uri}}},
                # Cross-module safety class E_PROFILE (Class C importing Class A helper)
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": class_c_uri, "languageId": "salus", "version": 1, "text": class_c_bad}}},
                {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            # Write fixed helper right before running? Wait: we want didChange v2 to see helper_broken, then test stale clear:
            # Instead let's send first session with helper_broken and second change via open helper doc!
            proc_cmds = [
                requests[0],
                requests[1],
                requests[2],
                requests[3],
                requests[4],  # app fixed, helper still broken -> foreign helper_uri gets diagnostic!
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_uri, "languageId": "salus", "version": 1, "text": helper_fixed}}},
                requests[5],  # app_ok with fixed helper_uri -> clears stale foreign diagnostic on helper_uri if still owned
                requests[6],
                requests[7],
                requests[8],
                requests[9],
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in proc_cmds), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            msgs = _read_messages(proc.stdout)
            by_id = {m["id"]: m["result"] for m in msgs if "id" in m}

            init_caps = by_id[1]["capabilities"]
            self.assertEqual(init_caps["positionEncoding"], "utf-16")
            self.assertEqual(init_caps["textDocumentSync"], 2)

            # salus/missingModule accounts for surrogate pair emoji in UTF-16
            self.assertEqual(by_id[2], {"line": 0, "character": u16_len("/* 😀 */ ")})

            # Hierarchical documentSymbol has Dose with child mg and no parent field
            syms = {s["name"]: s for s in by_id[3]}
            self.assertIn("Dose", syms)
            self.assertNotIn("parent", syms["Dose"])
            self.assertEqual([c["name"] for c in syms["Dose"]["children"]], ["mg"])

            diags = [m["params"] for m in msgs if m.get("method") == "textDocument/publishDiagnostics"]
            app_first = next(p["diagnostics"] for p in diags if p["uri"] == app_uri and p["diagnostics"])
            expected_start = u16_len(bad_line.split("missing_tok")[0])
            expected_end = expected_start + len("missing_tok")
            self.assertEqual(app_first[0]["range"]["start"], {"line": 3, "character": expected_start})
            self.assertEqual(app_first[0]["range"]["end"], {"line": 3, "character": expected_end})

            helper_pub = [p["diagnostics"] for p in diags if p["uri"] == helper_uri]
            self.assertTrue(any(len(d) > 0 for d in helper_pub), f"expected non-root diagnostic for {helper_uri}: {diags}")
            self.assertEqual(helper_pub[-1], [])

            class_c_diags = [p["diagnostics"] for p in diags if p["uri"] == class_c_uri]
            self.assertTrue(any(d and d[0]["code"] == "E_PROFILE" for d in class_c_diags))

    def test_lsp_formatting_honors_tab_size_and_insert_spaces(self) -> None:
        uri = "file:///tmp/salus_lsp_fmt_opts.sal"
        src = "module nav;\nstruct Dose {\nmg: f64[mg];\n}\n"
        requests = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
            {
                "jsonrpc": "2.0",
                "method": "textDocument/didOpen",
                "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": src}},
            },
            {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "textDocument/formatting",
                "params": {"textDocument": {"uri": uri}, "options": {"tabSize": 2, "insertSpaces": True}},
            },
            {
                "jsonrpc": "2.0",
                "id": 3,
                "method": "textDocument/formatting",
                "params": {"textDocument": {"uri": uri}, "options": {"tabSize": 8, "insertSpaces": False}},
            },
            {
                "jsonrpc": "2.0",
                "id": 4,
                "method": "textDocument/formatting",
                "params": {"textDocument": {"uri": uri}, "options": {"tabSize": 0, "insertSpaces": True}},
            },
            {"jsonrpc": "2.0", "id": 5, "method": "shutdown", "params": None},
            {"jsonrpc": "2.0", "method": "exit", "params": None},
        ]
        proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
        by_id = {m["id"]: m["result"] for m in _read_messages(proc.stdout) if "id" in m}
        self.assertIn("struct Dose {\n  mg: f64[mg];\n}", by_id[2][0]["newText"])
        self.assertIn("struct Dose {\n\tmg: f64[mg];\n}", by_id[3][0]["newText"])
        self.assertIn("struct Dose {\n    mg: f64[mg];\n}", by_id[4][0]["newText"])

    def test_lsp_imported_definitions_digest_and_utf16_columns(self) -> None:
        def u16_len(s: str) -> int:
            return len(s.encode("utf-16-le")) // 2

        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp).resolve() / "정의 # 100%"
            (directory / "ward").mkdir(parents=True, exist_ok=True)
            origin = directory / "source.sal"
            target = directory / "ward" / "rate.sal"
            library = (
                "module ward.rate; /* 😀 */ export fn get() -> Dose { Dose { value: 6 } }\r\n"
                "export struct Dose { /* 😀 */ export value: i32; }\r\n"
            )
            source = (
                "module client; import ward.rate as clinic;\n"
                "fn main() { let d: clinic::Dose = clinic::get(); io::println(d.value); }\n"
            )
            origin.write_text(source, encoding="utf-8")
            target.write_bytes(("\ufeff" + library).encode("utf-8"))
            origin_uri = origin.as_uri()
            target_uri = target.as_uri()
            line1 = source.splitlines()[1]
            rows = library.split("\r\n")

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": directory.as_uri(), "capabilities": {}}},
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": origin_uri, "languageId": "salus", "version": 1, "text": source}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 2,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("get()")[0])}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 3,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("Dose")[0])}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 4,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("value);")[0])}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": target_uri, "languageId": "salus", "version": 1, "text": "\ufeff" + library}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 5,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("get()")[0])}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {
                        "textDocument": {"uri": target_uri, "version": 2},
                        "contentChanges": [{
                            "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}},
                            "text": "/* unsaved shift */\n",
                        }],
                    },
                },
                {
                    "jsonrpc": "2.0",
                    "id": 6,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("get()")[0])}},
                },
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didChange",
                    "params": {
                        "textDocument": {"uri": target_uri, "version": 3},
                        "contentChanges": [{
                            "range": {"start": {"line": 0, "character": 0}, "end": {"line": 1, "character": 0}},
                            "text": "",
                        }],
                    },
                },
                {
                    "jsonrpc": "2.0",
                    "id": 7,
                    "method": "textDocument/definition",
                    "params": {"textDocument": {"uri": origin_uri}, "position": {"line": 1, "character": u16_len(line1.split("get()")[0])}},
                },
                {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m["result"] for m in _read_messages(proc.stdout) if "id" in m}

            self.assertEqual(by_id[2]["uri"], target_uri)
            self.assertEqual(by_id[2]["range"]["start"], {"line": 0, "character": u16_len(rows[0].split("get")[0])})
            self.assertEqual(by_id[3]["uri"], target_uri)
            self.assertEqual(by_id[3]["range"]["start"], {"line": 1, "character": u16_len(rows[1].split("Dose")[0])})
            self.assertEqual(by_id[4]["uri"], target_uri)
            self.assertEqual(by_id[4]["range"]["start"], {"line": 1, "character": u16_len(rows[1].split("value")[0])})
            self.assertEqual(by_id[5]["uri"], target_uri)
            self.assertEqual(by_id[5]["range"]["start"], {"line": 0, "character": 1 + u16_len(rows[0].split("get")[0])})
            self.assertIsNone(by_id[6])
            self.assertEqual(by_id[7]["uri"], target_uri)
            self.assertEqual(by_id[7]["range"]["start"], {"line": 0, "character": 1 + u16_len(rows[0].split("get")[0])})

    def test_lsp_inlay_hints_semantic_tokens_and_trace_id_completion(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            (root / "reqs.txt").write_text("# Safety specs\nREQ-DOSE-01 Weight-based dosing\nRC-LIMIT-02 Max bolus\n", encoding="utf-8")
            (root / "app.salproj").write_text('entry "app.sal";\nrequirements "reqs.txt";\n', encoding="utf-8")
            app = root / "app.sal"
            src = (
                "module clinic;\n"
                '#[req("REQ-")]\n'
                "fn main() {\n"
                "    let inferred_mass = 500[mg];\n"
                "    let explicit_int: i32 = 7;\n"
                "    var counter = explicit_int + 1;\n"
                '    let patient = Phi::new("P-001");\n'
                "    unsafe {\n"
                "        let raw = counter + explicit_int;\n"
                "    }\n"
                "}\n"
                '#[verifies("RC-")]\n'
                "#[test]\n"
                "fn check_limit() { assert(true); }\n"
            )
            app.write_text(src, encoding="utf-8")
            app_uri = app.as_uri()
            req_col = len('#[req("REQ-')
            ver_col = len('#[verifies("RC-')

            requests = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": root.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_uri, "languageId": "salus", "version": 1, "text": src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/inlayHint", "params": {"textDocument": {"uri": app_uri}}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/semanticTokens/full", "params": {"textDocument": {"uri": app_uri}}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/completion", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 1, "character": req_col}}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/completion", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 11, "character": ver_col}}},
                {"jsonrpc": "2.0", "id": 6, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp"], input=b"".join(_frame(m) for m in requests), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m["result"] for m in _read_messages(proc.stdout) if "id" in m}

            caps = by_id[1]["capabilities"]
            self.assertTrue(caps["inlayHintProvider"])
            self.assertEqual(caps["semanticTokensProvider"]["full"], True)
            self.assertIn('"', caps["completionProvider"]["triggerCharacters"])
            mod_names = caps["semanticTokensProvider"]["legend"]["tokenModifiers"]
            self.assertEqual(mod_names, ["declaration", "readonly", "mutable", "phi", "unit", "unsafe"])

            hints = by_id[2]
            labels = {h["position"]["line"]: h["label"] for h in hints}
            self.assertIn(3, labels)
            self.assertIn("f64[mg]", labels[3])
            self.assertNotIn(4, labels)  # explicit `: i32` suppresses inlay hint
            self.assertIn(5, labels)
            self.assertEqual(labels[5], ": i32")
            self.assertIn(6, labels)
            self.assertIn("Phi", labels[6])

            data = by_id[3]["data"]
            self.assertTrue(len(data) >= 5 and len(data) % 5 == 0)
            decoded = []
            cur_line, cur_start = 0, 0
            for idx in range(0, len(data), 5):
                dl, ds, ln, tt, mods = data[idx:idx + 5]
                cur_line += dl
                cur_start = (cur_start + ds) if dl == 0 else ds
                decoded.append((cur_line, cur_start, ln, tt, mods))
            # Line 3 has inferred_mass (unit bit 1<<4), line 5 has counter (mutable bit 1<<2),
            # line 6 has patient (phi bit 1<<3), line 8 is inside unsafe (unsafe bit 1<<5).
            self.assertTrue(any(ln == 3 and (m & (1 << 4)) for ln, _, _, _, m in decoded))
            self.assertTrue(any(ln == 5 and (m & (1 << 2)) for ln, _, _, _, m in decoded))
            self.assertTrue(any(ln == 6 and (m & (1 << 3)) for ln, _, _, _, m in decoded))
            self.assertTrue(any(ln == 8 and (m & (1 << 5)) for ln, _, _, _, m in decoded))

            req_labels = [item["label"] for item in by_id[4]]
            self.assertIn("REQ-DOSE-01", req_labels)
            self.assertNotIn("RC-LIMIT-02", req_labels)
            rc_labels = [item["label"] for item in by_id[5]]
            self.assertIn("RC-LIMIT-02", rc_labels)

    def test_lsp_stdio_flag_method_not_found_completions_and_array_modifier(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            app = root / "lsp_stage5.sal"
            src = "\n".join([
                "module lsp_stage5;",
                "async fn check_scope_and_builtins() {",
                "    let arr = [1, 2, 3, 4];",
                "    let dose = 5.0[mg];",
                "    let p = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);",
                "    task::scope(async |s| {",
                "        s.",
                "    }).await;",
                "    json::",
                "    p.",
                "}",
            ]) + "\n"
            app.write_text(src, encoding="utf-8")
            uri = app.as_uri()

            # Fix syntax to parse surrounding statements cleanly per request variant.
            base_src = src.replace("        s.\n", "        s.join_next().await;\n").replace("    json::\n", "").replace("    p.\n", "")
            scope_src = src.replace("    task::scope(async |s| {\n", "    task::scope(async |s| {\n        /* outer /* } */ */\n").replace("    json::\n", "").replace("    p.\n", "")
            json_src = src.replace("        s.\n", "").replace("    p.\n", "")
            point_src = src.replace("        s.\n", "").replace("    json::\n", "")

            reqs = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": root.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": scope_src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 7, "character": 10}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": json_src}]}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 7, "character": 10}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 3}, "contentChanges": [{"text": point_src}]}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 7, "character": 6}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 4}, "contentChanges": [{"text": base_src}]}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/semanticTokens/full", "params": {"textDocument": {"uri": uri}}},
                {"jsonrpc": "2.0", "id": 6, "method": "salus/nonexistentMethod", "params": {}},
                {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=b"".join(_frame(m) for m in reqs), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id_msg = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}

            scope_items = {x["label"]: x for x in by_id_msg[2]["result"]}
            scope_labels = set(scope_items.keys())
            self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(scope_labels))
            self.assertIn("job: i32", scope_items["spawn_parallel"].get("detail", ""))
            self.assertIn("-> i32", scope_items["join_next"].get("detail", ""))
            self.assertNotIn("spawn_job", scope_labels)
            self.assertNotIn("next_job", scope_labels)

            json_labels = {x["label"] for x in by_id_msg[3]["result"]}
            self.assertTrue({"valid", "get_str", "get_i64"}.issubset(json_labels))
            self.assertNotIn("parse", json_labels)

            point_items = {x["label"]: x for x in by_id_msg[4]["result"]}
            self.assertIn("distance", point_items)
            self.assertIn("f64[mm]", point_items["distance"].get("detail", ""))

            data = by_id_msg[5]["result"]["data"]
            decoded = []
            cur_line, cur_start = 0, 0
            for idx in range(0, len(data), 5):
                dl, ds, ln, tt, mods = data[idx:idx + 5]
                cur_line += dl
                cur_start = (cur_start + ds) if dl == 0 else ds
                decoded.append((cur_line, cur_start, ln, tt, mods))
            # Line 2 has `arr: [i32; 4]` (must NOT get unit bit 1<<4); line 3 has `dose: f64[mg]` (MUST get unit bit 1<<4).
            self.assertFalse(any(ln == 2 and (m & (1 << 4)) for ln, _, _, _, m in decoded), decoded)
            self.assertTrue(any(ln == 3 and (m & (1 << 4)) for ln, _, _, _, m in decoded), decoded)

            self.assertIn("error", by_id_msg[6])
            self.assertEqual(by_id_msg[6]["error"]["code"], -32601)

            bad_cli = subprocess.run([str(SALUS), "lsp", "--bogus"], capture_output=True, text=True, timeout=10)
            self.assertEqual(bad_cli.returncode, 2)

    def test_completion_shadowing_for_if_let_and_closure(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            app_path = Path(tmpdir) / "shadow_scope.sal"
            uri = app_path.as_uri()
            def _after(src_text: str, line_idx: int, needle: str = "s.") -> int:
                return src_text.splitlines()[line_idx].index(needle) + len(needle)

            raw_cases = [
                ("for", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        for s in [1, 2] {",
                    "            s.",
                    "        }",
                    "    }).await;",
                    "}",
                ]), 4),
                ("if let", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        if let Some(s) = Some(1) {",
                    "            s.",
                    "        }",
                    "    }).await;",
                    "}",
                ]), 4),
                ("closure", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| {",
                    "            s.",
                    "        };",
                    "    }).await;",
                    "}",
                ]), 4),
                ("positive", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        for s in [1, 2] { let _a = 1; }",
                    "        let _g = |x: i32| { let s = 1; };",
                    "        s.",
                    "    }).await;",
                    "}",
                ]), 5),
                ("self_init", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let s = s.",
                    "    }).await;",
                    "}",
                ]), 3),
                ("async_move", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _a = async move { let s = 1; s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("self_init_array", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let s: [i32; 2] = s.",
                    "    }).await;",
                    "}",
                ]), 3),
                ("async_move_comment", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _a = async move /* { } */ { let s = 1; s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_comment_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match /* { */ 1 { _ => 0, s => s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_comment_outer", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match /* { */ 1 { s => 0, _ => s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_nested_scrutinee_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match (match 1 { _ => 2 }) { s => s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_nested_scrutinee_outer", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match (match 1 { _ => 2 }) { _ => s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_binary_arm_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match 1 { s => s. + 1 };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("match_binary_guard_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _m = match 1 { s if s. + 1 == 2 => 0, _ => 1 };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("closure_if_branch_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| if true { 0 } else { s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("closure_if_branch_after_semi_outer", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| if true { 0 } else { 1 };",
                    "        s.",
                    "    }).await;",
                    "}",
                ]), 4),
                ("closure_explicit_ret_block_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| -> i32 { s. };",
                    "    }).await;",
                    "}",
                ]), 3),
                ("closure_explicit_ret_block_after_outer", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| -> i32 { 1 };",
                    "        s.",
                    "    }).await;",
                    "}",
                ]), 4),
                ("closure_generic_ret_block_shadow", "\n".join([
                    "module shadow_scope;",
                    "async fn main() {",
                    "    task::scope(async |s| {",
                    "        let _f = |s: i32| -> Result<i32, str> { s. };",
                    "    }).await;",
                    "}",
                ]), 3),
            ]
            cases = [(k, s, lno, _after(s, lno)) for (k, s, lno) in raw_cases]
            self.assertEqual(cases[7][3], 53)
            reqs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}}]
            for idx, (_kind, src, line_no, col_no) in enumerate(cases):
                if idx == 0:
                    reqs.append({"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": src}}})
                else:
                    reqs.append({"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": idx + 1}, "contentChanges": [{"text": src}]}})
                reqs.append({"jsonrpc": "2.0", "id": idx + 2, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": line_no, "character": col_no}}})
            reqs.extend([
                {"jsonrpc": "2.0", "id": 21, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=b"".join(_frame(m) for m in reqs), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id_msg = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}
            for req_id, kind in (
                (2, "for"), (3, "if let"), (4, "closure"), (7, "async move"),
                (9, "async move comment"), (10, "match comment shadow"),
                (12, "match nested scrutinee shadow"), (14, "match binary arm shadow"),
                (15, "match binary guard shadow"),
                (16, "closure if branch shadow"), (18, "closure explicit ret shadow"),
                (20, "closure generic ret shadow"),
            ):
                labels = {x["label"] for x in by_id_msg[req_id]["result"]}
                self.assertNotIn("spawn", labels, f"{kind} shadow leaked TaskScope completions: {labels}")
                self.assertNotIn("join_next", labels, f"{kind} shadow leaked TaskScope completions: {labels}")
            for req_id in (5, 6, 8, 11, 13, 17, 19):
                ok_labels = {x["label"] for x in by_id_msg[req_id]["result"]}
                self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(ok_labels), ok_labels)

    def test_cached_shadow_and_task_priority_qualifier(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            app_path = Path(tmpdir) / "qual_shadow.sal"
            uri = app_path.as_uri()

            def _after(src_text: str, line_idx: int, needle: str) -> int:
                return src_text.splitlines()[line_idx].index(needle) + len(needle)

            good_src = "\n".join([
                "module qual_shadow;",
                "async fn worker() {}",
                "async fn run_scope() {",
                "    task::scope(async |s| {",
                "        s.spawn(worker());",
                "    }).await;",
                "}",
                "fn main() {}",
            ])
            shadow_edit_src = "\n".join([
                "module qual_shadow;",
                "async fn worker() {}",
                "async fn run_scope() {",
                "    task::scope(async |s| {",
                "        let s = unknown_broken_expr;",
                "        s.",
                "    }).await;",
                "}",
                "fn main() {}",
            ])
            prio_src = "\n".join([
                "module qual_shadow;",
                "enum Priority { Urgent, Routine }",
                "struct Job { prio: i32 }",
                "fn main() {",
                "    let _a = task::Priority::",
                "    let _b = Priority::",
                "    let _c = JobPriority::",
                "    let _d = Job { prio:Priority::",
                "    let _e = Job { prio:task::Priority::",
                "}",
            ])
            bare_prio_src = "\n".join([
                "module qual_shadow;",
                "fn main() {",
                "    let _b = Priority::",
                "    let _c = JobPriority::",
                "}",
            ])
            broken_shadow_src = "\n".join([
                "module qual_shadow;",
                "async fn worker() {}",
                "async fn run_scope() {",
                "    task::scope(async |s| {",
                "        let s = 1;",
                "        s.",
                "    }).await;",
                "}",
                "fn broken( {",
            ])

            reqs = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": good_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": shadow_edit_src}]}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 5, "character": _after(shadow_edit_src, 5, "s.")}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 3}, "contentChanges": [{"text": prio_src}]}},
                {"jsonrpc": "2.0", "id": 3, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 4, "character": _after(prio_src, 4, "task::Priority::")}}},
                {"jsonrpc": "2.0", "id": 4, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 5, "character": _after(prio_src, 5, "Priority::")}}},
                {"jsonrpc": "2.0", "id": 5, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 6, "character": _after(prio_src, 6, "JobPriority::")}}},
                {"jsonrpc": "2.0", "id": 9, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 7, "character": _after(prio_src, 7, "prio:Priority::")}}},
                {"jsonrpc": "2.0", "id": 10, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 8, "character": _after(prio_src, 8, "prio:task::Priority::")}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 4}, "contentChanges": [{"text": bare_prio_src}]}},
                {"jsonrpc": "2.0", "id": 6, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 2, "character": _after(bare_prio_src, 2, "Priority::")}}},
                {"jsonrpc": "2.0", "id": 7, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": _after(bare_prio_src, 3, "JobPriority::")}}},
                {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 5}, "contentChanges": [{"text": broken_shadow_src}]}},
                {"jsonrpc": "2.0", "id": 11, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 5, "character": _after(broken_shadow_src, 5, "s.")}}},
                {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=b"".join(_frame(m) for m in reqs), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            msgs = _read_messages(proc.stdout)
            diag_notifs = [m["params"]["diagnostics"] for m in msgs if m.get("method") == "textDocument/publishDiagnostics"]
            self.assertGreaterEqual(len(diag_notifs), 1)
            self.assertEqual(diag_notifs[0], [], f"good_src didOpen must populate cache with 0 diagnostics: {diag_notifs[0]}")
            by_id_msg = {m["id"]: m for m in msgs if "id" in m}

            for shadow_id in (2, 11):
                shadow_labels = {x["label"] for x in by_id_msg[shadow_id]["result"]}
                self.assertNotIn("spawn", shadow_labels, f"id={shadow_id} cached AST leaked TaskScope over shadow: {shadow_labels}")
                self.assertNotIn("join_next", shadow_labels, f"id={shadow_id} cached AST leaked TaskScope over shadow: {shadow_labels}")

            for req_id in (3, 10):
                task_prio_labels = {x["label"] for x in by_id_msg[req_id]["result"]}
                self.assertTrue({"Low", "Normal", "High"}.issubset(task_prio_labels), task_prio_labels)
                self.assertNotIn("Urgent", task_prio_labels, task_prio_labels)

            for req_id in (4, 9):
                local_prio_labels = {x["label"] for x in by_id_msg[req_id]["result"]}
                self.assertEqual(local_prio_labels & {"Urgent", "Routine"}, {"Urgent", "Routine"}, local_prio_labels)
                self.assertTrue(local_prio_labels.isdisjoint({"Low", "Normal", "High"}), local_prio_labels)

            for req_id in (5, 6, 7):
                unsupported = {x["label"] for x in by_id_msg[req_id]["result"]}
                self.assertTrue(unsupported.isdisjoint({"Low", "Normal", "High"}), f"id={req_id} leaked built-in Priority variants: {unsupported}")

    def test_large_file_task_scope_completion_linear_latency(self) -> None:
        import time

        def run_case(active_src: str, active_pos: tuple[int, int], shadow_src: str, shadow_pos: tuple[int, int]) -> float:
            with tempfile.TemporaryDirectory() as tmpdir:
                app_path = Path(tmpdir) / "large_scope.sal"
                uri = app_path.as_uri()
                reqs = [
                    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}},
                    {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": active_src}}},
                    {"jsonrpc": "2.0", "id": 2, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": active_pos[0], "character": active_pos[1]}}},
                    {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": shadow_src}]}},
                    {"jsonrpc": "2.0", "id": 3, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": shadow_pos[0], "character": shadow_pos[1]}}},
                    {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None},
                    {"jsonrpc": "2.0", "method": "exit", "params": None},
                ]
                t0 = time.monotonic()
                proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=b"".join(_frame(m) for m in reqs), capture_output=True, timeout=15)
                elapsed = time.monotonic() - t0
                self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
                by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}
                active_labels = {x["label"] for x in by_id[2]["result"]}
                shadow_labels = {x["label"] for x in by_id[3]["result"]}
                self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(active_labels), active_labels)
                self.assertNotIn("spawn", shadow_labels, shadow_labels)
                self.assertNotIn("join_next", shadow_labels, shadow_labels)
                return elapsed

        # 1. Expression-bodied closures across two sizes (N=400 vs N=1600)
        clos_times = {}
        for n in (400, 1600):
            filler = [f"        let f_{k} = |x: i32| x;" for k in range(n)]
            active_lines = [
                "module large_scope;",
                "async fn worker() {}",
                "async fn run_large() {",
                "    task::scope(async |s| {",
            ] + filler + [
                "        s.",
                "    }).await;",
                "}",
                "fn main() {}",
            ]
            shadow_lines = [
                "module large_scope;",
                "async fn worker() {}",
                "async fn run_large() {",
                "    task::scope(async |s| {",
            ] + filler + [
                "        let s: i32 = 1;",
                "        s.",
                "    }).await;",
                "}",
                "fn main() {}",
            ]
            clos_times[n] = run_case(
                "\n".join(active_lines), (4 + n, len("        s.")),
                "\n".join(shadow_lines), (5 + n, len("        s.")),
            )
        self.assertLess(clos_times[1600], 5.0, f"closure task-scope completion too slow: {clos_times}")
        self.assertLessEqual(clos_times[1600], max(clos_times[400] * 8.0, 0.5), f"superlinear closure scaling: {clos_times}")

        # 2. Single-line non-ASCII + expression-bodied closures across two sizes (N=400 vs N=1600)
        single_times = {}
        for n in (400, 1600):
            clos = " ".join(f"let f_{k} = |x: i32| x;" for k in range(n))
            prefix = "/* 한글주석 */ module single_scope; async fn worker() {} async fn run_large() { task::scope(async |s| { " + clos + " "
            active_line = prefix + "s. }).await; } fn main() {}"
            shadow_line = prefix + "let s: i32 = 1; s. }).await; } fn main() {}"
            single_times[n] = run_case(
                active_line, (0, len(prefix + "s.")),
                shadow_line, (0, len(prefix + "let s: i32 = 1; s.")),
            )
        self.assertLess(single_times[1600], 5.0, f"single-line task-scope completion too slow: {single_times}")
        self.assertLessEqual(single_times[1600], max(single_times[400] * 8.0, 0.5), f"superlinear single-line scaling: {single_times}")

        # 3. Format-interpolation closures containing quoted block-comment tokens (N=400 vs N=1600)
        interp_times = {}
        for n in (400, 1600):
            filler = [f'        let f_{k} = |x: i32| f"{{text::byte_len("/*")}}";' for k in range(n)]
            active_lines = [
                "module interp_scope;",
                "async fn worker() {}",
                "async fn run_large() {",
                "    task::scope(async |s| {",
            ] + filler + [
                "        s.",
                "    }).await;",
                "}",
                "fn main() {}",
            ]
            shadow_lines = [
                "module interp_scope;",
                "async fn worker() {}",
                "async fn run_large() {",
                "    task::scope(async |s| {",
            ] + filler + [
                "        let s: i32 = 1;",
                "        s.",
                "    }).await;",
                "}",
                "fn main() {}",
            ]
            interp_times[n] = run_case(
                "\n".join(active_lines), (4 + n, len("        s.")),
                "\n".join(shadow_lines), (5 + n, len("        s.")),
            )
        self.assertLess(interp_times[1600], 5.0, f"interp closure completion too slow: {interp_times}")
        self.assertLessEqual(interp_times[1600], max(interp_times[400] * 8.0, 0.5), f"superlinear interp closure scaling: {interp_times}")

        # 4. Valid-AST nested + sibling brace blocks within parser kMaxNesting=200 (N=400 vs N=1600)
        nested_times = {}
        for n in (400, 1600):
            depth = 80
            opens = "{ " * depth
            closes = " }" * depth
            siblings = " ".join("{ let v = 1; }" for _ in range(n))
            active_src = (
                "module nested_scope;\n"
                "async fn worker() {}\n"
                "async fn run_nested() {\n"
                "    task::scope(async |s| {\n"
                f"        {siblings}\n"
                f"        {opens}\n"
                "        s.\n"
                f"        {closes}\n"
                "    }).await;\n"
                "}\n"
                "fn main() {}\n"
            )
            shadow_src = (
                "module nested_scope;\n"
                "async fn worker() {}\n"
                "async fn run_nested() {\n"
                "    task::scope(async |s| {\n"
                f"        {siblings}\n"
                "        let s: i32 = 1;\n"
                f"        {opens}\n"
                "        s.\n"
                f"        {closes}\n"
                "    }).await;\n"
                "}\n"
                "fn main() {}\n"
            )
            clean_src = active_src.replace("        s.\n", "        s.spawn(worker());\n")
            if n == 400:
                with tempfile.TemporaryDirectory() as td_chk:
                    p_chk = Path(td_chk) / "clean_nested.sal"
                    p_chk.write_text(clean_src, encoding="utf-8")
                    chk_res = subprocess.run([str(SALUS), "check", str(p_chk)], capture_output=True, text=True, timeout=15)
                    self.assertEqual(chk_res.returncode, 0, f"clean nested fixture failed check:\n{chk_res.stderr}")
            nested_times[n] = run_case(
                active_src, (6, len("        s.")),
                shadow_src, (7, len("        s.")),
            )
        self.assertLess(nested_times[1600], 5.0, f"nested brace task-scope completion too slow: {nested_times}")
        self.assertLessEqual(nested_times[1600], max(nested_times[400] * 8.0, 0.5), f"superlinear nested brace scaling: {nested_times}")

    def test_didchange_rename_scope_binder_and_deep_fstring_lexer(self) -> None:
        if not SALUS.exists():
            self.skipTest("salus binary not built")
        doc_v1 = (
            "module rename_scope;\n"
            "async fn worker() {}\n"
            "async fn run_edit() {\n"
            "    task::scope(async |s| {\n"
            "        s.spawn(worker());\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        doc_v2 = (
            "module rename_scope;\n"
            "async fn worker() {}\n"
            "async fn run_edit() {\n"
            "    task::scope(async |t| {\n"
            "        s.\n"
            "        t.\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        # Moving s. to a top-level const on line 4 (matching s.spawn(worker()) in doc_v1) BEFORE the first function
        # after a clean parse must fail closed via ConfirmedAbsent rather than reusing staleTaskScope.
        doc_top_v2 = (
            "module rename_scope;\n"
            "// pad 1\n"
            "// pad 2\n"
            "// pad 3\n"
            "const BAD: i32 = s.\n"
            "async fn worker() {}\n"
            "async fn run_edit() {\n"
            "    task::scope(async |s| {\n"
            "        s.spawn(worker());\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        # Local function shadowing inside task::scope:
        # 1) param shadowing, 2) separate fn lexical boundary, 3) fn name shadowing, 4) inner scope wins.
        doc_local_fn_param = (
            "module local_fn_param;\n"
            "async fn worker() {}\n"
            "async fn run_fn() {\n"
            "    task::scope(async |s| {\n"
            "        fn inner(s: i32) {\n"
            "            s.\n"
            "        }\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        doc_local_fn_boundary = (
            "module local_fn_boundary;\n"
            "async fn worker() {}\n"
            "async fn run_fn() {\n"
            "    task::scope(async |s| {\n"
            "        fn inner() {\n"
            "            s.\n"
            "        }\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        doc_local_fn_name = (
            "module local_fn_name;\n"
            "async fn worker() {}\n"
            "async fn run_fn() {\n"
            "    task::scope(async |s| {\n"
            "        fn s() {}\n"
            "        s.\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        doc_local_fn_inner_scope = (
            "module local_fn_inner;\n"
            "async fn worker() {}\n"
            "async fn run_fn() {\n"
            "    task::scope(async |s| {\n"
            "        async fn inner() {\n"
            "            task::scope(async |s| {\n"
            "                s.\n"
            "            }).await;\n"
            "        }\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        # 66-deep nested f-string where interp holds '{ { "ok" } }' before a trailing shadowed binder.
        deep_f_open = 'f"{' * 66
        deep_f_close = '}"' * 66
        doc_deep = (
            "module deep_fstr_scope;\n"
            "async fn worker() {}\n"
            "async fn run_deep() {\n"
            "    task::scope(async |s| {\n"
            f'        let x = {deep_f_open} "k" {deep_f_close};\n'
            "        let s: i32 = 1;\n"
            "        s.\n"
            "    }).await;\n"
            "}\n"
            "fn main() {}\n"
        )
        # 33 and 65 nested f-strings containing quoted "/*" inside a finished shadowing block before valid s.
        def build_comment_token_fstr_doc(depth: int) -> str:
            f_open = 'f"{' * depth
            f_close = '}"' * depth
            return (
                f"module fstr_comment_{depth};\n"
                "async fn worker() {}\n"
                "async fn run_deep() {\n"
                "    task::scope(async |s| {\n"
                "        {\n"
                "            let s: i32 = 1;\n"
                f'            let x = {f_open} "/*" {f_close};\n'
                "        }\n"
                "        s.\n"
                "    }).await;\n"
                "}\n"
                "fn main() {}\n"
            )
        uri = "file:///tmp/rename_scope_r25.sal"
        top_uri = "file:///tmp/rename_top_r26.sal"
        deep_uri = "file:///tmp/deep_fstr_r25.sal"
        f33_uri = "file:///tmp/deep_fstr_33_r26.sal"
        f65_uri = "file:///tmp/deep_fstr_65_r26.sal"
        lfn1_uri = "file:///tmp/local_fn_param_r27.sal"
        lfn2_uri = "file:///tmp/local_fn_boundary_r27.sal"
        lfn3_uri = "file:///tmp/local_fn_name_r27.sal"
        lfn4_uri = "file:///tmp/local_fn_inner_r27.sal"
        msgs = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"processId": None, "rootUri": None, "capabilities": {}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": doc_v1}}},
            {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": 2}, "contentChanges": [{"text": doc_v2}]}},
            {"jsonrpc": "2.0", "id": 2, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 4, "character": len("        s.")}}},
            {"jsonrpc": "2.0", "id": 3, "method": "textDocument/completion", "params": {"textDocument": {"uri": uri}, "position": {"line": 5, "character": len("        t.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": deep_uri, "languageId": "salus", "version": 1, "text": doc_deep}}},
            {"jsonrpc": "2.0", "id": 4, "method": "textDocument/completion", "params": {"textDocument": {"uri": deep_uri}, "position": {"line": 6, "character": len("        s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": f33_uri, "languageId": "salus", "version": 1, "text": build_comment_token_fstr_doc(33)}}},
            {"jsonrpc": "2.0", "id": 6, "method": "textDocument/completion", "params": {"textDocument": {"uri": f33_uri}, "position": {"line": 8, "character": len("        s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": f65_uri, "languageId": "salus", "version": 1, "text": build_comment_token_fstr_doc(65)}}},
            {"jsonrpc": "2.0", "id": 7, "method": "textDocument/completion", "params": {"textDocument": {"uri": f65_uri}, "position": {"line": 8, "character": len("        s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": top_uri, "languageId": "salus", "version": 1, "text": doc_v1}}},
            {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": top_uri, "version": 2}, "contentChanges": [{"text": doc_top_v2}]}},
            {"jsonrpc": "2.0", "id": 8, "method": "textDocument/completion", "params": {"textDocument": {"uri": top_uri}, "position": {"line": 4, "character": len("const BAD: i32 = s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": lfn1_uri, "languageId": "salus", "version": 1, "text": doc_local_fn_param}}},
            {"jsonrpc": "2.0", "id": 9, "method": "textDocument/completion", "params": {"textDocument": {"uri": lfn1_uri}, "position": {"line": 5, "character": len("            s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": lfn2_uri, "languageId": "salus", "version": 1, "text": doc_local_fn_boundary}}},
            {"jsonrpc": "2.0", "id": 10, "method": "textDocument/completion", "params": {"textDocument": {"uri": lfn2_uri}, "position": {"line": 5, "character": len("            s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": lfn3_uri, "languageId": "salus", "version": 1, "text": doc_local_fn_name}}},
            {"jsonrpc": "2.0", "id": 11, "method": "textDocument/completion", "params": {"textDocument": {"uri": lfn3_uri}, "position": {"line": 5, "character": len("        s.")}}},
            {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": lfn4_uri, "languageId": "salus", "version": 1, "text": doc_local_fn_inner_scope}}},
            {"jsonrpc": "2.0", "id": 12, "method": "textDocument/completion", "params": {"textDocument": {"uri": lfn4_uri}, "position": {"line": 6, "character": len("                s.")}}},
            {"jsonrpc": "2.0", "id": 5, "method": "shutdown", "params": None},
            {"jsonrpc": "2.0", "method": "exit"},
        ]
        proc = subprocess.run(
            [str(SALUS), "lsp", "--stdio"],
            input=b"".join(_frame(m) for m in msgs),
            capture_output=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
        by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}
        stale_labels = {x["label"] for x in by_id[2]["result"]}
        new_labels = {x["label"] for x in by_id[3]["result"]}
        deep_labels = {x["label"] for x in by_id[4]["result"]}
        f33_labels = {x["label"] for x in by_id[6]["result"]}
        f65_labels = {x["label"] for x in by_id[7]["result"]}
        top_labels = {x["label"] for x in by_id[8]["result"]}
        lfn1_labels = {x["label"] for x in by_id[9]["result"]}
        lfn2_labels = {x["label"] for x in by_id[10]["result"]}
        lfn3_labels = {x["label"] for x in by_id[11]["result"]}
        lfn4_labels = {x["label"] for x in by_id[12]["result"]}
        self.assertNotIn("spawn", stale_labels, stale_labels)
        self.assertNotIn("spawn_parallel", stale_labels, stale_labels)
        self.assertNotIn("join_next", stale_labels, stale_labels)
        self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(new_labels), new_labels)
        self.assertNotIn("spawn", deep_labels, deep_labels)
        self.assertNotIn("join_next", deep_labels, deep_labels)
        self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(f33_labels), f33_labels)
        self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(f65_labels), f65_labels)
        self.assertNotIn("spawn", top_labels, top_labels)
        self.assertNotIn("spawn_parallel", top_labels, top_labels)
        self.assertNotIn("join_next", top_labels, top_labels)
        for lbls in (lfn1_labels, lfn2_labels, lfn3_labels):
            self.assertNotIn("spawn", lbls, lbls)
            self.assertNotIn("spawn_parallel", lbls, lbls)
            self.assertNotIn("join_next", lbls, lbls)
        self.assertTrue({"spawn", "spawn_parallel", "join_next"}.issubset(lfn4_labels), lfn4_labels)

    def test_lsp_semantic_tokens_unit_modifier_precision(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            (root / "unit_defs.sal").write_text(
                "module unit_defs;\n"
                "export const MAX_DOSE: f64[mg] = 10.0[mg];\n"
                "export struct Reading { export val: f64[mm[Hg]]; }\n",
                encoding="utf-8",
            )
            app = root / "unit_mod.sal"
            lines = [
                "module unit_mod;",
                "import unit_defs;",
                "fn ret_unit() -> f64[mg] { 1.0[mg] }",
                "fn take_only(x: f64[mg]) -> i32 { 1 }",
                "fn check_tokens() {",
                "    let m: f64[mg] = 5.0[mg];",
                "    let v: f32[mL] = 2.0[mL];",
                "    let dt: i32[ms] = 10[ms];",
                "    let ns: i64[ns] = 20[ns];",
                "    let bp: f64[mm[Hg]] = 120.0[mm[Hg]];",
                "    let imp_const = unit_defs::MAX_DOSE;",
                "    let rec = unit_defs::Reading { val: 120.0[mm[Hg]] };",
                "    let rv = rec.val;",
                "    let nums: [i32; 2] = [1, 2];",
                "    let idx_val: i32 = nums[0];",
                "    let arr_vec = Vec::<[i32; 4]>::new();",
                "    let _n: i32 = arr_vec.len() + take_only(ret_unit()) + idx_val;",
                "}",
            ]
            src = "\n".join(lines) + "\n"
            app.write_text(src, encoding="utf-8")
            uri = app.as_uri()
            reqs = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": root.as_uri(), "capabilities": {}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": src}}},
                {"jsonrpc": "2.0", "id": 2, "method": "textDocument/semanticTokens/full", "params": {"textDocument": {"uri": uri}}},
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit"},
            ]
            proc = subprocess.run([str(SALUS), "lsp", "--stdio"], input=b"".join(_frame(m) for m in reqs), capture_output=True, timeout=15)
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m for m in _read_messages(proc.stdout) if "id" in m}
            data = by_id[2]["result"]["data"]
            decoded = []
            cur_line, cur_start = 0, 0
            for idx in range(0, len(data), 5):
                dl, ds, ln, tt, mods = data[idx:idx + 5]
                cur_line += dl
                cur_start = (cur_start + ds) if dl == 0 else ds
                decoded.append((cur_line, cur_start, ln, tt, mods))

            def has_unit(line_idx: int, token_text: str, tok_type: int | None = None) -> bool:
                col = lines[line_idx].index(token_text)
                return any(
                    ln == line_idx and st == col and ln_len == len(token_text)
                    and (tok_type is None or tt == tok_type) and (mods & (1 << 4))
                    for ln, st, ln_len, tt, mods in decoded
                )

            def has_any_unit_on_line(line_idx: int) -> bool:
                return any(ln == line_idx and (mods & (1 << 4)) for ln, _, _, _, mods in decoded)

            self.assertTrue(has_unit(2, "ret_unit"), decoded)
            self.assertFalse(has_unit(3, "take_only"), decoded)
            self.assertTrue(has_unit(3, "x"), decoded)
            self.assertTrue(has_unit(5, "m"), decoded)
            self.assertTrue(has_unit(6, "v"), decoded)
            self.assertTrue(has_unit(7, "dt"), decoded)
            self.assertTrue(has_unit(8, "ns"), decoded)
            self.assertTrue(has_unit(9, "bp"), decoded)
            self.assertTrue(has_unit(10, "MAX_DOSE", tok_type=5), decoded)
            self.assertTrue(has_unit(11, "val", tok_type=4), decoded)
            self.assertTrue(has_unit(12, "val", tok_type=4), decoded)
            self.assertFalse(has_any_unit_on_line(13), decoded)
            self.assertFalse(has_any_unit_on_line(14), decoded)
            self.assertFalse(has_any_unit_on_line(15), decoded)
            self.assertFalse(has_unit(16, "take_only"), decoded)
            self.assertTrue(has_unit(16, "ret_unit"), decoded)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
