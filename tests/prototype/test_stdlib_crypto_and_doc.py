"""Tests for Unit N5 (#229): salus.crypto stdlib (monocypher BLAKE2b/HMAC/ct_eq) and salus doc generator."""
from __future__ import annotations

import json
import os
import shutil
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

    // FIPS 180-4 SHA-256 official test vectors
    let sha_empty: str = crypto::sha256_hex("");
    if sha_empty != "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" { return 7; }
    let sha_abc: str = crypto::sha256_hex("abc");
    if sha_abc != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" { return 8; }

    // RFC 4231 Test Case 2: key = "Jefe", data = "what do ya want for nothing?"
    let hmac_sha: str = crypto::hmac_sha256_hex("Jefe", "what do ya want for nothing?");
    if hmac_sha != "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843" { return 9; }

    let r1: str = crypto::random_bytes_hex(16);
    let r2: str = crypto::random_bytes_hex(16);
    if text::byte_len(r1) != 32 || text::byte_len(r2) != 32 { return 10; }
    if r1 == r2 { return 11; }

    let u1: str = crypto::uuid_v4();
    let u2: str = crypto::uuid_v4();
    if text::byte_len(u1) != 36 || text::byte_len(u2) != 36 { return 12; }
    if text::byte_at(u1, 8) != 45 || text::byte_at(u1, 13) != 45 { return 13; }
    if text::byte_at(u1, 14) != 52 { return 14; } // '4'
    if u1 == u2 { return 15; }

    // XChaCha20-Poly1305 AEAD string and binary hex round-trips + tamper checks
    let key_hex: str = crypto::random_bytes_hex(32);
    let nonce_hex: str = crypto::random_bytes_hex(24);
    let sealed_res = crypto::aead_seal_hex(key_hex, nonce_hex, "hdr-v1", "PID|9001|KIM");
    match sealed_res {
        Ok(sealed) => {
            match crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", sealed) {
                Ok(pt) => { if pt != "PID|9001|KIM" { return 16; } },
                Err(_) => { return 17; },
            }
            if crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", "deadbeef").is_ok() { return 28; }
            match crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", sealed) {
                Ok(pt2) => { if pt2 != "PID|9001|KIM" { return 16; } },
                Err(_) => { return 17; },
            }
            if crypto::aead_open_str(key_hex, nonce_hex, "wrong-ad", sealed).is_ok() { return 18; }
            let tampered: str = f"{text::slice(sealed, 0, text::byte_len(sealed) - 2)}ff";
            if tampered == sealed {
                let flipped: str = f"{text::slice(sealed, 0, text::byte_len(sealed) - 2)}00";
                if crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", flipped).is_ok() { return 19; }
            } else {
                if crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", tampered).is_ok() { return 19; }
            }
        },
        Err(_) => { return 20; },
    }
    match crypto::aead_seal_bytes_hex(key_hex, nonce_hex, "bin", "00ff807f") {
        Ok(bin_sealed) => {
            match crypto::aead_open_bytes_hex(key_hex, nonce_hex, "bin", bin_sealed) {
                Ok(bin_out) => { if bin_out != "00ff807f" { return 21; } },
                Err(_) => { return 22; },
            }
        },
        Err(_) => { return 23; },
    }
    match crypto::aead_seal_hex(key_hex, nonce_hex, "", "") {
        Ok(empty_sealed) => {
            match crypto::aead_open_str(key_hex, nonce_hex, "", empty_sealed) {
                Ok(e_out) => { if e_out != "" { return 24; } },
                Err(_) => { return 25; },
            }
        },
        Err(_) => { return 26; },
    }
    if crypto::aead_seal_hex("short", nonce_hex, "", "x").is_ok() { return 27; }
    // Subsequent AEAD open failure after plaintext open must fail cleanly without leaking prior buffer
    if crypto::aead_open_str(key_hex, nonce_hex, "hdr-v1", "deadbeef").is_ok() { return 28; }
    if crypto::aead_open_bytes_hex(key_hex, nonce_hex, "bin", "deadbeef").is_ok() { return 29; }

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
        self.assertEqual(
            names,
            [
                "blake2b_hex",
                "keyed_blake2b_hex",
                "hmac_blake2b_hex",
                "constant_time_eq",
                "sha256_hex",
                "hmac_sha256_hex",
                "random_bytes_hex",
                "uuid_v4",
                "aead_seal_hex",
                "aead_open_str",
                "aead_seal_bytes_hex",
                "aead_open_bytes_hex",
                "keyed_blake2b_hex_secret",
                "keyed_blake2b_bytes_secret",
                "hmac_sha256_hex_secret",
                "hmac_sha256_bytes_secret",
                "constant_time_eq_secret",
                "aead_seal_hex_secret",
                "aead_open_str_secret",
                "aead_seal_bytes_hex_secret",
                "aead_open_bytes_hex_secret",
                "pseudonymize_patient_id",
                "CryptoError",
            ],
        )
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

    def test_salus_json_fs_http_three_engines(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            data_file = tmp_path / "notes.txt"
            src = f"""\
module stdlib_o3;

import salus.json;
import salus.fs;
import salus.http;

fn main() -> i32 {{
    // 1) JSON array traversal & builder round-trip
    let doc: str = "{{\\"items\\":[{{\\"id\\":\\"P-1\\",\\"score\\":10}},{{\\"id\\":\\"P-2\\",\\"score\\":20}}]}}";
    if !json::is_valid(doc) {{ return 1; }}
    if json::array_len(doc, "items") != 2 {{ return 2; }}
    if json::get_str(doc, "items.0.id") != "P-1" {{ return 3; }}
    if json::get_i64(doc, "items.1.score") != 20 {{ return 4; }}

    let built: str = json::object3(
        json::kv_str("resourceType", "Patient"),
        json::kv_i64("version", 4),
        json::kv_bool("active", true)
    );
    if !json::is_valid(built) {{ return 5; }}
    if json::get_str(built, "resourceType") != "Patient" {{ return 6; }}
    if json::get_i64(built, "version") != 4 {{ return 7; }}

    // 2) FS path helpers + read_text_auto + append_text
    if fs::path_join("/var/log", "salus.log") != "/var/log/salus.log" {{ return 8; }}
    if fs::path_join("/var/log/", "salus.log") != "/var/log/salus.log" {{ return 9; }}
    if fs::basename("/var/log/salus.log") != "salus.log" {{ return 10; }}
    if fs::dirname("/var/log/salus.log") != "/var/log" {{ return 11; }}
    let dot_dir: str = fs::dirname("salus.log");
    if text::byte_len(dot_dir) != 1 || text::byte_at(dot_dir, 0) != 46 {{ return 12; }}

    let path: str = "{data_file.as_posix()}";
    let _ = fs::write_text(path, "line1\\n");
    let _ = fs::append_text(path, "line2\\n");
    let content: str = fs::read_text_auto(path);
    if content != "line1\\nline2\\n" {{ return 13; }}

    // 3) HTTP request parser & response formatter
    let req: str = "POST /fhir/Patient HTTP/1.1\\r\\nHost: clinic.local\\r\\nContent-Type: application/fhir+json\\r\\n\\r\\n{{\\"ok\\":true}}";
    if http::parse_method(req) != "POST" {{ return 14; }}
    if http::parse_path(req) != "/fhir/Patient" {{ return 15; }}
    if http::parse_header(req, "Host") != "clinic.local" {{ return 16; }}
    if http::parse_header(req, "content-type") != "application/fhir+json" {{ return 17; }}
    if http::parse_body(req) != "{{\\"ok\\":true}}" {{ return 18; }}

    let resp: str = http::format_response(200, "OK", "application/json", built);
    if !text::starts_with(resp, "HTTP/1.1 200 OK\\r\\n") {{ return 19; }}
    if http::parse_body(resp) != built {{ return 20; }}

    io::println("ok");
    return 0;
}}
"""
            prog = tmp_path / "o3_test.sal"
            exe = tmp_path / "o3_test"
            prog.write_text(src, encoding="utf-8")

            ast = subprocess.run([str(SALUS), "run", "--engine", "ast", str(prog)], capture_output=True, text=True)
            mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(prog)], capture_output=True, text=True)
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                self.assertEqual(res.returncode, 0, f"{label} failed:\n{res.stderr}")
                self.assertEqual(res.stdout.strip(), "ok", f"{label} stdout mismatch: {res.stdout!r}")

    def test_salus_doc_all_stdlib_modules(self) -> None:
        stdlib_dir = ROOT / "stdlib/salus"
        expected_files = sorted(p.stem for p in stdlib_dir.glob("*.sal"))
        self.assertGreaterEqual(len(expected_files), 15)

        doc_json = subprocess.run([str(SALUS), "doc", "--json", str(stdlib_dir)], capture_output=True, text=True)
        self.assertEqual(doc_json.returncode, 0, f"stdlib doc --json failed:\n{doc_json.stderr}")
        modules = json.loads(doc_json.stdout)["modules"]
        mod_names = {m["module"] for m in modules}
        for stem in expected_files:
            self.assertIn(f"salus.{stem}", mod_names, f"missing module salus.{stem} in salus doc output")
        for m in modules:
            self.assertGreater(len(m["items"]), 0, f"module {m['module']} has no exported items")

        doc_md = subprocess.run([str(SALUS), "doc", "--markdown", str(stdlib_dir)], capture_output=True, text=True)
        self.assertEqual(doc_md.returncode, 0, f"stdlib doc --markdown failed:\n{doc_md.stderr}")
        self.assertIn("# Module `salus.crypto`", doc_md.stdout)
        self.assertIn("# Module `salus.json`", doc_md.stdout)
        self.assertIn("# Module `salus.fs`", doc_md.stdout)
        self.assertIn("# Module `salus.http`", doc_md.stdout)

    def test_hmac_blake2b_long_keys_do_not_overflow(self) -> None:
        k65 = "a" * 65
        k129 = "b" * 129
        k512 = "c" * 512
        src = f"""module long_key_test;
import salus.crypto;

fn main() -> i32 {{
    let m65: str = crypto::hmac_blake2b_hex("{k65}", "payload");
    let m129: str = crypto::hmac_blake2b_hex("{k129}", "payload");
    let m512: str = crypto::hmac_blake2b_hex("{k512}", "payload");
    if text::byte_len(m65) != 64 {{ return 1; }}
    if text::byte_len(m129) != 64 {{ return 2; }}
    if text::byte_len(m512) != 64 {{ return 3; }}
    if m65 == m129 || m129 == m512 {{ return 4; }}
    let m512_again: str = crypto::hmac_blake2b_hex("{k512}", "payload");
    if !crypto::constant_time_eq(m512, m512_again) {{ return 5; }}
    io::println("ok");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "long_key.sal"
            exe = tmp_path / "long_key"
            prog.write_text(src, encoding="utf-8")
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed (rc={nat.returncode}):\n{nat.stderr}")
            self.assertEqual(nat.stdout.strip(), "ok")

    def test_crypto_binary_safe_with_embedded_nul(self) -> None:
        src = """module nul_crypto_test;
import salus.crypto;

fn main() -> i32 {
    let a: str = "tok\\0AAA";
    let b: str = "tok\\0BBB";
    if crypto::constant_time_eq(a, b) { return 1; }
    if !crypto::constant_time_eq(a, "tok\\0AAA") { return 2; }
    if crypto::blake2b_hex(a) == crypto::blake2b_hex(b) { return 3; }
    if crypto::sha256_hex(a) == crypto::sha256_hex(b) { return 4; }
    if crypto::hmac_blake2b_hex("k\\01", a) == crypto::hmac_blake2b_hex("k\\02", a) { return 5; }
    if crypto::hmac_blake2b_hex("key", a) == crypto::hmac_blake2b_hex("key", b) { return 6; }
    if crypto::hmac_sha256_hex("k\\01", a) == crypto::hmac_sha256_hex("k\\02", a) { return 7; }
    if crypto::hmac_sha256_hex("key", a) == crypto::hmac_sha256_hex("key", b) { return 8; }
    io::println("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "nul_crypto.sal"
            exe = tmp_path / "nul_crypto"
            prog.write_text(src, encoding="utf-8")
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed (rc={nat.returncode}):\n{nat.stderr}")
            self.assertEqual(nat.stdout.strip(), "ok")

    def test_q6_http_and_safe_json_accessors(self) -> None:
        src = """module q6_http_json;
import salus.http;
import salus.json;

fn main() -> i32 {
    // 1. http::format_response rejects CR/LF injection in reason or content_type
    if http::format_response(200, "OK\\r\\nSet-Cookie: evil=1", "text/plain", "hi") != "" { return 1; }
    if http::format_response(200, "OK", "text/plain\\r\\nX-Bad: 1", "hi") != "" { return 2; }

    // 2. http::parse_header requires a header/body separator and picks earliest boundary
    if http::parse_header("GET / HTTP/1.1\\r\\nHost: example.com", "Host") != "" { return 3; }
    if http::parse_header("GET / HTTP/1.1\\r\\nHost: example.com\\r\\n\\r\\n", "host") != "example.com" { return 4; }
    if http::parse_header("GET / HTTP/1.1\\nHost: legit\\n\\nX-Admin: true\\r\\n\\r\\n", "X-Admin") != "" { return 7; }
    if http::parse_body("GET / HTTP/1.1\\nHost: legit\\n\\nX-Admin: true\\r\\n\\r\\n") != "" { return 8; }
    if http::parse_body("POST / HTTP/1.1\\r\\nHost: legit\\r\\n\\r\\nhello") != "hello" { return 9; }

    // 3. json::try_get_str / try_get_i64 return None without panicking on missing keys, invalid JSON, or type mismatch
    let doc: str = "{\\"name\\":\\"salus\\",\\"count\\":42}";
    let hit_s: str = json::try_get_str(doc, "name") ?? "";
    let miss_s: str = json::try_get_str(doc, "missing") ?? "fallback";
    let bad_s: str = json::try_get_str("{broken", "name") ?? "invalid";
    let wrong_s: str = json::try_get_str(doc, "count") ?? "not-a-str";
    if hit_s != "salus" || miss_s != "fallback" || bad_s != "invalid" || wrong_s != "not-a-str" { return 5; }

    let hit_i: i64 = json::try_get_i64(doc, "count") ?? -1;
    let miss_i: i64 = json::try_get_i64(doc, "nope") ?? -9;
    let bad_i: i64 = json::try_get_i64("not-json", "count") ?? -7;
    let wrong_i: i64 = json::try_get_i64(doc, "name") ?? -5;
    if hit_i != 42 || miss_i != -9 || bad_i != -7 || wrong_i != -5 { return 6; }

    io::println("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "q6_test.sal"
            exe = tmp_path / "q6_test"
            prog.write_text(src, encoding="utf-8")
            mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(prog)], capture_output=True, text=True)
            self.assertEqual(mir.returncode, 0, f"mir failed:\n{mir.stderr}")
            self.assertEqual(mir.stdout.strip(), "ok")
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed:\n{nat.stderr}")
            self.assertEqual(nat.stdout.strip(), "ok")

    def test_salus_crypto_three_engines(self) -> None:
        src = """module crypto_three_engines;
import salus.crypto;

fn main() -> i32 {
    io::println(crypto::blake2b_hex("abc"));
    io::println(crypto::hmac_blake2b_hex("secret-key", "MSH|^~\\\\&|SALUS"));
    io::println(crypto::sha256_hex("abc"));
    io::println(crypto::hmac_sha256_hex("Jefe", "what do ya want for nothing?"));
    io::println(crypto::constant_time_eq("tok\\0AAA", "tok\\0AAA"));
    io::println(crypto::constant_time_eq("tok\\0AAA", "tok\\0BBB"));
    let k: str = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    let n: str = "000102030405060708090a0b0c0d0e0f1011121314151617";
    let sealed: str = crypto::aead_seal_hex(k, n, "hdr", "PID|9001").unwrap_or("");
    let opened: str = crypto::aead_open_str(k, n, "hdr", sealed).unwrap_or("");
    io::println(opened);
    return 0;
}
"""
        expected = (
            "bddd813c634239723171ef3fee98579b94964e3bb1cb3e427262c8c068d52319\n"
            "fdaa99a00a4e81cd4b7f0a38c6da64dd506b137b362383f241db7cb9b66faf3d\n"
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843\n"
            "true\n"
            "false\n"
            "PID|9001\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "crypto_3e.sal"
            exe = tmp_path / "crypto_3e"
            prog.write_text(src, encoding="utf-8")
            ast = subprocess.run([str(SALUS), "run", "--engine", "ast", str(prog)], capture_output=True, text=True)
            mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(prog)], capture_output=True, text=True)
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                self.assertEqual(res.returncode, 0, f"{label} failed:\n{res.stderr}")
                self.assertEqual(res.stdout, expected, f"{label} stdout mismatch: {res.stdout!r}")

    def test_aead_c_abi_invalid_ad_and_null_inputs(self) -> None:
        cxx = next(
            (shutil.which(n) for n in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++") if n and shutil.which(n)),
            None,
        )
        rt_lib = SALUS.parent / "libsalus_rt.a"
        abi_dir = ROOT / "runtime/abi"
        if not cxx or not rt_lib.is_file():
            self.skipTest("no C++ compiler or libsalus_rt.a found")
        harness = r"""
#include "salus_rt_crypto.h"
#include <cstring>
#include <string>

int main() {
    const char* key = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    const char* nonce = "000102030405060708090a0b0c0d0e0f1011121314151617";

    // (nullptr, 0) empty AD must succeed and round-trip.
    const char* s1 = salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, nullptr, 0, "hello", 5);
    if (!s1 || s1[0] == '\0') return 1;
    std::string sealed1(s1);
    const char* o1 = salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, nullptr, 0, sealed1.c_str(), static_cast<int64_t>(sealed1.size()));
    if (!o1 || std::strcmp(o1, "1:hello") != 0) return 2;

    const char* s2 = salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, nullptr, 0, "6869", 4);
    if (!s2 || s2[0] == '\0') return 3;
    std::string sealed2(s2);
    const char* o2 = salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, nullptr, 0, sealed2.c_str(), static_cast<int64_t>(sealed2.size()));
    if (!o2 || std::strcmp(o2, "1:6869") != 0) return 4;

    // Invalid (nullptr, ad_len > 0) and negative ad_len must fail closed across all 4 helpers.
    if (std::strcmp(salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, nullptr, 8, "hello", 5), "") != 0) return 5;
    if (std::strcmp(salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, nullptr, -1, "hello", 5), "") != 0) return 6;
    if (std::strcmp(salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, "ad", -1, "hello", 5), "") != 0) return 7;
    if (std::strcmp(salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, "ad", 2, nullptr, 5), "") != 0) return 8;
    if (std::strcmp(salus_rt_crypto_aead_seal_hex_n(key, 64, nonce, 48, "ad", 2, "hello", -1), "") != 0) return 9;

    if (std::strcmp(salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, nullptr, 8, "6869", 4), "") != 0) return 10;
    if (std::strcmp(salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, nullptr, -1, "6869", 4), "") != 0) return 11;
    if (std::strcmp(salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, "ad", -1, "6869", 4), "") != 0) return 12;
    if (std::strcmp(salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, "ad", 2, nullptr, 4), "") != 0) return 13;
    if (std::strcmp(salus_rt_crypto_aead_seal_bytes_hex_n(key, 64, nonce, 48, "ad", 2, "6869", -1), "") != 0) return 14;

    if (std::strcmp(salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, nullptr, 8, sealed1.c_str(), static_cast<int64_t>(sealed1.size())), "0:invalid_input") != 0) return 15;
    if (std::strcmp(salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, nullptr, -1, sealed1.c_str(), static_cast<int64_t>(sealed1.size())), "0:invalid_input") != 0) return 16;
    if (std::strcmp(salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, "ad", -1, sealed1.c_str(), static_cast<int64_t>(sealed1.size())), "0:invalid_input") != 0) return 17;
    if (std::strcmp(salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, "ad", 2, nullptr, 64), "0:invalid_input") != 0) return 18;
    if (std::strcmp(salus_rt_crypto_aead_open_str_n(key, 64, nonce, 48, "ad", 2, sealed1.c_str(), -1), "0:invalid_input") != 0) return 19;

    if (std::strcmp(salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, nullptr, 8, sealed2.c_str(), static_cast<int64_t>(sealed2.size())), "0:invalid_input") != 0) return 20;
    if (std::strcmp(salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, nullptr, -1, sealed2.c_str(), static_cast<int64_t>(sealed2.size())), "0:invalid_input") != 0) return 21;
    if (std::strcmp(salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, "ad", -1, sealed2.c_str(), static_cast<int64_t>(sealed2.size())), "0:invalid_input") != 0) return 22;
    if (std::strcmp(salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, "ad", 2, nullptr, 64), "0:invalid_input") != 0) return 23;
    if (std::strcmp(salus_rt_crypto_aead_open_bytes_hex_n(key, 64, nonce, 48, "ad", 2, sealed2.c_str(), -1), "0:invalid_input") != 0) return 24;

    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / "aead_null_ad.cpp"
            exe = Path(tmp) / "aead_null_ad"
            cpp.write_text(harness, encoding="utf-8")
            comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", "-O2", f"-I{abi_dir}", str(cpp), str(rt_lib), "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"AEAD invalid AD check failed rc={run.returncode} stderr={run.stderr}")

    def test_aead_negative_length_three_engine_parity(self) -> None:
        src = """module aead_neg_len_3e;

extern "C" {
    fn salus_rt_crypto_aead_seal_hex_n(key_hex: str, key_len: i64, nonce_hex: str, nonce_len: i64, ad: str, ad_len: i64, pt: str, pt_len: i64) -> str;
    fn salus_rt_crypto_aead_open_str_n(key_hex: str, key_len: i64, nonce_hex: str, nonce_len: i64, ad: str, ad_len: i64, sealed_hex: str, sealed_len: i64) -> str;
    fn salus_rt_crypto_aead_seal_bytes_hex_n(key_hex: str, key_len: i64, nonce_hex: str, nonce_len: i64, ad: str, ad_len: i64, pt_hex: str, pt_hex_len: i64) -> str;
    fn salus_rt_crypto_aead_open_bytes_hex_n(key_hex: str, key_len: i64, nonce_hex: str, nonce_len: i64, ad: str, ad_len: i64, sealed_hex: str, sealed_len: i64) -> str;
}

fn main() -> i32 {
    let k: str = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    let n: str = "000102030405060708090a0b0c0d0e0f1011121314151617";
    #[safety("all AEAD helpers reject negative and out-of-bounds byte lengths with identical empty/invalid_input results across engines")]
    unsafe {
        let sealed: str = salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "hi", 2 as i64);
        let bsealed: str = salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "6869", 4 as i64);
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", -1 as i64, "hi", 2 as i64) != "" { return 1; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "hi", -1 as i64) != "" { return 2; }
        if salus_rt_crypto_aead_seal_hex_n(k, -1 as i64, n, 48 as i64, "ad", 2 as i64, "hi", 2 as i64) != "" { return 3; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, -1 as i64, "ad", 2 as i64, "hi", 2 as i64) != "" { return 4; }

        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", -1 as i64, "6869", 4 as i64) != "" { return 5; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "6869", -1 as i64) != "" { return 6; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, -1 as i64, n, 48 as i64, "ad", 2 as i64, "6869", 4 as i64) != "" { return 7; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, -1 as i64, "ad", 2 as i64, "6869", 4 as i64) != "" { return 8; }

        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", -1 as i64, sealed, text::byte_len(sealed) as i64) != "0:invalid_input" { return 9; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, sealed, -1 as i64) != "0:invalid_input" { return 10; }
        if salus_rt_crypto_aead_open_str_n(k, -1 as i64, n, 48 as i64, "ad", 2 as i64, sealed, text::byte_len(sealed) as i64) != "0:invalid_input" { return 11; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, -1 as i64, "ad", 2 as i64, sealed, text::byte_len(sealed) as i64) != "0:invalid_input" { return 12; }

        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", -1 as i64, bsealed, text::byte_len(bsealed) as i64) != "0:invalid_input" { return 13; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, -1 as i64) != "0:invalid_input" { return 14; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, -1 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, text::byte_len(bsealed) as i64) != "0:invalid_input" { return 15; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, -1 as i64, "ad", 2 as i64, bsealed, text::byte_len(bsealed) as i64) != "0:invalid_input" { return 16; }

        let slen: i64 = text::byte_len(sealed) as i64;
        let bslen: i64 = text::byte_len(bsealed) as i64;
        if salus_rt_crypto_aead_seal_hex_n(k, 65 as i64, n, 48 as i64, "ad", 2 as i64, "hi", 2 as i64) != "" { return 19; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 49 as i64, "ad", 2 as i64, "hi", 2 as i64) != "" { return 20; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", 3 as i64, "hi", 2 as i64) != "" { return 21; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "hi", 3 as i64) != "" { return 22; }
        if salus_rt_crypto_aead_seal_hex_n(k, 64 as i64, n, 48 as i64, "ad", 102 as i64, "hi", 2 as i64) != "" { return 23; }

        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 65 as i64, n, 48 as i64, "ad", 2 as i64, "6869", 4 as i64) != "" { return 24; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 49 as i64, "ad", 2 as i64, "6869", 4 as i64) != "" { return 25; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 3 as i64, "6869", 4 as i64) != "" { return 26; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "6869", 5 as i64) != "" { return 27; }
        if salus_rt_crypto_aead_seal_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, "6869", 104 as i64) != "" { return 28; }

        if salus_rt_crypto_aead_open_str_n(k, 65 as i64, n, 48 as i64, "ad", 2 as i64, sealed, slen) != "0:invalid_input" { return 29; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 49 as i64, "ad", 2 as i64, sealed, slen) != "0:invalid_input" { return 30; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", 3 as i64, sealed, slen) != "0:invalid_input" { return 31; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, sealed, slen + 1 as i64) != "0:invalid_input" { return 32; }
        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, sealed, slen + 100 as i64) != "0:invalid_input" { return 33; }

        if salus_rt_crypto_aead_open_bytes_hex_n(k, 65 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, bslen) != "0:invalid_input" { return 34; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 49 as i64, "ad", 2 as i64, bsealed, bslen) != "0:invalid_input" { return 35; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 3 as i64, bsealed, bslen) != "0:invalid_input" { return 36; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, bslen + 1 as i64) != "0:invalid_input" { return 37; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, bslen + 100 as i64) != "0:invalid_input" { return 38; }

        if salus_rt_crypto_aead_open_str_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, sealed, slen) != "1:hi" { return 17; }
        if salus_rt_crypto_aead_open_bytes_hex_n(k, 64 as i64, n, 48 as i64, "ad", 2 as i64, bsealed, bslen) != "1:6869" { return 18; }
    }
    io::println("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "aead_neg.sal"
            exe = tmp_path / "aead_neg"
            prog.write_text(src, encoding="utf-8")
            ast = subprocess.run([str(SALUS), "run", "--engine", "ast", str(prog)], capture_output=True, text=True)
            mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(prog)], capture_output=True, text=True)
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            for label, res in (("ast", ast), ("mir", mir), ("native", nat)):
                self.assertEqual(res.returncode, 0, f"{label} failed (rc={res.returncode}):\n{res.stderr}")
                self.assertEqual(res.stdout.strip(), "ok", f"{label} stdout mismatch: {res.stdout!r}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
