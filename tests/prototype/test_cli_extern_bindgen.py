"""Tests for #45: extern "C" FFI declarations, unsafe call boundary, audit inventory, and `salus bindgen` CLI."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestExternCBindgen(unittest.TestCase):
    def test_extern_c_requires_unsafe_with_safety_rationale(self) -> None:
        safe_call_src = """module ffi.codec;

struct CodecHandle;

extern "C" {
    fn codec_open(path: *const u8, len: i64) -> *mut CodecHandle;
    fn codec_close(h: *mut CodecHandle);
}

fn wrapper(ptr: *const u8, len: i64) {
    let h = codec_open(ptr, len);
    codec_close(h);
}
"""
        unsafe_call_src = """module ffi.codec;

struct CodecHandle;

extern "C" {
    fn codec_open(path: *const u8, len: i64) -> *mut CodecHandle;
    fn codec_close(h: *mut CodecHandle);
}

fn wrapper(ptr: *const u8, len: i64) {
    #[safety("ptr is valid for len bytes and codec_close releases handle once")]
    unsafe {
        let h = codec_open(ptr, len);
        codec_close(h);
    }
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f_bad = td / "bad.sal"
            f_bad.write_text(safe_call_src, encoding="utf-8")
            r_bad = run_salus("check", "--library", str(f_bad))
            self.assertEqual(r_bad.returncode, 1)
            self.assertIn("[E_TYPE]", r_bad.stderr)
            self.assertIn("codec_open", r_bad.stderr)
            self.assertIn("unsafe", r_bad.stderr)

            f_ok = td / "ok.sal"
            f_ok.write_text(unsafe_call_src, encoding="utf-8")
            r_ok = run_salus("check", "--library", str(f_ok))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)

            r_audit = run_salus("audit", "--library", "--json", str(f_ok))
            self.assertEqual(r_audit.returncode, 0, r_audit.stderr)
            report = json.loads(r_audit.stdout)
            names = [e["name"] for e in report["extern_functions"]]
            self.assertEqual(names, ["codec_open", "codec_close"])
            self.assertEqual(len(report["unsafe_blocks"]), 1)

    def test_bindgen_generates_checkable_salus_and_json(self) -> None:
        header = """// Sample medical codec C header
struct CodecHandle;
struct CodecHandle* codec_open(const uint8_t* path, size_t len);
void codec_close(struct CodecHandle* h);
int32_t codec_version(void);
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            h_file = td / "codec.h"
            h_file.write_text(header, encoding="utf-8")

            r_sal = run_salus("bindgen", str(h_file))
            self.assertEqual(r_sal.returncode, 0, r_sal.stderr)
            self.assertIn('extern "C"', r_sal.stdout)
            self.assertIn("fn codec_open(path: *const u8, len: i64) -> *mut CodecHandle;", r_sal.stdout)
            self.assertIn("fn codec_close(h: *mut CodecHandle);", r_sal.stdout)
            self.assertIn("fn codec_version() -> i32;", r_sal.stdout)

            # Generated bindings + wrapper must pass `salus check --library`!
            gen_sal = td / "codec_bindings.sal"
            gen_sal.write_text(
                r_sal.stdout
                + '\nfn get_ver() -> i32 { #[safety("pure version query")] unsafe { codec_version() } }\n',
                encoding="utf-8",
            )
            r_chk = run_salus("check", "--library", str(gen_sal))
            self.assertEqual(r_chk.returncode, 0, r_chk.stderr)

            r_json = run_salus("bindgen", "--json", str(h_file))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            data = json.loads(r_json.stdout)
            self.assertEqual(data["opaque_structs"], ["CodecHandle"])
            self.assertEqual([f["name"] for f in data["functions"]], ["codec_open", "codec_close", "codec_version"])

    def test_bindgen_rejects_unrepresentable_c_constructs_with_location(self) -> None:
        cases = [
            ("variadic", "int log_msg(const char* fmt, ...);\n", "variadic"),
            ("union", "union RawPixel { int32_t i; float f; };\n", "union"),
            ("fn_ptr", "void set_cb(void (*cb)(int));\n", "function pointer"),
        ]
        for label, content, needle in cases:
            with self.subTest(label):
                with tempfile.TemporaryDirectory() as td_str:
                    h_file = Path(td_str) / f"{label}.h"
                    h_file.write_text(content, encoding="utf-8")
                    r = run_salus("bindgen", str(h_file))
                    self.assertEqual(r.returncode, 1)
                    self.assertIn(":1:1: [E_SYNTAX]", r.stderr)
                    self.assertIn(needle, r.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
