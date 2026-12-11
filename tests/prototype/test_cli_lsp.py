"""Tests for Unit E3 (#219): built-in stdio JSON-RPC 2.0 `salus lsp` server."""
from __future__ import annotations

import json
import subprocess
import sys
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
        self.assertTrue(caps["documentSymbolProvider"])
        self.assertTrue(caps["documentFormattingProvider"])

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


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
