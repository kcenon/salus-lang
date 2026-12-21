#!/usr/bin/env python3
"""Unit R3 tests: bounded MLLP & DICOM UL PDU binary framing C ABI (salus_rt_bytes_*),
stdlib/salus/framing.sal, and guarded kcenon::container adapter syntax.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SHIM_C = ROOT / "stdlib/salus/framing_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_container_adapter.cpp"


def find_cc():
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


FRAMING_PROGRAM = """
module framing_test;
import salus.framing;

export fn main() -> i32 {
    if framing::backend_name() != "standalone-framing" {
        return 10;
    }

    // Invalid capacity must fail closed (-1).
    if framing::new_buf(0) != -1 {
        return 11;
    }

    let h: i32 = framing::new_buf(128);
    if h < 1 {
        return 12;
    }

    // MLLP round-trip
    let hl7: str = "MSH|^~\\\\&|HIS|HOSP|SALUS|GW|20261211||ADT^A01|MSG1|P|2.5";
    let enc_len: i32 = framing::mllp_encode(h, hl7);
    if enc_len != text::byte_len(hl7) + 3 || framing::len(h) != enc_len {
        return 13;
    }
    if framing::mllp_validate(h) != 0 {
        return 14;
    }
    if framing::mllp_decode(h) != hl7 {
        return 15;
    }

    // Truncated MLLP frame must fail closed with SALUS_BYTES_ERR_TRUNCATED (-3).
    if framing::truncate(h, enc_len - 1) != 0 {
        return 16;
    }
    if framing::mllp_validate(h) != -3 {
        return 17;
    }

    // Oversized MLLP payload must fail closed with SALUS_BYTES_ERR_TOO_LARGE (-2).
    let tiny: i32 = framing::new_buf(8);
    if framing::mllp_encode(tiny, "0123456789") != -2 {
        return 18;
    }
    let _ft: i32 = framing::free_buf(tiny);

    // DICOM UL PDU round-trip (P-DATA-TF = 4)
    let pdu_payload: str = "DIMSE-C-STORE-RQ-1.2.840.10008.5.1.4.1.1.2";
    let pdu_len: i32 = framing::dicom_pdu_encode(h, framing::pdu_p_data_tf(), pdu_payload);
    if pdu_len != text::byte_len(pdu_payload) + 6 {
        return 19;
    }
    if framing::dicom_pdu_type(h) != 4 {
        return 20;
    }
    if framing::dicom_pdu_payload_len(h) != text::byte_len(pdu_payload) {
        return 21;
    }
    if framing::dicom_pdu_payload_str(h) != pdu_payload {
        return 22;
    }

    // Truncated DICOM PDU must fail closed (-3).
    if framing::truncate(h, pdu_len - 2) != 0 {
        return 23;
    }
    if framing::dicom_pdu_type(h) != -3 {
        return 24;
    }

    // Invalid PDU type (99) must fail closed (-1).
    if framing::dicom_pdu_encode(h, 99, "bad") != -1 {
        return 25;
    }

    if framing::free_buf(h) != 0 {
        return 26;
    }
    if framing::free_buf(h) != -6 {
        return 27;
    }

    // Streaming MLLP reassembly: split across 0x1C|0x0D boundary, pipelined 2nd frame, smuggle & bounds checks
    match framing::new_buf_raii(256) {
        Ok(sb_in) => {
            var sb = sb_in;
            if sb.push_chunk_hex("0b").is_err() { return 28; }
            if sb.push_chunk_str("MSH|^~\\\\&|A|1").is_err() { return 29; }
            if sb.push_chunk_hex("1c").is_err() { return 30; }
            match sb.pop_mllp() {
                Ok(None) => {},
                _ => return 31,
            }
            if sb.push_chunk_hex("0d0b").is_err() { return 32; }
            if sb.push_chunk_str("PID|1||B").is_err() { return 33; }
            match sb.pop_mllp() {
                Ok(Some(f1)) => {
                    if f1 != "MSH|^~\\\\&|A|1" { return 34; }
                },
                _ => return 35,
            }
            match sb.pop_mllp() {
                Ok(None) => {},
                _ => return 36,
            }
            if sb.push_chunk_hex("1c0d").is_err() { return 37; }
            match sb.pop_mllp() {
                Ok(Some(f2)) => {
                    if f2 != "PID|1||B" { return 38; }
                },
                _ => return 39,
            }
            if sb.len() != 0 { return 40; }

            // Smuggled 0x0B inside payload must fail closed on pop_mllp
            if sb.push_chunk_hex("0b410b421c0d").is_err() { return 41; }
            if sb.pop_mllp().is_ok() { return 42; }
            if sb.clear().is_err() { return 43; }

            // Invalid UTF-8 inside stream frame must fail closed on pop_mllp
            if sb.push_chunk_hex("0b801c0d").is_err() { return 44; }
            if sb.pop_mllp().is_ok() { return 45; }
            if sb.clear().is_err() { return 46; }

            // Embedded NUL (0x00) inside MLLP frame must fail closed on decode and pop_mllp
            if sb.push_chunk_hex("0b4100421c0d").is_err() { return 53; }
            if framing::mllp_validate(sb.raw_handle()) != 0 { return 54; }
            if framing::mllp_decode(sb.raw_handle()) != "" { return 55; }
            if sb.pop_mllp().is_ok() { return 56; }
            if sb.clear().is_err() { return 57; }
        },
        Err(_) => return 47,
    }

    // Bounded non-mutating overflow check
    match framing::new_buf_raii(8) {
        Ok(tiny_in) => {
            var tb = tiny_in;
            if tb.push_chunk_str("123456").is_err() { return 48; }
            match tb.push_chunk_str("789") {
                Err(fe) => {
                    if fe.code != -2 { return 49; }
                },
                Ok(_) => return 50,
            }
            if tb.len() != 6 { return 51; }
        },
        Err(_) => return 52,
    }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""


class TestRtFramingAbi(unittest.TestCase):
    def test_mllp_and_dicom_pdu_framing_native_and_release(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "framing_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, f"framing shim compile failed:\n{comp.stderr}")

            src = tmpdir / "framing_app.sal"
            src.write_text(FRAMING_PROGRAM, encoding="utf-8")
            for label, extra in (("default", []), ("release", ["--release"])):
                out = tmpdir / f"framing_{label}"
                build = subprocess.run(
                    [str(BINARY), "build", *extra, "--link-arg", str(shim_obj), "-o", str(out), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"{label} build failed:\n{build.stdout}\n{build.stderr}")
                run = subprocess.run([str(out)], capture_output=True, text=True, timeout=15)
                self.assertEqual(run.returncode, 0, f"{label} run failed rc={run.returncode}: {run.stderr}")
                self.assertIn("SALUS_TEST_OK", run.stdout, f"{label} assertions failed:\n{run.stdout}\n{run.stderr}")

    def test_kcenon_container_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        res = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"container adapter syntax check failed:\n{res.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
