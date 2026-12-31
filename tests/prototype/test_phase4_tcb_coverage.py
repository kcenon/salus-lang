#!/usr/bin/env python3
"""Phase 4 (#593) targeted full-TCB negative, boundary, and error-path coverage tests.

Exercises uncovered error/boundary paths in:
  - runtime/native_text.cpp (default-mode Secret<T>, crypto *_secret, terminology codes, scalar formatting)
  - runtime/live_io.cpp (JSON parser/escape/path edge cases, Bytes/Env/FS/TCP errors, PTY CSI/UTF-8 escapes)
  - cli/cli_pkg.cpp (salus bindgen C types/preproc/struct-tag/error paths + salus pkg subcommand errors/tree/vendor)
  - codegen/native_build.cpp (kcenon link manifest validation, prefix lookup, cross-target, spawn errors, native REPL)
  - typeck/ownership.cpp (call borrow conflicts, returned-ref origins, lock-guard & async suspension borrows)
"""
from __future__ import annotations

import fcntl
import hashlib
import json
import os
import pty
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import textwrap
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
from cli_test_harness import EditorChannel, linked_digest  # noqa: E402
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1]).resolve()
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus"))).resolve()
    UNITTEST_ARGV = sys.argv


def run_salus(*args: str, cwd: Path | None = None, input_text: str | None = None,
              env: dict[str, str] | None = None, timeout: int = 90) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        cwd=cwd or ROOT,
        input=input_text,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def write_file(tmp: Path, rel: str, content: str) -> Path:
    p = tmp / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(textwrap.dedent(content).lstrip("\n"), encoding="utf-8")
    return p


class TestNativeTextCoverage(unittest.TestCase):
    def test_default_native_secret_crypto_terminology_and_formatting(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-nt-") as td:
            tmp = Path(td)
            src = write_file(tmp, "native_text_cov.sal", """
                module p4.native_text;
                import salus.crypto;

                extern "C" {
                    fn salus_rt_secret_quarantine_begin();
                    fn salus_rt_secret_quarantine_count() -> u64;
                    fn salus_rt_secret_quarantine_last_addr() -> u64;
                    fn salus_rt_secret_quarantine_last_size() -> i64;
                    fn salus_rt_secret_quarantine_any_nonzero() -> i32;
                    fn salus_rt_secret_quarantine_end();
                    fn salus_rt_secret_cstr_wipe_count() -> u64;
                    fn salus_rt_secret_cstr_quarantine_any_nonzero() -> i32;
                    fn salus_rt_crypto_blake2b_hex(data: str) -> str;
                    fn salus_rt_crypto_hmac_blake2b_hex(key: str, data: str) -> str;
                    fn salus_rt_crypto_ct_eq(a: str, b: str) -> i32;
                    fn salus_rt_crypto_sha256_hex(data: str) -> str;
                    fn salus_rt_crypto_hmac_sha256_hex(key: str, data: str) -> str;
                }

                fn main() {
                    #[safety("test-only quarantine probe in default coverage build")]
                    unsafe { salus_rt_secret_quarantine_begin(); }

                    {
                        let s1 = Secret::new("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
                        let s2 = Secret::new("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
                        let s3 = Secret::new("short-key");
                        let s_empty = Secret::new("");
                        let _ = s1.try_mlock();
                        let _ = s_empty.try_mlock();
                        io::println(f"eq={s1.ct_eq(&s2)} neq={s1.ct_eq(&s3)} len={s1.byte_len()}");

                        let kb = bytes::from_text("binary-secret-key-bytes", 64);
                        let sb = Secret::new(kb);
                        let raw_arr: [u8; 4] = [1, 2, 3, 4];
                        let sa = Secret::new(raw_arr);
                        let si = Secret::new(42 as i64);
                        io::println(f"sb={sb.byte_len()} sa={sa.byte_len()} si={si.byte_len()}");

                        let nonce = "000102030405060708090a0b0c0d0e0f1011121314151617";
                        let m1 = crypto::keyed_blake2b_hex_secret(&s1, "msg");
                        let m2 = crypto::keyed_blake2b_bytes_secret(&sb, "msg");
                        let m3 = crypto::hmac_sha256_hex_secret(&s1, "msg");
                        let m4 = crypto::hmac_sha256_bytes_secret(&sb, "msg");
                        let eqs = crypto::constant_time_eq_secret(&s1, &s2);
                        io::println(f"macs={text::byte_len(m1)}|{text::byte_len(m2)}|{text::byte_len(m3)}|{text::byte_len(m4)}|{eqs}");

                        let sealed_ok = crypto::aead_seal_hex_secret(&s1, nonce, "ad", "hello-secret");
                        var opened_str = "";
                        if let Ok(ct) = sealed_ok {
                            if let Ok(pt) = crypto::aead_open_str_secret(&s1, nonce, "ad", ct) {
                                opened_str = pt;
                            }
                            let bad_tag = crypto::aead_open_str_secret(&s1, nonce, "wrong-ad", ct);
                            let bad_key = crypto::aead_open_str_secret(&s3, nonce, "ad", ct);
                            let bad_ct = crypto::aead_open_str_secret(&s1, nonce, "ad", "00");
                            io::println(f"bad_str={bad_tag.is_err()}|{bad_key.is_err()}|{bad_ct.is_err()}");
                        }
                        let bad_seal = crypto::aead_seal_hex_secret(&s3, nonce, "ad", "x");
                        io::println(f"opened={opened_str} bad_seal={bad_seal.is_err()}");

                        let bsealed = crypto::aead_seal_bytes_hex_secret(&s1, nonce, "ad", "deadbeef");
                        var bopened = "";
                        if let Ok(ct) = bsealed {
                            if let Ok(pt) = crypto::aead_open_bytes_hex_secret(&s1, nonce, "ad", ct) {
                                bopened = pt;
                            }
                            let bad_b = crypto::aead_open_bytes_hex_secret(&s1, nonce, "bad", ct);
                            let bad_b2 = crypto::aead_open_bytes_hex_secret(&s1, nonce, "ad", "zz");
                            io::println(f"bad_bytes={bad_b.is_err()}|{bad_b2.is_err()}");
                        }
                        let bad_bs = crypto::aead_seal_bytes_hex_secret(&s1, nonce, "ad", "abc");
                        let bad_bs2 = crypto::aead_seal_bytes_hex_secret(&s3, nonce, "ad", "abcd");
                        io::println(f"bopened={bopened} bad_bs={bad_bs.is_err()}|{bad_bs2.is_err()}");

                        let pid1 = PatientId::new("  PT-001  ");
                        let pid2 = PatientId::new("PT-001");
                        let pid_empty = PatientId::new("   ");
                        let pseudo1 = crypto::pseudonymize_patient_id(&s1, &pid1);
                        let pseudo_empty = crypto::pseudonymize_patient_id(&s1, &pid_empty);
                        io::println(f"pid={pid1.matches(&pid2)}|{pid1.matches(&pid_empty)}|{pid_empty.is_empty()}|{text::byte_len(pseudo1)}|{text::byte_len(pseudo_empty)}");
                    }

                    #[safety("read quarantine probe results after secret drop")]
                    unsafe {
                        let cnt = salus_rt_secret_quarantine_count();
                        let addr = salus_rt_secret_quarantine_last_addr();
                        let sz = salus_rt_secret_quarantine_last_size();
                        let nz = salus_rt_secret_quarantine_any_nonzero();
                        let cwc = salus_rt_secret_cstr_wipe_count();
                        let cnz = salus_rt_secret_cstr_quarantine_any_nonzero();
                        salus_rt_secret_quarantine_end();
                        io::println(f"q={cnt > 0}|{addr != 0}|{sz >= 0}|{nz}|{cwc > 0}|{cnz}");

                        let h1 = salus_rt_crypto_blake2b_hex("abc");
                        let h2 = salus_rt_crypto_hmac_blake2b_hex("k", "abc");
                        let h3 = salus_rt_crypto_sha256_hex("abc");
                        let h4 = salus_rt_crypto_hmac_sha256_hex("k", "abc");
                        let ce1 = salus_rt_crypto_ct_eq("abc", "abc");
                        let ce2 = salus_rt_crypto_ct_eq("abc", "abd");
                        let ce3 = salus_rt_crypto_ct_eq("abc", "ab");
                        io::println(f"c_api={text::byte_len(h1)}|{text::byte_len(h2)}|{text::byte_len(h3)}|{text::byte_len(h4)}|{ce1}|{ce2}|{ce3}");
                    }

                    // Plain crypto negative + long-key paths + random clamping + uuid
                    let long_key = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefEXTRA";
                    let lk_b2 = crypto::keyed_blake2b_hex(long_key, "payload");
                    let lk_s2 = crypto::hmac_sha256_hex(long_key, "payload");
                    let r0 = crypto::random_bytes_hex(0);
                    let r_neg = crypto::random_bytes_hex(-5);
                    let r_big = crypto::random_bytes_hex(200);
                    let u4 = crypto::uuid_v4();
                    io::println(f"extra={text::byte_len(lk_b2)}|{text::byte_len(lk_s2)}|{text::byte_len(r0)}|{text::byte_len(r_neg)}|{text::byte_len(r_big)}|{text::byte_len(u4)}");

                    // text::contains_only + formatting all scalar kinds, range, and Point3
                    let co1 = text::contains_only("abc", "abcdef");
                    let co2 = text::contains_only("abz", "abcdef");
                    let co3 = text::contains_only("", "abcdef");
                    let v_i8: i8 = -7;
                    let v_i16: i16 = -300;
                    let v_u8: u8 = 200;
                    let v_u16: u16 = 50000;
                    let v_u32: u32 = 3000000000;
                    let v_u64: u64 = 123456789012;
                    let v_f32: f32 = 1.5;
                    let v_ch: char = 'Z';
                    let v_rng = 2..5;
                    let v_pt = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);
                    io::println(f"fmt={co1}|{co2}|{co3}|{v_i8}|{v_i16}|{v_u8}|{v_u16}|{v_u32}|{v_u64}|{v_f32}|{v_ch}|{v_rng}|{v_pt}");

                    // Terminology code runtime validation (LOINC, SNOMED, KCD)
                    let ok_loinc = loinc::parse("2345-7").is_ok();
                    let bad_loinc1 = loinc::parse("2345-8").is_ok();
                    let bad_loinc2 = loinc::parse("abc").is_ok();
                    let bad_loinc3 = loinc::parse("12345678-0").is_ok();
                    let ok_snomed = snomed::parse("73211009").is_ok();
                    let bad_snomed1 = snomed::parse("73211008").is_ok();
                    let bad_snomed2 = snomed::parse("12345").is_ok();
                    let bad_snomed3 = snomed::parse("0123456").is_ok();
                    let bad_snomed4 = snomed::parse("12345a7").is_ok();
                    let ok_kcd = kcd8::parse("J06.9").is_ok();
                    let ok_kcd2 = kcd8::parse("A00").is_ok();
                    let bad_kcd1 = kcd8::parse("a00").is_ok();
                    let bad_kcd2 = kcd8::parse("A0").is_ok();
                    let bad_kcd3 = kcd8::parse("A00.").is_ok();
                    let bad_kcd4 = kcd8::parse("A00.12345").is_ok();
                    let bad_kcd5 = kcd8::parse("A00-1").is_ok();
                    io::println(f"codes={ok_loinc}|{bad_loinc1}|{bad_loinc2}|{bad_loinc3}|{ok_snomed}|{bad_snomed1}|{bad_snomed2}|{bad_snomed3}|{bad_snomed4}|{ok_kcd}|{ok_kcd2}|{bad_kcd1}|{bad_kcd2}|{bad_kcd3}|{bad_kcd4}|{bad_kcd5}");
                }
            """)
            out_bin = tmp / "native_text_cov"
            bld = run_salus("build", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("eq=true neq=false len=64", run.stdout)
            self.assertIn("opened=hello-secret bad_seal=true", run.stdout)
            self.assertIn("bopened=deadbeef bad_bs=true|true", run.stdout)
            self.assertIn("q=true|true|true|0|true|0", run.stdout)
            self.assertIn("codes=true|false|false|false|true|false|false|false|false|true|true|false|false|false|false|false", run.stdout)


class TestLiveIoCoverage(unittest.TestCase):
    def test_json_bytes_env_fs_tcp_edge_and_negative_paths(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-io-") as td:
            tmp = Path(td)
            # Pick a closed ephemeral port for deterministic connection-refused checks.
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
                s.bind(("127.0.0.1", 0))
                closed_port = s.getsockname()[1]

            src = write_file(tmp, "live_io_cov.sal", f"""
                module p4.live_io;

                fn check_json() {{
                    let complex = "{{\\"esc\\":\\"a\\\\\\"b\\\\\\\\c\\\\/d\\\\be\\\\ff\\\\ng\\\\rh\\\\ti\\\\u0041\\\\u07ff\\\\u4e2d\\\\ud83d\\\\ude00\\",\\"num\\":-0.5e+2,\\"exp\\":1E-3,\\"zero\\":0,\\"big\\":99999999999999999999999,\\"b\\":true,\\"bf\\":false,\\"n\\":null,\\"arr\\":[10,20,30],\\"empty_arr\\":[],\\"empty_obj\\":{{}}}}";
                    io::println(f"jok={{json::valid(complex)}}|{{json::has(complex, "esc")}}|{{json::has(complex, "arr.1")}}|{{json::has(complex, "arr.9")}}|{{json::has(complex, "arr.x")}}|{{json::has(complex, "arr.")}}|{{json::has(complex, "zero.x")}}|{{json::has(complex, "")}}");
                    io::println(f"jtypes={{json::is_str(complex, "esc")}}|{{json::is_i64(complex, "zero")}}|{{json::array_len(complex, "arr")}}|{{json::array_len("[1,2]", "")}}|{{json::array_len(complex, "zero")}}|{{json::array_len("{{bad", "a")}}");
                    io::println(f"jnums={{json::get_num_str(complex, "zero")}}|{{json::get_num_str(complex, "num")}}|{{json::get_num_str(complex, "big")}}|{{json::get_num_str(complex, "b")}}|{{json::get_num_str("{{bad", "a")}}");

                    // Malformed JSON inputs covering every Parser rejection branch
                    let b1 = json::valid("\\"\\\\x\\"");
                    let b2 = json::valid("\\"\\\\u0000\\"");
                    let b3 = json::valid("\\"\\\\udc00\\"");
                    let b4 = json::valid("\\"\\\\ud800\\\\u0041\\"");
                    let b5 = json::valid("\\"\\\\ud800\\"");
                    let b6 = json::valid("\\"\\\\u12\\"");
                    let b7 = json::valid("\\"\\\\uZZZZ\\"");
                    let b8 = json::valid("\\"unterminated");
                    let b9 = json::valid("\\"\\\\");
                    let b10 = json::valid("-a");
                    let b11 = json::valid("1.");
                    let b12 = json::valid("1e");
                    let b13 = json::valid("1e+");
                    let b14 = json::valid("{{ \\"a\\": 1, \\"a\\": 2 }}");
                    let b15 = json::valid("[1, 2");
                    let b16 = json::valid("[1 2]");
                    let b17 = json::valid("{{ \\"a\\" 1 }}");
                    let b18 = json::valid("{{ \\"a\\": 1 \\"b\\": 2 }}");
                    let b19 = json::valid("{{ \\"a\\": 1");
                    let b20 = json::valid("[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]");
                    let b21 = json::valid("true trailing");
                    let b22 = json::valid("tru");
                    let b23 = json::valid("fals");
                    let b24 = json::valid("nul");
                    let b25 = json::valid("@");
                    let b26 = json::has("{{bad", "a");
                    let b27 = json::is_str("{{bad", "a");
                    let b28 = json::is_i64("{{bad", "a");
                    io::println(f"jbad={{b1}}|{{b2}}|{{b3}}|{{b4}}|{{b5}}|{{b6}}|{{b7}}|{{b8}}|{{b9}}|{{b10}}|{{b11}}|{{b12}}|{{b13}}|{{b14}}|{{b15}}|{{b16}}|{{b17}}|{{b18}}|{{b19}}|{{b20}}|{{b21}}|{{b22}}|{{b23}}|{{b24}}|{{b25}}|{{b26}}|{{b27}}|{{b28}}");

                    // Control-char and full escape_string coverage
                    let raw_ctrl = "a\\"b\\\\c\\nd\\re\\t\\u{{0008}}\\u{{000c}}\\u{{0001}}\\u{{001f}}";
                    let esc = json::escape(raw_ctrl);
                    let b_ctrl = json::valid("\\"\\u{{0001}}\\"");
                    io::println(f"jesc={{text::byte_len(esc) > 20}}|{{b_ctrl}}");
                }}

                fn check_bytes_env_fs(work: str) {{
                    let buf = bytes::new(4);
                    bytes::push(buf, 0xC3);
                    bytes::push(buf, 0xA9);
                    let valid1 = bytes::is_valid_utf8(buf);
                    bytes::push(buf, 0xFF);
                    let valid2 = bytes::is_valid_utf8(buf);
                    let b0 = bytes::get(buf, 0);
                    bytes::clear(buf);
                    io::println(f"bytes={{valid1}}|{{valid2}}|{{b0}}|{{bytes::len(buf)}}");

                    let ac = env::arg_count();
                    let has_path = env::has("PATH");
                    let has_none = env::has("SALUS_NONEXISTENT_VAR_P4_999");
                    let got_none = env::get("SALUS_NONEXISTENT_VAR_P4_999");
                    let t1 = time::now_unix_ms();
                    let t2 = time::monotonic_ms();
                    io::eprintln("p4-stderr-line");
                    io::println(f"env={{ac > 0}}|{{has_path}}|{{has_none}}|{{text::byte_len(got_none)}}|{{t1 > 0}}|{{t2 >= 0}}");

                    let sub = f"{{work}}/nested/dir";
                    let mk = fs::mkdir_all(sub);
                    let p = f"{{sub}}/pub.txt";
                    let data = bytes::from_text("hello-file", 64);
                    let pub1 = file::publish_new(p, data);
                    let pub2 = file::publish_new(p, data);
                    let app = file::append(p, data);
                    let ex = file::exists(p);
                    let sz = file::size(p);
                    let ls = fs::list_dir(sub);
                    let rm1 = file::remove(p);
                    let rm2 = file::remove(p);
                    io::println(f"fs={{mk}}|{{pub1}}|{{pub2}}|{{app}}|{{ex}}|{{sz}}|{{text::contains(ls, "pub.txt")}}|{{rm1}}|{{rm2}}");
                }}

                async fn async_client(port: i32) {{
                    let cli = tcp::connect_addr("localhost", port, 500);
                    let msg = bytes::from_text("ping-async", 32);
                    let wr = tcp::write(cli, msg, 500);
                    let tbuf = bytes::new(8);
                    let tmo = tcp::read(cli, tbuf, 4, 20);
                    let tiny = bytes::new(2);
                    let cap = tcp::read(cli, tiny, 4, 20);
                    tcp::close_stream(cli);
                    io::println(f"atcp={{wr}}|{{tmo <= 0}}|{{cap < 0}}");
                }}

                async fn check_tcp() {{
                    let listener = tcp::listen_addr("127.0.0.1", 0);
                    let port = tcp::port(listener);
                    let refused1 = tcp::try_connect_loopback_plaintext({closed_port}, 100);
                    let refused2 = tcp::try_connect_addr("127.0.0.1", {closed_port}, 100);
                    let refused3 = tcp::try_connect_addr("localhost", {closed_port}, 200);
                    let s1 = tcp::connect_status(refused1);
                    let s2 = tcp::connect_status(refused2);
                    let s3 = tcp::connect_status(refused3);
                    io::println(f"refused={{s1 != 0}}|{{s2 != 0}}|{{s3 != 0}}");

                    task::scope(async |s| {{
                        let ar1 = tcp::try_connect_loopback_plaintext({closed_port}, 100);
                        let ar2 = tcp::try_connect_addr("127.0.0.1", {closed_port}, 100);
                        let ar3 = tcp::try_connect_addr("localhost", {closed_port}, 200);
                        io::println(f"aref={{tcp::connect_status(ar1) != 0}}|{{tcp::connect_status(ar2) != 0}}|{{tcp::connect_status(ar3) != 0}}");

                        s.spawn(async_client(port));
                        let srv = tcp::accept(listener, 500);
                        let rbuf = bytes::new(32);
                        let rd = tcp::read(srv, rbuf, 10, 500);
                        io::println(f"srv={{rd}}|{{bytes::to_text(rbuf)}}");
                        tcp::close_stream(srv);
                    }}).await;
                    tcp::close_listener(listener);
                }}

                async fn main() {{
                    check_json();
                    let work = env::arg(0);
                    check_bytes_env_fs(work);
                    check_tcp().await;
                }}
            """)
            out_bin = tmp / "live_io_cov"
            bld = run_salus("build", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            run = subprocess.run([str(out_bin), "--", str(tmp)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("jok=1|1|1|0|0|1|0|0", run.stdout)
            self.assertIn("jbad=0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0|0", run.stdout)
            self.assertIn("srv=10|ping-async", run.stdout)
            self.assertIn("atcp=10|true|true", run.stdout)

            # Fast MIR panic checks for live_io.cpp error branches (no extra clang links!)
            panic_cases = [
                'let _ = bytes::new(-1);',
                'let _ = bytes::from_text("abcd", 2);',
                'let b = bytes::new(2); let _ = bytes::get(b, 0);',
                'let b = bytes::new(1); bytes::push(b, 300);',
                'let b = bytes::new(1); bytes::push(b, 65); bytes::push(b, 66);',
                'let b = bytes::new(4); bytes::push(b, 255); let _ = bytes::to_text(b);',
                'let _ = env::arg(999);',
                'let _ = env::has("");',
                'let _ = env::get("");',
                'let _ = json::get_str("{bad", "a");',
                'let _ = json::get_str("{\\"a\\":1}", "b");',
                'let _ = json::get_str("{\\"a\\":1}", "a");',
                'let _ = json::get_i64("{bad", "a");',
                'let _ = json::get_i64("{\\"a\\":\\"s\\"}", "b");',
                'let _ = json::get_i64("{\\"a\\":\\"s\\"}", "a");',
                'let _ = tcp::listen_loopback_plaintext(-1);',
                'let _ = tcp::listen_addr("999.999.999.999", 0);',
                'let _ = tcp::connect_loopback_plaintext(0, 10);',
                'let _ = tcp::connect_addr("", 80, 10);',
                'let _ = tcp::connect_addr("127.0.0.1", 0, 10);',
                'let _ = file::read("/nonexistent_salus_p4_file_xyz", bytes::new(16));',
                'let _ = fs::list_dir("/nonexistent_salus_p4_dir_xyz");',
            ]
            for idx, stmt in enumerate(panic_cases):
                psrc = write_file(tmp, f"panic_{idx}.sal", f"module p4.p{idx};\nfn main() {{\n    {stmt}\n}}\n")
                r = run_salus("run", str(psrc))
                self.assertNotEqual(r.returncode, 0, f"expected failure for case {idx}: {stmt}")

    def test_pty_terminal_escape_and_utf8_edge_sequences(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-pty-") as td:
            tmp = Path(td)
            src = write_file(tmp, "pty_edge.sal", """
                module p4.pty_edge;
                fn main() {
                    let t = term::open();
                    let w = bytes::from_text("OK", 8);
                    let _ = term::write(t, w);
                    var count: i32 = 0;
                    while count < 18 {
                        let ev = term::read_event(t, 120);
                        if ev == 0 { break; }
                        count += 1;
                    }
                    io::println(f"events={count}");
                    term::close(t);
                }
            """)
            out_bin = tmp / "pty_edge"
            bld = run_salus("build", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)

            master_fd, slave_fd = pty.openpty()
            try:
                fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
                proc = subprocess.Popen(
                    [str(out_bin)],
                    stdin=slave_fd,
                    stdout=slave_fd,
                    stderr=subprocess.PIPE,
                    close_fds=True,
                )
                os.close(slave_fd)
                slave_fd = -1
                time.sleep(0.05)
                # Send SS3 (OP..OS, OH, OF), CSI modified/tilde keys, Shift+Tab, UTF-8 2/3/4-byte, bad UTF-8, bare ESC
                payload = (
                    b"\x1bOP\x1bOQ\x1bOR\x1bOS\x1bOH\x1bOF"
                    b"\x1b[1;5A\x1b[2~\x1b[3~\x1b[5~\x1b[6~\x1b[Z"
                    b"\xc3\xa9\xe4\xb8\xad\xf0\x9f\x98\x80\xff\x1b"
                )
                os.write(master_fd, payload)
                chunks: list[bytes] = []
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline:
                    r, _, _ = select.select([master_fd], [], [], 0.1)
                    if r:
                        try:
                            data = os.read(master_fd, 4096)
                            if not data:
                                break
                            chunks.append(data)
                        except OSError:
                            break
                    if proc.poll() is not None and not r:
                        break
                _, err_bytes = proc.communicate(timeout=5)
                self.assertEqual(proc.returncode, 0, err_bytes.decode("utf-8", errors="replace"))
                out_text = b"".join(chunks).decode("utf-8", errors="replace")
                self.assertIn("events=", out_text)
            finally:
                if slave_fd >= 0:
                    os.close(slave_fd)
                os.close(master_fd)


class TestCliPkgAndBindgenCoverage(unittest.TestCase):
    def test_bindgen_comprehensive_types_and_error_branches(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-bg-") as td:
            tmp = Path(td)
            # 1. Positive header hitting all C scalar/pointer/struct/preproc/comment/splicing/inline paths
            ok_h = tmp / "full_api.h"
            ok_h.write_bytes(
                b"#define IGNORED 1 // line comment in macro\r\n"
                b"#define STR_MAC \"hello /* not comment */\" /* block comment\n"
                b"   across lines */\n"
                b"/* leading block comment */\n"
                b"// leading line comment\n"
                b"struct OpaqueHandle;\n"
                b"struct Config { int flags; struct Inner { int x; } sub; } g_cfg[2] = { { 1 }, { 2 } }, *g_ptr;\n"
                b"static inline int helper_inline(void) { return 0; }\n"
                b"void* alloc_buf(size_t n, int8_t a, int16_t b, int32_t c, int64_t d);\n"
                b"uint64_t u_ops(uint8_t a, uint16_t b, uint32_t c, uint64_t d, float f, double g, bool ok, _Bool ok2);\n"
                b"long long c_ints(signed char sc, unsigned char uc, const char* cs, char* ms,\\\n"
                b"                 short s, unsigned short us, long l, unsigned long ul,\\\r\n"
                b"                 unsigned long long ull, int i, unsigned int ui);\n"
                b"const volatile struct OpaqueHandle* open_h(struct OpaqueHandle* const h);\n"
            )
            r_ok = run_salus("bindgen", str(ok_h))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertIn("extern \"C\"", r_ok.stdout)
            self.assertIn("struct OpaqueHandle;", r_ok.stdout)

            # Also cover --json flag and usage errors
            r_json = run_salus("bindgen", "--json", str(ok_h))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            self.assertIn("OpaqueHandle", r_json.stdout)
            self.assertEqual(run_salus("bindgen").returncode, 2)
            self.assertEqual(run_salus("bindgen", "--unknown", str(ok_h)).returncode, 2)
            self.assertEqual(run_salus("bindgen", str(tmp / "missing.h")).returncode, 2)

            # 2. Negative headers hitting every error diagnostic branch in bindgen_command
            bad_headers = {
                "plain_char": "int f(char c);\n",
                "struct_by_val": "struct S; int f(struct S s);\n",
                "bad_int_combo": "signed unsigned int f(void);\n",
                "short_long": "short long int f(void);\n",
                "unknown_type": "UnknownType f(void);\n",
                "kw_type": "return f(void);\n",
                "bad_struct_tag": "int f(struct int* p);\n",
                "proto_vs_file_scope": "int f(struct Tag* p);\nstruct Tag;\n",
                "two_proto_scopes": "int f(struct Tag* p);\nint g(struct Tag* q);\n",
                "dup_struct_def": "struct Dup { int a; };\nstruct Dup { int b; };\n",
                "anon_struct_ret": "struct { int a; } f(void);\n",
                "union_decl": "union U { int a; };\n",
                "variadic": "int printf(const char* fmt, ...);\n",
                "fn_ptr": "void reg(void (*cb)(int));\n",
                "unterm_str": 'const char* x = "unterminated\n;',
                "unterm_comment": "/* unterminated comment\nint f(void);\n",
                "unmatched_rbrace": "int f(void); }\n",
                "unterm_lbrace": "struct S { int x;\n",
                "missing_semi": "int f(void)\n",
                "bad_struct_suffix": "struct S { int x; } 123;\n",
                "bad_opaque": "struct 123;\n",
                "bad_struct_decl_kw": "struct if { int a; };\n",
                "bad_brace_decl": "enum E { A = 1 } 123;\n",
            }
            for name, content in bad_headers.items():
                h = tmp / f"bad_{name}.h"
                h.write_text(content, encoding="utf-8")
                res = run_salus("bindgen", str(h))
                self.assertNotEqual(res.returncode, 0, f"expected bindgen error for {name}")

    def test_pkg_subcommand_edges_tree_vendor_and_errors(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-pkg-") as td:
            tmp = Path(td)
            key = "phase4-test-lock-key-32bytes-min!!"
            mod_a = write_file(tmp, "dep_a/mod.sal", "module dep_a;\nexport fn a() -> i32 { 1 }\n")
            mod_b = write_file(tmp, "dep_b/mod.sal", "module dep_b;\nexport fn b() -> i32 { 2 }\n")
            main_sal = write_file(tmp, "main.sal", "module app;\nfn main() -> i32 { 0 }\n")
            manifest = write_file(tmp, "salus.salproj", 'entry "main.sal";\n')

            # Create child lockfile inside dep_a/ so tree + vendor + install traverse transitive locks
            child_lock = tmp / "dep_a/salus.lock"
            r_cl = run_salus("pkg", "lock", "--key", key, "-o", str(child_lock), "dep_b=../dep_b/mod.sal:net")
            self.assertEqual(r_cl.returncode, 0, r_cl.stderr)

            root_lock = tmp / "salus.lock"
            r_rl = run_salus("pkg", "lock", "--key", key, "-o", str(root_lock), "dep_a=dep_a/mod.sal:io")
            self.assertEqual(r_rl.returncode, 0, r_rl.stderr)

            # list, verify, tree (text and --json), add, update, vendor, install --offline, remove
            for cmd in (
                ("pkg", "list", "--key", key, str(manifest)),
                ("pkg", "list", "--json", "--key", key, str(root_lock)),
                ("pkg", "verify", "--key", key, str(manifest)),
                ("pkg", "verify", "--json", "--key", key, str(root_lock)),
                ("pkg", "tree", "--key", key, str(manifest)),
                ("pkg", "tree", "--json", "--key", key, str(root_lock)),
                ("pkg", "add", "--key", key, str(manifest), "dep_b=dep_b/mod.sal:fs"),
                ("pkg", "update", "--key", key, str(manifest), "dep_b"),
                ("pkg", "update", "--key", key, str(root_lock)),
                ("pkg", "vendor", "--key", key, "--out", str(tmp / "vdir"), str(manifest)),
                ("pkg", "install", "--offline", "--vendor", str(tmp / "vdir"), "--key", key, str(manifest)),
                ("pkg", "remove", "--key", key, str(manifest), "dep_b"),
            ):
                res = run_salus(*cmd)
                self.assertEqual(res.returncode, 0, f"{cmd} failed: {res.stderr}")
            self.assertTrue((tmp / "vdir/dep_a").is_dir())

            # Negative / usage error paths across all pkg subcommands
            bad_cmds = [
                ("pkg",),
                ("pkg", "bogus"),
                ("pkg", "lock"),
                ("pkg", "lock", "--key", key, "-o", str(tmp / "bad.lock"), "noequals"),
                ("pkg", "lock", "--key", key, "-o", str(tmp / "bad.lock"), "../bad=dep_a/mod.sal"),
                ("pkg", "lock", "--key", key, "-o", str(tmp / "bad.lock"), "abs=/etc/passwd"),
                ("pkg", "lock", "--key", key, "-o", str(tmp / "bad.lock"), "miss=missing.sal"),
                ("pkg", "add", "--key", key, str(root_lock)),
                ("pkg", "add", "--key", key, str(root_lock), "badspec"),
                ("pkg", "add", "--key", key, str(root_lock), "../bad=dep_a/mod.sal"),
                ("pkg", "add", "--key", key, str(root_lock), "miss=missing.sal"),
                ("pkg", "remove", "--key", key, str(root_lock)),
                ("pkg", "remove", "--key", key, str(root_lock), "nonexistent"),
                ("pkg", "update", "--key", key, str(root_lock), "nonexistent"),
                ("pkg", "vendor", "--key", key, str(tmp / "no.lock")),
                ("pkg", "install", "--key", key, str(tmp / "no.lock")),
                ("pkg", "tree", "--key", key),
                ("pkg", "list", "--key", key),
            ]
            for cmd in bad_cmds:
                res = run_salus(*cmd)
                self.assertNotEqual(res.returncode, 0, f"expected error for {cmd}")
            self.assertTrue(main_sal.is_file() and mod_a.is_file() and mod_b.is_file())


class TestNativeBuildCoverage(unittest.TestCase):
    def test_kcenon_manifest_validation_cross_target_spawn_and_native_repl(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-nb-") as td:
            tmp = Path(td)
            src = write_file(tmp, "app.sal", "module p4.app;\nfn main() -> i32 { 0 }\n")
            out_bin = tmp / "app"

            # 1. Missing kcenon prefix directory
            r_miss = run_salus("build", "--backend=kcenon", "--kcenon-prefix", str(tmp / "no_such_dir"),
                               "-o", str(out_bin), str(src))
            self.assertNotEqual(r_miss.returncode, 0)

            # 2. Malformed salus-kcenon-links.v1 manifest cases
            pref = tmp / "kpref"
            pref.mkdir()
            dummy_a = pref / "libmock.a"
            dummy_a.write_bytes(b"!<arch>\n")
            ext_a = tmp / "outside.a"
            ext_a.write_bytes(b"!<arch>\n")
            sym_a = pref / "sym.a"
            sym_a.symlink_to(ext_a)
            valid_dir = tmp / "ldir"
            valid_dir.mkdir()

            bad_manifests = [
                "",
                "# wrong header\n",
                "# salus.kcenon.links.v1\n[badsection]\n",
                "# salus.kcenon.links.v1\n@archive:libmock.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:bad\x01name.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:/abs/path.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:../outside.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:sym.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@archive:missing.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-L\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-L../bad\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-L/nonexistent_salus_dir_p4\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-Wl,-rpath,\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-Wl,-rpath,../bad\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-Wl,-rpath,/nonexistent_salus_dir_p4\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n-Wl,--disallowed-flag\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\n@force_load:missing.a\n",
                "# salus.kcenon.links.v1\n[adapter:pool]\nbare_missing.a\n",
            ]
            manifest_file = pref / "salus-kcenon-links.v1"
            for idx, mtext in enumerate(bad_manifests):
                manifest_file.write_text(mtext, encoding="utf-8")
                res = run_salus("build", "--backend=kcenon", "--kcenon-adapter=pool",
                                "--kcenon-prefix", str(pref), "-o", str(out_bin), str(src))
                self.assertNotEqual(res.returncode, 0, f"expected manifest error #{idx}: {mtext!r}")

            # 3. Valid manifest flags (with fake linker that exits 0/1 to hit allowed flags + release reject)
            manifest_file.write_text(
                "# salus.kcenon.links.v1\n"
                "[adapter:pool]\n"
                "@force_load:libmock.a\n"
                "libmock.a\n"
                f"-L{valid_dir}\n"
                f"-Wl,-rpath,{valid_dir}\n"
                "-lsqlite3\n-lssl\n-lcrypto\n-ldl\n-licuuc\n-licudata\n-fsanitize=address,undefined\n",
                encoding="utf-8",
            )
            # Under --release, -fsanitize=address,undefined is rejected by is_allowed_manifest_link_flag!
            r_rel_san = run_salus("build", "--release", "--backend=kcenon", "--kcenon-adapter=pool",
                                  "--kcenon-prefix", str(pref), "-o", str(out_bin), str(src))
            self.assertNotEqual(r_rel_san.returncode, 0)

            # Without --release, manifest passes and invokes SALUS_CLANGXX (use /nonexistent to hit throw_spawn_error)
            env_bad_cc = dict(os.environ, SALUS_CLANGXX="/nonexistent_salus_clangxx_p4")
            r_spawn = run_salus("build", "--backend=kcenon", "--kcenon-adapter=pool",
                                "--kcenon-prefix", str(pref), "-o", str(out_bin), str(src), env=env_bad_cc)
            self.assertNotEqual(r_spawn.returncode, 0)

            # 4. Non-manifest prefix missing adapter archive and missing dependency archive
            manifest_file.unlink()
            r_no_ad = run_salus("build", "--backend=kcenon", "--kcenon-adapter=pool",
                                "--kcenon-prefix", str(pref), "-o", str(out_bin), str(src))
            self.assertNotEqual(r_no_ad.returncode, 0)
            (pref / "libsalus_kcenon_pool.a").write_bytes(b"!<arch>\n")
            r_no_dep = run_salus("build", "--backend=kcenon", "--kcenon-adapter=pool",
                                 "--kcenon-prefix", str(pref), "-o", str(out_bin), str(src))
            self.assertNotEqual(r_no_dep.returncode, 0)

            # 5. Cross-target missing runtime (hits target_matches_host + cross-target lookup)
            foreign = "x86_64-unknown-linux-gnu" if sys.platform == "darwin" else "arm64-apple-darwin"
            r_cross = run_salus("build", "--target", foreign, "-o", str(out_bin), str(src))
            self.assertNotEqual(r_cross.returncode, 0)

            # 6. Tiny native REPL invocation exercising NativeReplLibrary, repl_text_literal, repl_text_equal, and ~Item() destructor
            repl_src = write_file(tmp, "repl_mod.sal", """
                module p4.repl_mod;
                struct Item {
                    id: i32;
                    ~Item() { io::println(self.id); }
                }
                export fn greet(name: str) -> str { f"hi:{name}" }
                export fn run_item() -> i32 {
                    let _x = Item { id: 7 };
                    7
                }
            """)
            r_repl = run_salus("repl", "--engine", "native", str(repl_src),
                               input_text='greet("salus") == "hi:salus"\nrun_item()\n:quit\n')
            self.assertEqual(r_repl.returncode, 0, r_repl.stderr)
            self.assertIn("true", r_repl.stdout)
            self.assertIn("7", r_repl.stdout)

            # 7. Additional native_build.cpp error & option branches:
            # --anti-attach without --release, output colliding with input, task::scope native run with -- arg,
            # --kcenon-adapter=all, stdlib observability/network auto-detection, and SALUS_HOME lookup.
            r_aa = run_salus("build", "--anti-attach", "-o", str(out_bin), str(src))
            self.assertNotEqual(r_aa.returncode, 0)

            r_collide = run_salus("build", "-o", str(src), str(src))
            self.assertNotEqual(r_collide.returncode, 0)

            r_all_ad = run_salus("build", "--backend=kcenon", "--kcenon-adapter=all",
                                 "--kcenon-prefix", str(tmp / "no_all_pref"), "-o", str(out_bin), str(src))
            self.assertNotEqual(r_all_ad.returncode, 0)

            dom_src = write_file(tmp, "dom_app.sal", """
                module p4.dom_app;
                import salus.log;
                import salus.http;
                fn main() -> i32 { 0 }
            """)
            r_dom = run_salus("build", "--backend=kcenon", "--kcenon-prefix", str(tmp / "no_dom_pref"),
                              "-o", str(out_bin), str(dom_src))
            self.assertNotEqual(r_dom.returncode, 0)

            task_arg_src = write_file(tmp, "task_args.sal", """
                module p4.task_args;
                async fn noop() {}
                async fn main() {
                    task::scope(async |s| { s.spawn(noop()); }).await;
                    io::println(f"arg0={env::arg(0)}");
                }
            """)
            r_run_args = run_salus("run", "--engine", "native", str(task_arg_src), "--", "hello-arg")
            self.assertEqual(r_run_args.returncode, 0, r_run_args.stderr)
            self.assertIn("arg0=hello-arg", r_run_args.stdout)

            # Relocated binary with SALUS_HOME pointing to a dir missing runtime exercises SALUS_HOME candidate loop
            reloc_dir = tmp / "reloc_home"
            reloc_dir.mkdir()
            reloc_bin = reloc_dir / "salus"
            shutil.copy2(SALUS, reloc_bin)
            reloc_bin.chmod(0o755)
            fake_home = tmp / "fake_salus_home"
            fake_home.mkdir()
            env_home = dict(os.environ, SALUS_HOME=str(fake_home))
            r_home = subprocess.run([str(reloc_bin), "build", "-o", str(out_bin), str(src)],
                                    cwd=ROOT, env=env_home, capture_output=True, text=True, timeout=60)
            self.assertNotEqual(r_home.returncode, 0)


class TestOwnershipBranchCoverage(unittest.TestCase):
    def test_ownership_call_borrows_ref_origins_and_async_suspensions(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-own-") as td:
            tmp = Path(td)
            # Positive cases covering legal reborrows, returned-ref origins, lock-guard Err branches, loop break ref
            ok_src = write_file(tmp, "own_ok.sal", """
                module p4.own_ok;

                struct Pair {
                    a: i32;
                    b: i32;
                    fn get_a(&self) -> &i32 { &self.a }
                    fn get_a_mut(&mut self) -> &mut i32 { &mut self.a }
                }

                fn pick_first(x: &Pair, y: &Pair) -> &i32 { &x.a }
                fn take_disjoint(a: &mut i32, b: &mut i32) -> i32 { *a + *b }
                fn match_ref(p: &Pair, flag: bool) -> &i32 {
                    match flag {
                        true => &p.a,
                        false => &p.b,
                    }
                }
                fn loop_ref(p: &Pair) -> &i32 {
                    loop {
                        break &p.a;
                    }
                }
                struct Outer {
                    inner: Pair;
                }

                fn use_local_ref_method(p_in: Pair) -> i32 {
                    var p = p_in;
                    let r = &p;
                    let a = r.get_a();
                    let _ = *a;
                    let mr = &mut p;
                    let ma = mr.get_a_mut();
                    *ma = 5;
                    let _ = pick_first(&p, &p);
                    let _ = match_ref(&p, true);
                    let _ = loop_ref(&p);
                    var arr = [Pair { a: 1, b: 2 }, Pair { a: 3, b: 4 }];
                    arr[0] = Pair { a: 5, b: 6 };
                    arr[1].a = 9;
                    let o = Outer { inner: Pair { a: 7, b: 8 } };
                    let ro = &o;
                    let ri = &ro.inner;
                    let _ = ri.a + arr[0].a + arr[1].a;
                    take_disjoint(&mut p.a, &mut p.b)
                }
                async fn noop() -> i32 { 1 }
                async fn lock_err_patterns(m: &Mutex<i32>) -> i32 {
                    if let Err(_e) = m.lock() {
                        return noop().await;
                    }
                    0
                }
                fn local_mutex_lock_loans() -> i32 {
                    let m = Mutex::new(10);
                    let _ = m.lock();
                    let res = m.lock();
                    match res {
                        Ok(g) => { let _ = g.get(); },
                        Err(_) => {},
                    }
                    var res2 = m.lock();
                    let _ = res2;
                    res2 = m.lock();
                    let _ = res2;
                    let blk_res = { m.lock() };
                    let _ = blk_res;
                    let Ok(g_le) = m.lock() else { return 0; };
                    let _ = g_le.get();
                    if let Ok(g_u) = m.lock() {
                        g_u.set(20);
                    }
                    let _ = lock_and_get(&m);
                    let rw = RwLock::new(5);
                    let _ = rw.read();
                    let _ = rw.write();
                    1
                }
                fn lock_and_get(m: &Mutex<i32>) -> Result<i32, LockError> {
                    let g = m.lock()?;
                    Ok(g.get())
                }
                async fn main() {
                    let _ = use_local_ref_method(Pair { a: 1, b: 2 });
                    let _ = local_mutex_lock_loans();
                    let m = Mutex::new(10);
                    let _ = lock_err_patterns(&m).await;
                }
            """)
            r_ok = run_salus("check", str(ok_src))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)

            # Negative cases hitting concentrated E_BORROW branches in ownership.cpp
            neg_cases = [
                # 1. Call borrow conflict: shared then exclusive (&s, &mut s)
                """
                module p4.n1;
                struct S { x: i32; }
                fn f(a: &S, b: &mut S) -> i32 { a.x + b.x }
                fn main() -> i32 { var s = S { x: 1 }; f(&s, &mut s) }
                """,
                # 2. Call borrow conflict: exclusive then exclusive (&mut s, &mut s)
                """
                module p4.n2;
                struct S { x: i32; }
                fn f(a: &mut S, b: &mut S) -> i32 { a.x + b.x }
                fn main() -> i32 { var s = S { x: 1 }; f(&mut s, &mut s) }
                """,
                # 3. Call borrow conflict: exclusive then shared (&mut s, &s)
                """
                module p4.n3;
                struct S { x: i32; }
                fn f(a: &mut S, b: &S) -> i32 { a.x + b.x }
                fn main() -> i32 { var s = S { x: 1 }; f(&mut s, &s) }
                """,
                # 4. Call borrow conflict via local refs (r = &s, &mut s)
                """
                module p4.n4;
                struct S { x: i32; }
                fn f(a: &S, b: &mut S) -> i32 { a.x + b.x }
                fn main() -> i32 { var s = S { x: 1 }; let r = &s; f(r, &mut s) }
                """,
                # 5. Call borrow conflict via two local mut/shared refs
                """
                module p4.n5;
                struct S { x: i32; }
                fn f(a: &mut S, b: &S) -> i32 { a.x + b.x }
                fn main() -> i32 { var s = S { x: 1 }; let mr = &mut s; let r = &s; f(mr, r) }
                """,
                # 6. Temporary receiver producing returned reference
                """
                module p4.n6;
                struct S { x: i32; fn get(&self) -> &i32 { &self.x } }
                fn make() -> S { S { x: 1 } }
                fn main() -> i32 { let r = make().get(); *r }
                """,
                # 7. Returning reference borrowing local value from match arm
                """
                module p4.n7;
                fn bad(flag: bool) -> i32 {
                    let r = match flag {
                        true => { let local = 1; &local },
                        false => { let local2 = 2; &local2 },
                    };
                    *r
                }
                fn main() -> i32 { bad(true) }
                """,
                # 8. Shared Vec iteration across .await suspension
                """
                module p4.n8;
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    var v: Vec<i32> = Vec::new();
                    v.push(1);
                    var sum = 0;
                    for x in &v {
                        sum += x + step().await;
                    }
                    sum
                }
                async fn main() { let _ = bad().await; }
                """,
                # 9. Lock guard held across .await suspension
                """
                module p4.n9;
                async fn step() -> i32 { 1 }
                async fn bad(m: &Mutex<i32>) -> i32 {
                    if let Ok(g) = m.lock() {
                        let _ = step().await;
                        return g.get();
                    }
                    0
                }
                async fn main() { let m = Mutex::new(1); let _ = bad(&m).await; }
                """,
                # 10. Local borrow held across .await suspension
                """
                module p4.n10;
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    let x = 10;
                    let r = &x;
                    let _ = step().await;
                    *r
                }
                async fn main() { let _ = bad().await; }
                """,
                # 11. Mutable call argument across .await in subsequent arg
                """
                module p4.n11;
                struct S { x: i32; }
                async fn step() -> i32 { 1 }
                fn take(s: &mut S, v: i32) -> i32 { s.x + v }
                async fn bad() -> i32 {
                    var s = S { x: 1 };
                    take(&mut s, step().await)
                }
                async fn main() { let _ = bad().await; }
                """,
                # 12. Shared structure call argument across .await in subsequent arg
                """
                module p4.n12;
                struct S { x: i32; }
                async fn step() -> i32 { 1 }
                fn take(s: &S, v: i32) -> i32 { s.x + v }
                async fn bad() -> i32 {
                    let s = S { x: 1 };
                    take(&s, step().await)
                }
                async fn main() { let _ = bad().await; }
                """,
                # 13. Mutable method receiver across .await in method argument
                """
                module p4.n13;
                struct S { x: i32; fn add(&mut self, v: i32) -> i32 { self.x += v; self.x } }
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    var s = S { x: 1 };
                    s.add(step().await)
                }
                async fn main() { let _ = bad().await; }
                """,
                # 14. Returning reference to local variable via loop break
                """
                module p4.n14;
                fn bad() -> i32 {
                    let r = loop {
                        let tmp = 7;
                        break &tmp;
                    };
                    *r
                }
                fn main() -> i32 { bad() }
                """,
                # 15. Returning reference to local variable from function
                """
                module p4.n15;
                fn bad() -> &i32 {
                    let local = 42;
                    &local
                }
                fn main() -> i32 { *bad() }
                """,
                # 16. Returning reference to by-value parameter from function
                """
                module p4.n16;
                fn bad(x: i32) -> &i32 { &x }
                fn main() -> i32 { *bad(1) }
                """,
                # 17. Returning mutable reference from shared parameter
                """
                module p4.n17;
                struct S { x: i32; }
                fn bad(s: &S) -> &mut i32 { &mut s.x }
                fn main() -> i32 { let s = S { x: 1 }; *bad(&s) }
                """,
                # 18. Returning slice from raw pointer without borrowed parameter origin
                """
                module p4.n18;
                fn bad(p: *const i32) -> &[i32] {
                    #[safety("negative test for raw pointer slice return origin")]
                    unsafe { slice::from_raw_parts(p, 1) }
                }
                fn main() -> i32 { 0 }
                """,
                # 19. Lock result holding guard held across .await via let binding
                """
                module p4.n19;
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    let m = Mutex::new(1);
                    let res = m.lock();
                    let _ = step().await;
                    match res { Ok(g) => g.get(), Err(_) => 0 }
                }
                async fn main() { let _ = bad().await; }
                """,
                # 20. Mutating a shared borrowed Vec parameter
                """
                module p4.n20;
                fn bad(v: &Vec<i32>) { v.push(1); }
                fn main() { let v: Vec<i32> = Vec::new(); bad(&v); }
                """,
                # 21. Moving Mutex while lock result is still live
                """
                module p4.n21;
                fn consume(m: Mutex<i32>) { let _ = m; }
                fn main() {
                    let m = Mutex::new(1);
                    let res = m.lock();
                    consume(m);
                    let _ = res;
                }
                """,
                # 22. Guard held in let-else across .await
                """
                module p4.n22;
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    let m = Mutex::new(1);
                    let Ok(g) = m.lock() else { return 0; };
                    let _ = step().await;
                    g.get()
                }
                async fn main() { let _ = bad().await; }
                """,
                # 23. Unread mutable Result variable overwritten before reading
                """
                module p4.n23;
                fn bad() -> i32 {
                    let m = Mutex::new(1);
                    var r = m.lock();
                    r = m.lock();
                    let _ = r;
                    0
                }
                fn main() -> i32 { bad() }
                """,
                # 24. Returning reference to local variable inside conditional branch
                """
                module p4.n24;
                fn bad(p: &i32, flag: bool) -> &i32 {
                    if flag {
                        let local = 9;
                        return &local;
                    }
                    p
                }
                fn main() -> i32 { let x = 1; *bad(&x, true) }
                """,
                # 25. Passing MutexGuard result directly into call while another arg awaits
                """
                module p4.n25;
                async fn step() -> i32 { 1 }
                fn use_res(r: Result<MutexGuard<i32>, LockError>, v: i32) -> i32 {
                    match r { Ok(g) => g.get() + v, Err(_) => v }
                }
                async fn bad() -> i32 {
                    let m = Mutex::new(1);
                    use_res(m.lock(), step().await)
                }
                async fn main() { let _ = bad().await; }
                """,
                # 26. Using borrowed local ref inside while let Err loop across .await
                """
                module p4.n26;
                async fn step() -> i32 { 1 }
                async fn bad() -> i32 {
                    let m = Mutex::new(1);
                    while let Ok(g) = m.lock() {
                        let _ = step().await;
                        return g.get();
                    }
                    0
                }
                async fn main() { let _ = bad().await; }
                """,
            ]
            for idx, code in enumerate(neg_cases, 1):
                nsrc = write_file(tmp, f"own_neg_{idx}.sal", code)
                res = run_salus("check", str(nsrc))
                self.assertNotEqual(res.returncode, 0, f"expected E_BORROW for neg case #{idx}")


class TestNativeRtPoolCoverage(unittest.TestCase):
    def test_native_rt_pool_full_c_abi_and_error_paths(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-pool-") as td:
            tmp = Path(td)
            src = write_file(tmp, "pool_cov.sal", """
                module p4.pool_cov;
                import salus.pool;

                extern "C" {
                    fn salus_rt_pool_create_ordered(workers: i32, prios: *const i32, counts: *const i32) -> i32;
                    fn salus_rt_pool_submit(handle: i32, priority: i32, fn_ptr: *const u8, ctx: *const u8, out_id: *mut i64) -> i32;
                    fn salus_rt_pool_submit_with_claim(handle: i32, priority: i32, fn_ptr: *const u8, ctx: *const u8, out_id: *mut i64) -> i32;
                    fn salus_rt_pool_wait(handle: i32, job_id: i64, out_result: *mut i32) -> i32;
                    fn salus_rt_pool_cancel_job(handle: i32, job_id: i64) -> i32;
                }

                fn main() {
                    let bname = pool::backend_name();
                    let h = pool::create(2);
                    let r_hi = pool::run_i32(h, pool::prio_high(), 11, 20);
                    let r_no = pool::run_i32(h, pool::prio_normal(), 22, 20);
                    let r_lo = pool::run_i32(h, pool::prio_low(), 33, 20);
                    let pk = pool::peak_active(h);
                    let cl = pool::claims(h);
                    let qc = pool::queued_count(h);
                    let cp = pool::cancel_pending(h);
                    let after_cp = pool::run_i32(h, pool::prio_normal(), 1, 1);
                    let ds = pool::destroy(h);
                    let ds_stale = pool::destroy(h);
                    io::println(f"basic={bname}|{h > 0}|{r_hi >= 0}|{r_no >= 0}|{r_lo >= 0}|{pk >= 1}|{cl >= 3}|{qc == 0}|{cp == 0}|{after_cp < 0}|{ds == 0}|{ds_stale < 0}");

                    // Invalid create / handle / priority / work_iters paths
                    let e_c0 = pool::create(0);
                    let e_c65 = pool::create(65);
                    let e_rh = pool::run_i32(99999, pool::prio_normal(), 1, 1);
                    let e_rp = pool::run_i32(99999, 9, 1, 1);
                    let e_ri1 = pool::run_i32(99999, pool::prio_normal(), 1, -1);
                    let e_ri2 = pool::run_i32(99999, pool::prio_normal(), 1, 2000000);
                    let e_cp = pool::cancel_pending(99999);
                    let e_pk = pool::peak_active(99999);
                    let e_cl = pool::claims(99999);
                    let e_qc = pool::queued_count(99999);
                    io::println(f"errs={e_c0 < 0}|{e_c65 < 0}|{e_rh < 0}|{e_rp < 0}|{e_ri1 < 0}|{e_ri2 < 0}|{e_cp < 0}|{e_pk < 0}|{e_cl < 0}|{e_qc < 0}");

                    // Direct C ABI ordered create, submit/wait/cancel_job error paths, and valid ordered run
                    let ok_prios: [i32; 5] = [0, 1, 2, 2, 1];
                    let ok_counts: [i32; 2] = [3, 2];
                    let bad_cnt0: [i32; 1] = [0];
                    let bad_cnt4: [i32; 1] = [4];
                    let bad_grade: [i32; 1] = [9];
                    let dup_grade: [i32; 2] = [0, 0];
                    let one_cnt: [i32; 1] = [1];
                    let two_cnt: [i32; 1] = [2];
                    var jid: i64 = 0;
                    var out_res: i32 = 0;

                    #[safety("exercise salus_rt_pool_* C ABI positive and negative paths")]
                    unsafe {
                        let p_ok = ptr::from_ref(&ok_prios[0]);
                        let c_ok = ptr::from_ref(&ok_counts[0]);
                        let null_i32 = ptr::null::<i32>();
                        let null_u8 = ptr::null::<u8>();
                        let null_i64 = ptr::null_mut::<i64>();
                        let null_res = ptr::null_mut::<i32>();

                        let eo0 = salus_rt_pool_create_ordered(0, p_ok, c_ok);
                        let eo65 = salus_rt_pool_create_ordered(65, p_ok, c_ok);
                        let eon1 = salus_rt_pool_create_ordered(1, null_i32, c_ok);
                        let eon2 = salus_rt_pool_create_ordered(1, p_ok, null_i32);
                        let eoc0 = salus_rt_pool_create_ordered(1, p_ok, ptr::from_ref(&bad_cnt0[0]));
                        let eoc4 = salus_rt_pool_create_ordered(1, p_ok, ptr::from_ref(&bad_cnt4[0]));
                        let eog = salus_rt_pool_create_ordered(1, ptr::from_ref(&bad_grade[0]), ptr::from_ref(&one_cnt[0]));
                        let eod = salus_rt_pool_create_ordered(1, ptr::from_ref(&dup_grade[0]), ptr::from_ref(&two_cnt[0]));

                        let ho = salus_rt_pool_create_ordered(2, p_ok, c_ok);
                        let ro = pool::run_i32(ho, pool::prio_high(), 7, 10);
                        let es1 = salus_rt_pool_submit(ho, 1, null_u8, null_u8, ptr::from_mut(&mut jid));
                        let es2 = salus_rt_pool_submit_with_claim(ho, 1, null_u8, null_u8, ptr::from_mut(&mut jid));
                        let ew1 = salus_rt_pool_wait(ho, 0, ptr::from_mut(&mut out_res));
                        let ew2 = salus_rt_pool_wait(ho, 1, null_res);
                        let ew3 = salus_rt_pool_wait(99999, 1, ptr::from_mut(&mut out_res));
                        let ew4 = salus_rt_pool_wait(ho, 99999, ptr::from_mut(&mut out_res));
                        let ec1 = salus_rt_pool_cancel_job(ho, 0);
                        let ec2 = salus_rt_pool_cancel_job(99999, 1);
                        let ec3 = salus_rt_pool_cancel_job(ho, 99999);
                        let _ = null_i64;
                        let dso = pool::destroy(ho);
                        io::println(f"ord={eo0 < 0}|{eo65 < 0}|{eon1 < 0}|{eon2 < 0}|{eoc0 < 0}|{eoc4 < 0}|{eog < 0}|{eod < 0}|{ho > 0}|{ro >= 0}|{es1 < 0}|{es2 < 0}|{ew1 < 0}|{ew2 < 0}|{ew3 < 0}|{ew4 < 0}|{ec1 < 0}|{ec2 < 0}|{ec3 < 0}|{dso == 0}");
                    }

                    // Leave one pool open at process exit to cover stop_all_native_pools_atexit & ~PoolRegistry.
                    let leaked_for_atexit = pool::create(1);
                    let _ = pool::run_i32(leaked_for_atexit, pool::prio_normal(), 9, 5);
                    io::println(f"atexit={leaked_for_atexit > 0}");
                }
            """)
            out_bin = tmp / "pool_cov"
            bld = run_salus("build", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("basic=standalone|true|true|true|true|true|true|true|true|true|true|true", run.stdout)
            self.assertIn("errs=true|true|true|true|true|true|true|true|true|true", run.stdout)
            self.assertIn("ord=true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true", run.stdout)
            self.assertIn("atexit=true", run.stdout)


class TestLspIndexCoverage(unittest.TestCase):
    @staticmethod
    def _frame(msg: dict) -> bytes:
        body = json.dumps(msg).encode("utf-8")
        return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body

    @staticmethod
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

    def test_lsp_index_manifests_trace_ids_namespaces_semantic_and_syntax_fallback(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-lsp-") as td:
            root = Path(td)
            (root / "src/lib").mkdir(parents=True)
            (root / "checks").mkdir(parents=True)
            (root / "reqs.md").write_text(
                "# Requirements\n- REQ-101 Primary requirement\n| RC-202 | Risk control |\n",
                encoding="utf-8",
            )
            salproj = root / "app.salproj"
            salproj.write_text(
                'entry "src/main.sal";\nchecks "checks";\nrequirements "reqs.md";\n',
                encoding="utf-8",
            )
            # Also create an invalid manifest that sorts before app.salproj to hit entry.valid = false
            (root / "00_bad.salproj").write_text("not_a_valid_directive;\n", encoding="utf-8")
            # Create a nested disk-only module with syntax error to hit module_root_for unparsed module-header fallback
            (root / "src/pkg/sub").mkdir(parents=True)
            disk_mod = root / "src/pkg/sub/disk_err.sal"
            disk_mod.write_text("module pkg.sub.disk_err;\nfn bad( {\n", encoding="utf-8")
            disk_uri = disk_mod.resolve().as_uri()
            util_p = root / "src/lib/util.sal"
            util_p.write_text(
                "module lib.util;\n"
                "export const MAGIC: i32 = 7;\n"
                "export struct Boxed { export val: i32; }\n"
                "export enum Mode { Fast, Safe }\n"
                "export fn double_it(x: i32) -> i32 { x * 2 }\n",
                encoding="utf-8",
            )
            reexp_p = root / "src/lib/reexp.sal"
            reexp_p.write_text(
                "module lib.reexp;\n"
                "export import lib.util.{ double_it as dbl };\n"
                "import lib.util.*;\n",
                encoding="utf-8",
            )

            main_src = textwrap.dedent("""\
                module app;
                import lib.util as u;
                import lib.util.{ double_it };

                enum LocalFlag { On, Off }
                enum MyErr { Fail }
                struct NoClone { x: i32; }
                struct Item {
                    id: i32;
                    fn label(&self) -> i32 { self.id }
                    fn clone(&self) -> Item { Item { id: self.id } }
                }
                concept Tag { fn tag(&self) -> i32; }
                impl Tag for Item { fn tag(&self) -> i32 { self.id } }

                #[req("REQ-101")]
                #[risk_control("RC-202", hazard = "hz")]
                fn semantic_demo(
                    v: Vec<i32>,
                    v_sec: Vec<Secret<str>>,
                    v_it: Vec<Item>,
                    opt: Option<i32>,
                    opt_nc: Option<NoClone>,
                    res: Result<i32, MyErr>,
                    arc_it: Arc<Item>,
                    box_it: Box<Item>,
                    box_nc: Box<NoClone>,
                    mtx: Mutex<i32>,
                    rw: RwLock<i32>,
                    phi_v: Phi<i32>,
                    phi_ref: &Phi<i32>,
                    phi_it: Phi<Item>,
                    phi_nc: Phi<NoClone>,
                    sec: Secret<str>,
                    pid: PatientId,
                    lc: Code<Loinc>,
                    cell: Cell<i32>,
                    atom: AtomicI32,
                    ch: Channel<i32>,
                    pt: Point3<Lps>,
                    num: f64,
                    qty: i32[mg],
                    arr: [i32; 2],
                    arr_own: [String; 2],
                    sl: &[i32],
                    sl_own: &[String],
                    txt: String,
                    it: Item,
                ) {
                    if let Ok(mg) = mtx.lock() {
                        let _ = mg.get();
                    }
                    if let Ok(rg) = rw.read() {
                        let _ = rg.get();
                    }
                    if let Ok(wg) = rw.write() {
                        let _ = wg.get();
                    }
                    let _ = v.len();
                    let _ = v_sec.len();
                    let _ = v_it.len();
                    let _ = opt.is_some();
                    let _ = opt_nc.is_some();
                    let _ = res.is_ok();
                    let _ = arc_it.label();
                    let _ = box_it.label();
                    let _ = box_nc.x;
                    let _ = mtx.is_poisoned();
                    let _ = rw.is_poisoned();
                    let _ = phi_v.clone();
                    let _ = phi_ref.clone();
                    let _ = phi_it.clone();
                    let _ = phi_nc;
                    let _ = sec.byte_len();
                    let _ = pid.is_empty();
                    let _ = lc.as_str();
                    let _ = cell.get();
                    let _ = atom.load();
                    let _ = pt.distance(pt);
                    let _ = num.is_finite();
                    let _ = qty;
                    let _ = arr.len();
                    let _ = arr_own.len();
                    let _ = sl.len();
                    let _ = sl_own.len();
                    let _ = txt.clone();
                    let _ = it.label();
                    let _ = ch;
                }

                #[test]
                #[verifies("REQ-101")]
                fn t_req_check() {}

                async fn noop() {}

                async fn scope_and_ns() {
                    task::scope(async |sc| {
                        sc.spawn(noop());
                    }).await;
                    let _ = u::double_it(1);
                }

                fn main() {
                    let _ = double_it(1);
                }
            """)
            main_p = root / "src/main.sal"
            main_p.write_text(main_src, encoding="utf-8")
            chk_main = run_salus("check", str(main_p))
            self.assertEqual(chk_main.returncode, 0, chk_main.stderr)
            main_uri = main_p.resolve().as_uri()

            # Build completion probe buffer containing namespace, trace-attr, import, and dot-completion lines.
            ns_names = [
                "u", "task::Priority", "LocalFlag", "io", "time", "log", "trace", "dev", "env", "fs",
                "file", "text", "bytes", "map", "json", "tcp", "term", "task", "channel", "Phi",
                "LockError", "Duration", "String", "Affine", "u8", "Cel", "loinc", "RoundingMode",
            ]
            ns_lines = [f"    let _ns_{idx} = {ns}::;" for idx, ns in enumerate(ns_names)]
            probe_src = (
                main_src
                + "\nfn ns_probes() {\n"
                + "    // import salus.\n"
                + "\n".join(ns_lines)
                + "\n    \n}\n"
            )
            # Also create a standalone file with `import salus.` on line 1 for Case 1 completion.
            imp_p = root / "src/imp_probe.sal"
            imp_src = "module imp_probe;\nimport salus.\n"
            imp_p.write_text(imp_src, encoding="utf-8")
            imp_uri = imp_p.resolve().as_uri()

            # Fresh broken buffer (never valid -> triggers emit_completions_from_syntax_fallback & fn_has_obvious_phi_impurity)
            broken_p = root / "src/broken.sal"
            broken_src = textwrap.dedent("""\
                module broken;
                struct Clean {
                    v: i32;
                    fn clone(&self) -> Clean { Clean { v: self.v } }
                }
                struct Impure {
                    v: i32;
                    fn clone(&self) -> Impure {
                        io::println(self.v);
                        Impure { v: self.v }
                    }
                }
                struct GenWrap<T> {
                    inner: T;
                    fn clone(&self) -> GenWrap<T> {
                        fn loc_impure() { trace::audit("x"); }
                        match self.inner {
                            _ => {
                                loc_impure();
                                GenWrap { inner: self.inner }
                            }
                        }
                    }
                }
                extern "C" { fn ext_ping(); }
                struct ArrWrap<T> { items: [T; 2]; fn clone(&self) -> ArrWrap<T> { ArrWrap { items: self.items } } }
                struct PairWrap<T> { pair: (T, i32); fn clone(&self) -> PairWrap<T> { PairWrap { pair: self.pair } } }
                struct UnsafeImpure {
                    v: i32;
                    fn clone(&self) -> UnsafeImpure {
                        unsafe { ext_ping(); }
                        UnsafeImpure { v: self.v }
                    }
                }
                struct AssertImpure {
                    c: Cell<i32>;
                    fn clone(&self) -> AssertImpure {
                        self.c.set(1);
                        assert(true);
                        AssertImpure { c: Cell::new(0) }
                    }
                }
                struct PhiRevealImpure {
                    p: Phi<i32>;
                    fn clone(&self) -> PhiRevealImpure {
                        let _ = self.p.reveal("r");
                        PhiRevealImpure { p: Phi::new(0) }
                    }
                }
                concept MyCloner {
                    type Out;
                    fn clone(&self) -> Self::Out;
                }
                struct AssocClone { v: i32; }
                impl MyCloner for AssocClone {
                    type Out = Self;
                    fn clone(&self) -> Self::Out { AssocClone { v: self.v } }
                }
                struct MultiWrap<A, B> {
                    x: A;
                    y: B;
                    fn clone(&self) -> MultiWrap<A, B> { MultiWrap { x: self.x, y: self.y } }
                }
                struct BadRet<T> {
                    x: T;
                    fn clone(&self) -> i32 { 0 }
                }
                struct Holder<T> {
                    cell: T;
                }
                struct FieldImpure {
                    h: Holder<Cell<i32>>;
                    fn helper(&self) -> i32 { self.h.cell.set(1); 0 }
                    fn clone(&self) -> FieldImpure {
                        let _ = self.helper();
                        match 1 {
                            v if v > 0 => FieldImpure { h: Holder { cell: Cell::new(0) } },
                            _ => FieldImpure { h: Holder { cell: Cell::new(0) } },
                        }
                    }
                }
                struct Rec {
                    a: i32;
                    fn ping(&self) -> i32 { self.a }
                }
                export import lib.util as u_broken;
                fn f(
                    v1: Vec<Clean>,
                    v2: Vec<Impure>,
                    a1: [i32; 4],
                    a_own: [String; 2],
                    s1: &[i32],
                    s_ptr: &[*const u8],
                    s_mut: &[&mut i32],
                    s_arr: &[[i32; 2]],
                    s_unit: &[()],
                    s_qty: &[f64[mg]],
                    s_own: &[String],
                    o1: Option<Clean>,
                    r1: Result<i32, str>,
                    p_ok: Phi<Clean>,
                    p_bad: Phi<Impure>,
                    p_gen: Phi<GenWrap<i32>>,
                    p_arr: Phi<ArrWrap<i32>>,
                    p_pair: Phi<PairWrap<i32>>,
                    p_mw: Phi<MultiWrap<Option<[i32; 2]>, (i32, f64)>>,
                    p_br: Phi<BadRet<i32>>,
                    p_fi: Phi<FieldImpure>,
                    p_uns: Phi<UnsafeImpure>,
                    p_ass: Phi<AssertImpure>,
                    p_rev: Phi<PhiRevealImpure>,
                    p_assoc: Phi<AssocClone>,
                    p_ref: &Phi<Clean>,
                    pid: PatientId,
                    c1: Cell<i32>,
                    m1: Mutex<i32>,
                    rw1: RwLock<i32>,
                    at1: AtomicI32,
                    ch1: Channel<i32>,
                    rec: Rec,
                ) {
                    v1.
                    v2.
                    a1.
                    a_own.
                    s1.
                    s_ptr.
                    s_mut.
                    s_arr.
                    s_unit.
                    s_qty.
                    s_own.
                    o1.
                    r1.
                    p_ok.
                    p_bad.
                    p_gen.
                    p_arr.
                    p_pair.
                    p_mw.
                    p_br.
                    p_fi.
                    p_uns.
                    p_ass.
                    p_rev.
                    p_assoc.
                    p_ref.
                    pid.
                    c1.
                    m1.
                    rw1.
                    at1.
                    ch1.
                    rec.
                    u_broken::
                    let broken_syntax = (
                }
            """)
            broken_p.write_text(broken_src, encoding="utf-8")
            broken_uri = broken_p.resolve().as_uri()

            reqs: list[dict] = [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {"rootUri": root.resolve().as_uri(), "capabilities": {}},
                },
                {"jsonrpc": "2.0", "method": "initialized", "params": {}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": main_uri, "languageId": "salus", "version": 1, "text": main_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": imp_uri, "languageId": "salus", "version": 1, "text": imp_src}}},
                {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                 "params": {"textDocument": {"uri": broken_uri, "languageId": "salus", "version": 1, "text": broken_src}}},
            ]
            req_id = 10

            def add_comp(uri: str, line: int, ch: int) -> int:
                nonlocal req_id
                cid = req_id
                req_id += 1
                reqs.append({
                    "jsonrpc": "2.0",
                    "id": cid,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": uri}, "position": {"line": line, "character": ch}},
                })
                return cid

            # 1. Trace attribute completions (#[req("REQ-101")], #[risk_control("RC-202", hazard = "hz")])
            main_lines = main_src.splitlines()
            req_line = next(i for i, l in enumerate(main_lines) if '#[req("REQ-101")]' in l)
            rc_line = next(i for i, l in enumerate(main_lines) if '#[risk_control("RC-202"' in l)
            id_req_attr = add_comp(main_uri, req_line, main_lines[req_line].index("REQ-") + 4)
            add_comp(main_uri, rc_line, main_lines[rc_line].index("RC-") + 3)
            add_comp(main_uri, rc_line, main_lines[rc_line].index("hz") + 1)  # secondary key=value -> no trace completion

            # 2. `import salus.` completion (Case 1)
            id_stdlib_imp = add_comp(imp_uri, 1, len("import salus."))

            # 3. Live semantic dot-completions on main.sal (every member line `let _ = <recv>.<meth>`)
            dot_targets = [
                "mg.", "rg.", "wg.", "v.", "v_sec.", "v_it.", "opt.", "opt_nc.", "res.",
                "arc_it.", "box_it.", "box_nc.", "mtx.", "rw.",
                "phi_v.", "phi_ref.", "phi_it.", "sec.", "pid.", "lc.", "cell.", "atom.", "pt.",
                "num.", "arr.", "arr_own.", "sl.", "sl_own.", "txt.", "it.",
            ]
            id_vec_dot = None
            for idx_l, l in enumerate(main_lines):
                for tok in dot_targets:
                    needle = " " + tok
                    if needle in l:
                        cid = add_comp(main_uri, idx_l, l.index(needle) + len(needle))
                        if tok == "v.":
                            id_vec_dot = cid
                        break

            # 4. Syntax-fallback dot-completions on broken.sal (Case 3 fallback + fn_has_obvious_phi_impurity)
            broken_lines = broken_src.splitlines()
            id_broken_ok = None
            id_broken_bad = None
            for idx_l, l in enumerate(broken_lines):
                s = l.strip()
                if (s.endswith(".") or s.endswith("::")) and len(s) <= 12:
                    cid = add_comp(broken_uri, idx_l, len(l))
                    if s == "p_ok.":
                        id_broken_ok = cid
                    elif s == "p_bad.":
                        id_broken_bad = cid

            # 4b. Definition/Hover on qualified `u::double_it` (hits qualified_ident_at & resolve_imported_module)
            # plus completion on unopened disk_err.sal (hits module_root_for unparsed module-header fallback).
            u_call_line = next(i for i, l in enumerate(main_lines) if "u::double_it" in l)
            u_call_ch = main_lines[u_call_line].index("double_it") + 2
            reqs.append({
                "jsonrpc": "2.0",
                "id": 901,
                "method": "textDocument/definition",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": u_call_line, "character": u_call_ch}},
            })
            reqs.append({
                "jsonrpc": "2.0",
                "id": 902,
                "method": "textDocument/hover",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": u_call_line, "character": u_call_ch}},
            })
            reqs.append({
                "jsonrpc": "2.0",
                "id": 903,
                "method": "textDocument/references",
                "params": {"textDocument": {"uri": main_uri}, "position": {"line": u_call_line, "character": u_call_ch},
                           "context": {"includeDeclaration": True}},
            })
            add_comp(disk_uri, 1, 2)

            # 5. Update main.sal with namespace probes (`ns::`) + broken tail to hit last_good & Case 2 & Case 4
            reqs.append({
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": main_uri, "version": 2},
                    "contentChanges": [{"text": probe_src}],
                },
            })
            probe_lines = probe_src.splitlines()
            id_u_ns = None
            for idx_l, l in enumerate(probe_lines):
                if "let _ns_" in l and "::;" in l:
                    cid = add_comp(main_uri, idx_l, l.index("::;") + 2)
                    if " u::;" in l:
                        id_u_ns = cid
            # Case 4 general completion inside ns_probes
            add_comp(main_uri, len(probe_lines) - 2, 4)
            # Trigger last_good fallback on `qty.` / `ch.` / `sc.` after syntax breakage in didChange v3
            broken_main_v3 = main_src.replace("let _ = qty;", "let _ = qty.").replace("let _ = ch;", "let _ = ch.").replace("sc.spawn(noop());", "sc.").replace("let _ = phi_nc;", "let _ = phi_nc.") + "\nfn broken_eof( {"
            reqs.append({
                "jsonrpc": "2.0",
                "method": "textDocument/didChange",
                "params": {
                    "textDocument": {"uri": main_uri, "version": 3},
                    "contentChanges": [{"text": broken_main_v3}],
                },
            })
            v3_lines = broken_main_v3.splitlines()
            for tok in ("qty.", "ch.", "sc.", "phi_nc."):
                for idx_l, l in enumerate(v3_lines):
                    if tok in l:
                        add_comp(main_uri, idx_l, l.index(tok) + len(tok))
                        break

            reqs.extend([
                {"jsonrpc": "2.0", "id": 999, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ])
            payload = b"".join(self._frame(r) for r in reqs)
            proc = subprocess.run(
                [str(SALUS), "lsp", "--stdio"],
                input=payload,
                capture_output=True,
                timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m for m in self._read_messages(proc.stdout) if "id" in m}

            def labels(cid: int) -> set[str]:
                res = by_id[cid].get("result") or []
                return {item["label"] for item in res}

            self.assertIn("REQ-101", labels(id_req_attr))
            self.assertIn("pool", labels(id_stdlib_imp))
            self.assertIsNotNone(id_vec_dot)
            self.assertIn("push", labels(id_vec_dot))
            self.assertIsNotNone(id_u_ns)
            self.assertIn("double_it", labels(id_u_ns))
            self.assertIsNotNone(id_broken_ok)
            self.assertIn("clone", labels(id_broken_ok))
            self.assertIsNotNone(id_broken_bad)
            self.assertNotIn("clone", labels(id_broken_bad))


class TestMirDebugCoverage(unittest.TestCase):
    def test_terminal_and_editor_bridge_debug_reload_and_interrupted_replay(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-dbg-") as td:
            tmp = Path(td)
            helper_v1 = (
                "module lib;\n"
                "export fn bump(x: i32) -> i32 {\n"
                "    let y: i32 = x + 1;\n"
                "    y\n"
                "}\n"
            )
            helper_v2 = (
                "module lib;\n"
                "export fn bump(x: i32) -> i32 {\n"
                "    let y: i32 = x + 10;\n"
                "    y\n"
                "}\n"
            )
            main_src = (
                "module app;\n"
                "import lib;\n"
                "fn main() {\n"
                "    let atom = AtomicI32::new(1);\n"
                "    let msg = Phi::new(\"secret\");\n"
                "    var total: i32 = 0;\n"
                "    for i in 0..3 {\n"
                "        total = total + lib::bump(i);\n"
                "        atom.store(total);\n"
                "    }\n"
                "    let _ = msg;\n"
                "    io::println(total);\n"
                "}\n"
            )
            helper_p = tmp / "lib.sal"
            main_p = tmp / "main.sal"
            helper_p.write_text(helper_v1, encoding="utf-8")
            main_p.write_text(main_src, encoding="utf-8")

            # 1. Terminal debugger session exercising help/sources/breakpoints/step/next/out/bt/locals/watch/panic/reload/continue
            term_cmds = "\n".join([
                "help",
                "sources",
                "b",
                "b 999",
                "b 9:1",
                "b abc",
                "b 1:3",
                "b 1:3 hit >=2 if x >= 0",
                "b 1:3 hit %2",
                "b 1:3 hit ==1",
                "b 1:3 bogus",
                "b",
                "d 1:3 extra",
                "d 1:3",
                "d 1:3",
                "panic",
                "panic on",
                "panic off",
                "panic bogus",
                "watch",
                "watch missing",
                "unwatch 999",
                "bt",
                "locals",
                "bogus_cmd",
                "reload",
                "b 0:8",
                "s",
                "bt",
                "locals",
                "n",
                "n",
                "watch atom",
                "watch",
                "c",
                "bt",
                "locals",
                "s",
                "o",
                "c",
                "unwatch 1",
                "d 0:8",
                "c",
            ]) + "\n"
            r_term = run_salus("debug", str(main_p), input_text=term_cmds)
            self.assertEqual(r_term.returncode, 0, r_term.stderr)
            self.assertIn("Salus debugger:", r_term.stderr)
            self.assertIn("[program finished]", r_term.stderr)
            self.assertIn("<masked>", r_term.stderr)
            self.assertIn("6\n", r_term.stdout)

            # 2. Terminal debugger panic breakpoint + quit
            panic_p = write_file(tmp, "panic_dbg.sal", "module p;\nfn main() {\n    assert(false);\n}\n")
            r_pan = run_salus("debug", str(panic_p), input_text="panic on\nc\nbt\nq\n")
            self.assertEqual(r_pan.returncode, 0, r_pan.stderr)
            self.assertIn("[panic]", r_pan.stderr)
            self.assertIn("[session ended; program stopped]", r_pan.stderr)

            # 3. Editor bridge (`salus debug --editor`) on linked program with sources/revisions/text/bp/match/stack/watch/reload
            env = dict(os.environ, XDG_STATE_HOME=str(tmp / "state"))
            ch = EditorChannel(["debug", "--editor", str(main_p)], env, binary=SALUS)
            try:
                ready = ch.next()
                self.assertEqual(ready["event"], "ready")
                self.assertEqual(ready.get("linkedSources"), 2)
                self.assertEqual(ready.get("linkedReload"), 1)
                ch.send("sources 1")
                s0 = ch.next()
                s1 = ch.next()
                self.assertEqual((s0["event"], s1["event"]), ("source", "source"))
                ch.send("revisions 1", "text 0")
                t0 = ch.next()
                self.assertEqual(t0["event"], "text")
                ch.send("panic on", "panic off", "bp 1 0:8\th>=1\tc", "bp 2 0:999\th\tc")
                b1 = ch.next()
                b2 = ch.next()
                self.assertEqual(b1["event"], "bound")
                self.assertEqual(b1["problem"], "")
                self.assertEqual(b2["problem"], "line")
                d_v1 = linked_digest([main_p.read_bytes(), helper_p.read_bytes()]).decode()
                ch.send("delbp 2", f"reload {d_v1}", "go")
                rel0 = ch.next()
                self.assertEqual(rel0["event"], "reloaded")
                self.assertEqual(rel0["status"], "unchanged")

                watched = False
                reloaded_v2 = False
                while (ev := ch.next()) is not None:
                    if ev["event"] == "site":
                        ch.send("match")
                        m = ch.next()
                        self.assertEqual(m["event"], "matches")
                        if not watched and ev.get("source") == 0 and ev.get("line", 0) >= 6:
                            ch.send("stack")
                            st = ch.next()
                            self.assertEqual(st["event"], "stack")
                            for loc in st["frames"][0]["locals"]:
                                if loc.get("atomic"):
                                    ch.send(f"watch {loc['atomic']}")
                                    watched = True
                        if not reloaded_v2 and ev.get("source") == 0 and ev.get("line") == 8:
                            helper_p.write_text(helper_v2, encoding="utf-8")
                            d_v2 = linked_digest([main_p.read_bytes(), helper_p.read_bytes()]).decode()
                            ch.send(f"reload {d_v2}")
                            rel1 = ch.next()
                            self.assertEqual(rel1["event"], "reloaded")
                            self.assertEqual(rel1["status"], "applied")
                            reloaded_v2 = True
                        ch.send("go")
                    elif ev["event"] in ("data", "panic"):
                        ch.send("go")
                code, out_b, err_b = ch.wait()
                self.assertEqual(code, 0, err_b.decode("utf-8", errors="replace"))
                self.assertIn(b"33\n", out_b)
            finally:
                ch.dispose()

            # Restore helper_v1 for clean recording/replay check
            helper_p.write_text(helper_v1, encoding="utf-8")

            # 4. Interrupted recording + terminal/silent/editor replay with resume
            rec_path = tmp / "interrupted.salrec"
            single_p = write_file(tmp, "rec_single.sal", """
                module rec_s;
                fn main() {
                    let a: i32 = 10;
                    let b: i32 = a + 5;
                    io::println(b);
                }
            """)
            r_rec = run_salus("debug", "--record", str(rec_path), str(single_p), input_text="s\nq\n", env=env)
            self.assertEqual(r_rec.returncode, 0, r_rec.stderr)
            self.assertTrue(rec_path.is_file())

            # Silent replay of interrupted recording (exercises Silent session)
            r_sil = run_salus("replay", str(rec_path), env=env)
            self.assertEqual(r_sil.returncode, 0, r_sil.stderr)
            self.assertIn("reached the end of the interrupted recording", r_sil.stderr)

            # Terminal replay of interrupted recording with resume
            r_trep = run_salus("replay", str(rec_path), "--debug", input_text="c\nc\nresume\nc\n", env=env)
            self.assertEqual(r_trep.returncode, 0, r_trep.stderr)
            self.assertIn("[resumed]", r_trep.stderr)
            self.assertIn("15\n", r_trep.stdout)

            # Editor replay of interrupted recording with ends 1 + resumes 1 + resume
            ch2 = EditorChannel(["replay", str(rec_path), "--debug", "--editor"], env, binary=SALUS)
            try:
                rdy2 = ch2.next()
                self.assertEqual(rdy2.get("replayEnd"), 1)
                ch2.send("ends 1", "resumes 1", "resumeload 1", "go")
                saw_end = False
                while (ev := ch2.next()) is not None:
                    if ev.get("recordingEnd") == "stop":
                        saw_end = True
                        ch2.send("resume")
                        resumed_ev = ch2.next()
                        self.assertEqual(resumed_ev["event"], "resumed")
                        ch2.send("go")
                    elif ev["event"] in ("site", "panic", "data"):
                        ch2.send("go")
                code2, out2, err2 = ch2.wait()
                self.assertEqual(code2, 0, err2.decode("utf-8", errors="replace"))
                self.assertTrue(saw_end)
                self.assertIn(b"15\n", out2)
            finally:
                ch2.dispose()

            # 5. Single-file (non-linked) terminal & editor debugger covering !linked() branches, compile reload error,
            #    editor panic + data watch events, and Start-interrupted recording replay (conclude_start).
            sf_v1 = (
                "module sf;\n"
                "fn calc(x: i32) -> i32 {\n"
                "    x + 1\n"
                "}\n"
                "fn main() {\n"
                "    let cell = AtomicI32::new(0);\n"
                "    let v: i32 = calc(2);\n"
                "    cell.store(v);\n"
                "    io::println(v);\n"
                "}\n"
            )
            sf_v2 = sf_v1.replace("x + 1", "x + 20")
            sf_bad = "module sf;\nfn calc(x: i32) -> i32 { (\n"
            sf_p = tmp / "sf.sal"
            sf_p.write_text(sf_v1, encoding="utf-8")

            # Single-file terminal debug: b/d/reload/c (exercises !linked() spot/place/rebind)
            r_sf = run_salus("debug", str(sf_p), input_text="b 7\nb\nd 7\nd 7\nb 7\nreload\nc\nbt\nlocals\nc\n")
            self.assertEqual(r_sf.returncode, 0, r_sf.stderr)
            self.assertIn("breakpoints on line 7", r_sf.stderr)
            self.assertIn("deleted the breakpoint on line 7", r_sf.stderr)
            self.assertIn("3\n", r_sf.stdout)

            # Single-file editor debug: data watch event + applied reload + compile-error reload
            ch3 = EditorChannel(["debug", "--editor", str(sf_p)], env, binary=SALUS)
            try:
                rdy3 = ch3.next()
                self.assertTrue(rdy3.get("hotReload"))
                ch3.send("go")
                saw_data = False
                did_bad_reload = False
                did_good_reload = False
                while (ev := ch3.next()) is not None:
                    if ev["event"] == "site":
                        if not did_bad_reload and ev.get("line") == 7:
                            sf_p.write_text(sf_bad, encoding="utf-8")
                            ch3.send("reload " + hashlib.sha256(sf_bad.encode()).hexdigest())
                            rb = ch3.next()
                            self.assertEqual(rb["status"], "compile")
                            did_bad_reload = True
                            sf_p.write_text(sf_v2, encoding="utf-8")
                            ch3.send("reload " + hashlib.sha256(sf_v2.encode()).hexdigest())
                            rg = ch3.next()
                            self.assertEqual(rg["status"], "applied")
                            did_good_reload = True
                            ch3.send("stack")
                            st3 = ch3.next()
                            for loc in st3["frames"][0]["locals"]:
                                if loc.get("atomic"):
                                    ch3.send(f"watch {loc['atomic']}")
                        ch3.send("go")
                    elif ev["event"] == "data":
                        saw_data = True
                        ch3.send("go")
                c3, o3, e3 = ch3.wait()
                self.assertEqual(c3, 0, e3.decode("utf-8", errors="replace"))
                self.assertTrue(did_bad_reload and did_good_reload and saw_data)
                self.assertIn(b"22\n", o3)
            finally:
                ch3.dispose()

            # Editor debug hitting panic breakpoint + Start-interrupted recording (conclude_start)
            ch4 = EditorChannel(["debug", "--editor", str(panic_p)], env, binary=SALUS)
            try:
                ch4.next()
                ch4.send("panic on", "go")
                saw_panic = False
                while (ev := ch4.next()) is not None:
                    if ev["event"] == "panic":
                        saw_panic = True
                        ch4.send("stack")
                        _ = ch4.next()
                        ch4.send("go")
                    elif ev["event"] == "site":
                        ch4.send("go")
                c4, _, _ = ch4.wait()
                self.assertEqual(c4, 1)
                self.assertTrue(saw_panic)
            finally:
                ch4.dispose()

            # Start-interrupted recording (quit at initial launch prompt before program starts)
            rec_start = tmp / "start_end.salrec"
            r_rs = run_salus("debug", "--record", str(rec_start), str(single_p), input_text="q\n", env=env)
            self.assertEqual(r_rs.returncode, 0, r_rs.stderr)
            r_rs_sil = run_salus("replay", str(rec_start), env=env)
            self.assertEqual(r_rs_sil.returncode, 0, r_rs_sil.stderr)
            self.assertIn("before the program started", r_rs_sil.stderr)
            r_rs_term = run_salus("replay", str(rec_start), "--debug", input_text="c\nresume\nc\n", env=env)
            self.assertEqual(r_rs_term.returncode, 0, r_rs_term.stderr)
            self.assertIn("15\n", r_rs_term.stdout)
            ch5 = EditorChannel(["replay", str(rec_start), "--debug", "--editor"], env, binary=SALUS)
            try:
                ch5.next()
                ch5.send("ends 1", "resumes 1", "go")
                end_ev = ch5.next()
                self.assertEqual(end_ev["event"], "recordingEnd")
                self.assertEqual(end_ev["at"], "start")
                ch5.send("resume")
                self.assertEqual(ch5.next()["event"], "resumed")
                ch5.send("go")
                ch5.drive()
                c5, o5, e5 = ch5.wait()
                self.assertEqual(c5, 0, e5.decode("utf-8", errors="replace"))
                self.assertIn(b"15\n", o5)
            finally:
                ch5.dispose()


class TestReplAndMirReplCoverage(unittest.TestCase):
    def test_mir_ast_and_native_repl_commands_types_and_error_paths(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-p4-repl-") as td:
            tmp = Path(td)
            mod_p = write_file(tmp, "repl_cov.sal", """
                module p4.repl_cov;
                struct Boxed {
                    v: i32;
                    ~Boxed() { io::println(self.v); }
                }
                struct Bomb {
                    ~Bomb() { assert(false); }
                }
                export fn step(x: i32) -> i32 { inner(x) + 1 }
                export fn inner(x: i32) -> i32 { x * 2 }
                export fn get_phi() -> Phi<i32> { Phi::new(7) }
            """)
            mod_v2 = """
                module p4.repl_cov;
                struct Boxed {
                    v: i32;
                    ~Boxed() { io::println(self.v); }
                }
                struct Bomb {
                    ~Bomb() { assert(false); }
                }
                export fn step(x: i32) -> i32 { inner(x) + 10 }
                export fn inner(x: i32) -> i32 { x * 2 }
                export fn get_phi() -> Phi<i32> { Phi::new(7) }
            """

            # 1. Default MIR REPL: all commands, value formatters, CellRef across cells, var reassignment, multiline, errors
            mir_cmds = "\n".join([
                ":help",
                ":bogus",
                ":own missing_var",
                ":trace on",
                ":trace off",
                ":type 1 + 2",
                "let c = Cell::new(10)",
                "c.set(25)",
                "c.get()",
                "var b = Boxed { v: 111 }",
                "b = Boxed { v: 222 }",
                ":own b",
                "let s = Secret::new(\"pw\")",
                "s",
                "let p = PatientId::new(\"MRN-1\")",
                "p",
                'loinc!("2345-7")',
                "'Z'",
                "task::Priority::High",
                "RoundingMode::HalfUp",
                "100[mg]",
                "1.5",
                "true",
                "1..4",
                "Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm])",
                "Affine::<Lps, Ras>::flip_xy()",
                "get_phi()",
                ":{",
                "let ml = 40 + 2",
                ":}",
                "ml",
                "assert(false)",
                ":load " + str(tmp / "missing.sal"),
                ":load " + str(mod_p),
                ":reset",
                ":quit",
            ]) + "\n"
            r_mir = run_salus("repl", str(mod_p), input_text=mir_cmds)
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            for token in ("25\n", "111\n", "<secret>\n", "<masked>\n", "'Z'\n",
                          "task::Priority::High\n", "RoundingMode::HalfUp\n", "100 mg\n",
                          "1.5\n", "true\n", "1..4\n", "42\n", "222\n"):
                self.assertIn(token, r_mir.stdout, f"missing {token!r} in stdout:\n{r_mir.stdout}")
            self.assertIn("[E_RUNTIME]", r_mir.stderr)

            # Unterminated multiline cell + destructor panic on close
            r_bomb = run_salus("repl", str(mod_p), input_text="let _b = Bomb {}\n:{\n1 + 2\n")
            self.assertEqual(r_bomb.returncode, 1)
            self.assertIn("unterminated multiline cell discarded", r_bomb.stderr)
            self.assertIn("[E_RUNTIME]", r_bomb.stderr)

            # Interactive PTY check covering interactive prompts & confirmation lines
            m_fd, s_fd = pty.openpty()
            try:
                proc = subprocess.Popen(
                    [str(SALUS), "repl"],
                    stdin=s_fd,
                    stdout=s_fd,
                    stderr=s_fd,
                    close_fds=True,
                )
                os.close(s_fd)
                s_fd = -1
                time.sleep(0.05)
                os.write(m_fd, b":trace on\n:trace off\n:reset\n:quit\n")
                chunks: list[bytes] = []
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline:
                    rd, _, _ = select.select([m_fd], [], [], 0.1)
                    if rd:
                        try:
                            data = os.read(m_fd, 4096)
                            if not data:
                                break
                            chunks.append(data)
                        except OSError:
                            break
                    if proc.poll() is not None and not rd:
                        break
                proc.wait(timeout=5)
                self.assertEqual(proc.returncode, 0)
                pty_out = b"".join(chunks).decode("utf-8", errors="replace")
                self.assertIn("Salus REPL.", pty_out)
                self.assertIn("Task tracing enabled.", pty_out)
                self.assertIn("Bindings cleared.", pty_out)
            finally:
                if s_fd >= 0:
                    os.close(s_fd)
                os.close(m_fd)

            # 2. Explicit AST REPL + CLI error options
            r_ast = run_salus("repl", "--engine", "ast", input_text="let x = 3\nx + 4\n:quit\n")
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertIn("7\n", r_ast.stdout)
            self.assertEqual(run_salus("repl", "--input", str(tmp / "no_input")).returncode, 2)
            self.assertEqual(run_salus("repl", str(tmp / "no_module.sal")).returncode, 2)

            # 3. Native REPL commands (:help, :type, :own, :break/:breaks/:clear, paused :help/:reload/:continue/:cancel, :reset, :load)
            nat_cmds = "\n".join([
                ":help",
                ":bogus",
                ":breaks",
                ":break inner",
                ":breaks",
                ":clear inner",
                ":clear inner",
                ":clear",
                ":break inner",
                ":type step(3)",
                "let k = 5",
                ":own k",
                "step(k)",
                ":help",
                ":reload",
                ":continue",
                "step(k)",
                ":cancel",
                ":reset",
                ":load " + str(mod_p),
                ":quit",
            ]) + "\n"
            r_nat = run_salus("repl", "--engine", "native", str(mod_p), input_text=nat_cmds)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertIn("11\n", r_nat.stdout)
            self.assertIn("Paused before native call:", r_nat.stderr)
            self.assertIn("Native call cancelled.", r_nat.stderr)

            # Exercise native :reload with changed body
            write_file(tmp, "repl_cov.sal", mod_v2)
            r_nat2 = run_salus("repl", "--engine", "native", str(mod_p),
                               input_text=":reload\nstep(5)\n:quit\n")
            self.assertEqual(r_nat2.returncode, 0, r_nat2.stderr)
            self.assertIn("20\n", r_nat2.stdout)

            # 4. Multi-file .salproj native REPL covering all native value displays, :type non-direct/errors,
            #    associated & qualified breakpoints, private rejection, reload rejections, and panic/double-panic.
            proj_dir = tmp / "nat_proj"
            proj_dir.mkdir()
            write_file(proj_dir, "proj.salproj", 'entry "entry.sal";\n')
            lib_p = write_file(proj_dir, "helper.sal", """
                module helper;
                export struct Pair {
                    export a: i32;
                    export fn sum(&self) -> i32 { self.a + 1 }
                    export fn make(v: i32) -> Pair { Pair { a: v } }
                }
                fn secret_fn() -> i32 { 9 }
                export fn pub_fn(x: i32) -> i32 { x + secret_fn() }
            """)
            entry_p = write_file(proj_dir, "entry.sal", """
                module entry;
                import helper;
                struct Guard {
                    id: i32;
                    ~Guard() { io::println(self.id); }
                }
                struct BadDrop {
                    ~BadDrop() { assert(false); }
                }
                export fn call_pub(x: i32) -> i32 { helper::pub_fn(x) }
                export fn make_guard(id: i32) -> Guard { Guard { id } }
                export fn blow_up() -> i32 {
                    let _g = Guard { id: 77 };
                    assert(false);
                    0
                }
                export fn double_blow() -> i32 {
                    let _b = BadDrop {};
                    assert(false);
                    0
                }
            """)
            proj_cmds = "\n".join([
                ":break helper::pub_fn",
                ":break helper::secret_fn",
                ":break helper::Pair::make",
                ":break missing_fn",
                ":breaks",
                ":clear helper::pub_fn",
                ":clear helper::Pair::make",
                ":type 1 + 2",
                ":type 1..4",
                "let k = 2",
                "let bad_own = make_guard(1)",
                "Cell::new(1)",
                "k == 2",
                "1.5",
                "100[mg]",
                '"hello"',
                "Phi::new(9)",
                'Secret::new("k")',
                'PatientId::new("P-1")',
                "Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm])",
                "Affine::<Lps, Ras>::flip_xy()",
                "[1, 2]",
                "make_guard(5)",
                "call_pub(3)",
                "blow_up()",
                ":load " + str(proj_dir / "missing.salproj"),
                ":load " + str(proj_dir / "missing.sal"),
                ":quit",
            ]) + "\n"
            r_np = run_salus("repl", "--engine", "native", str(proj_dir / "proj.salproj"), input_text=proj_cmds)
            self.assertEqual(r_np.returncode, 0, r_np.stderr)
            for tok in ("true\n", "1.5\n", "100 mg\n", "<masked>\n", "<secret>\n",
                        "Point3<Lps>(1 mm, 2 mm, 3 mm)\n", "Affine<Lps,Ras>::flip_xy\n",
                        "<[i32; 2]>\n", "<Guard>\n", "5\n", "12\n", "77\n"):
                self.assertIn(tok, r_np.stdout, f"missing {tok!r} in native stdout:\n{r_np.stdout}")
            self.assertIn("E_MODULE_PRIVATE", r_np.stderr)

            # Native double-panic during unwinding returns exit 1 with double panic diagnostic
            r_dp = run_salus("repl", "--engine", "native", str(proj_dir / "proj.salproj"),
                             input_text="double_blow()\n:quit\n")
            self.assertEqual(r_dp.returncode, 1)
            self.assertIn("double panic while unwinding", r_dp.stderr)

            # Native reload rejection paths (syntax error & interface change)
            bad_lib = lib_p.read_text(encoding="utf-8") + "\nfn broken( {\n"
            iface_lib = lib_p.read_text(encoding="utf-8").replace("pub_fn(x: i32) -> i32", "pub_fn(x: i32, y: i32) -> i32")
            r_nr = run_salus("repl", "--engine", "native", str(entry_p), input_text=":reload\n:quit\n")
            self.assertEqual(r_nr.returncode, 0, r_nr.stderr)
            # Interactive PTY native REPL with reload failure (syntax error & interface change)
            lib_orig = lib_p.read_text(encoding="utf-8")
            m2, s2 = pty.openpty()
            try:
                p2 = subprocess.Popen(
                    [str(SALUS), "repl", "--engine", "native", str(entry_p)],
                    stdin=s2, stdout=s2, stderr=s2, close_fds=True,
                )
                os.close(s2)
                s2 = -1
                time.sleep(0.15)
                lib_p.write_text(bad_lib, encoding="utf-8")
                os.write(m2, b":reload\n")
                time.sleep(0.15)
                lib_p.write_text(iface_lib, encoding="utf-8")
                os.write(m2, b":reload\n:quit\n")
                out_chunks: list[bytes] = []
                dl = time.monotonic() + 10.0
                while time.monotonic() < dl:
                    rd, _, _ = select.select([m2], [], [], 0.1)
                    if rd:
                        try:
                            data = os.read(m2, 4096)
                            if not data:
                                break
                            out_chunks.append(data)
                        except OSError:
                            break
                    if p2.poll() is not None and not rd:
                        break
                p2.wait(timeout=10)
                self.assertEqual(p2.returncode, 0)
                nat_pty = b"".join(out_chunks).decode("utf-8", errors="replace")
                self.assertIn("previous native module kept", nat_pty)
                self.assertIn("module interface changed", nat_pty)
            finally:
                lib_p.write_text(lib_orig, encoding="utf-8")
                if s2 >= 0:
                    os.close(s2)
                os.close(m2)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
