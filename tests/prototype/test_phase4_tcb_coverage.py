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


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
