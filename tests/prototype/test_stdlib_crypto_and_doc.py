"""Tests for Unit N5 (#229): salus.crypto stdlib (monocypher BLAKE2b/HMAC/ct_eq) and salus doc generator."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class StdlibCryptoAndDocTests(unittest.TestCase):
    def test_salus_crypto_native(self) -> None:
        src = """\
module crypto_test;

import salus.crypto;

fn main() -> i32 {
    let empty_hash: str = crypto::blake2b_hex("");
    if empty_hash != "0e5751c026e543b2e8ab2eb06099daa1d1e5df47778f7787faab45cdf12fe3a8" { return 1; }

    let abc_hash: str = crypto::blake2b_hex("abc");
    if abc_hash != "bddd813c634239723171ef3fee98579b94964e3bb1cb3e427262c8c068d52319" { return 2; }

    let mac1: str = crypto::hmac_blake2b_hex("secret-key", "MSH|^~\\\\&|SALUS");
    let mac2: str = crypto::hmac_blake2b_hex("secret-key", "MSH|^~\\\\&|SALUS");
    let mac3: str = crypto::hmac_blake2b_hex("other-key", "MSH|^~\\\\&|SALUS");
    if text::byte_len(mac1) != 64 { return 3; }
    if !crypto::constant_time_eq(mac1, mac2) { return 4; }
    if crypto::constant_time_eq(mac1, mac3) { return 5; }
    if crypto::constant_time_eq("abc", "abcd") { return 6; }

    io::println("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "crypto_test.sal"
            exe = tmp_path / "crypto_test"
            prog.write_text(src, encoding="utf-8")

            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed:\n{nat.stderr}")
            self.assertEqual(nat.stdout.strip(), "ok")

    def test_salus_doc_json_and_markdown(self) -> None:
        crypto_sal = ROOT / "stdlib/salus/crypto.sal"
        doc_json = subprocess.run([str(SALUS), "doc", "--json", str(crypto_sal)], capture_output=True, text=True)
        self.assertEqual(doc_json.returncode, 0, f"doc --json failed:\n{doc_json.stderr}")
        data = json.loads(doc_json.stdout)
        self.assertEqual(len(data["modules"]), 1)
        mod = data["modules"][0]
        self.assertEqual(mod["module"], "salus.crypto")
        names = [it["name"] for it in mod["items"]]
        self.assertEqual(names, ["blake2b_hex", "hmac_blake2b_hex", "constant_time_eq"])
        self.assertIn("256-bit", mod["items"][0]["doc"])

        doc_md = subprocess.run([str(SALUS), "doc", "--markdown", str(crypto_sal)], capture_output=True, text=True)
        self.assertEqual(doc_md.returncode, 0, f"doc --markdown failed:\n{doc_md.stderr}")
        self.assertIn("# Module `salus.crypto`", doc_md.stdout)
        self.assertIn("## `fn blake2b_hex(data: str) -> str`", doc_md.stdout)

        with tempfile.TemporaryDirectory() as tmp:
            sample = Path(tmp) / "sample.sal"
            sample.write_text(
                "module sample;\n\n"
                "// Private helper should not appear in docs.\n"
                "fn hidden() -> i32 { 1 }\n\n"
                "/// Public API constant.\n"
                "export const LIMIT: i32 = 100;\n\n"
                "/// Public data record.\n"
                "export struct Item { id: i32; }\n",
                encoding="utf-8",
            )
            res = subprocess.run([str(SALUS), "doc", "--json", str(tmp)], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            items = json.loads(res.stdout)["modules"][0]["items"]
            item_names = {it["name"] for it in items}
            self.assertEqual(item_names, {"LIMIT", "Item"})
            self.assertNotIn("hidden", item_names)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
