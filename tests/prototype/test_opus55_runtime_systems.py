"""Track O3 tests: M-9..M-13, L-7, L-10, L-12..L-13 runtime and systems stdlib hardening."""
from __future__ import annotations

import hashlib
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class Opus55RuntimeSystemsTests(unittest.TestCase):
    def assert_three_engines(self, src_text: str, expected_out: str, cwd: Path | None = None) -> None:
        with tempfile.TemporaryDirectory() as td:
            work = cwd or Path(td)
            src = work / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src)],
                        cwd=work,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected_out)

    def test_m9_l7_json_native_array_len_num_str_and_duplicate_key_rejection(self) -> None:
        src = (
            "module demo.json_hard;\n"
            "import salus.json;\n"
            "fn main() {\n"
            "    // M-9: single-pass native array_len (nested and root)\n"
            "    io::println(json::array_len(\"{\\\"items\\\":[1,2,3,4]}\", \"items\"));\n"
            "    io::println(json::array_len(\"[10,20,30]\", \"\"));\n"
            "    // L-7: decimal number extraction\n"
            "    io::println(json::try_get_num_str(\"{\\\"val\\\":98.6}\", \"val\").unwrap_or(\"none\"));\n"
            "    // L-7: duplicate object keys rejected\n"
            "    io::println(json::is_valid(\"{\\\"a\\\":1,\\\"a\\\":2}\"));\n"
            "    io::println(json::is_valid(\"{\\\"a\\\":1,\\\"b\\\":2}\"));\n"
            "}\n"
        )
        self.assert_three_engines(src, "4\n3\n98.6\nfalse\ntrue\n")

    def test_m10_l10_fs_checked_read_0600_mode_and_path_consistency(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            target = d / "secret.txt"
            src_text = (
                "module demo.fs_hard;\n"
                "import salus.fs;\n"
                "import salus.path;\n"
                "fn main() {\n"
                f"    let p = \"{target.as_posix()}\";\n"
                "    io::println(fs::try_read_text(p, 64).is_err());\n"
                "    let _ = fs::write_text(p, \"hello-phi\");\n"
                "    io::println(fs::try_read_text(p, 64).unwrap_or(\"err\"));\n"
                "    io::println(fs::try_read_text(p, 4).is_err());\n"
                "    io::println(fs::try_read_text_auto(p).unwrap_or(\"err\"));\n"
                "    // L-10: unified fs::basename and path::basename, plus path::stem(\"a.\")\n"
                "    io::println(fs::basename(\"a/b/\") == path::basename(\"a/b/\"));\n"
                "    io::println(path::stem(\"a.\"));\n"
                "    io::println(path::extension(\"a.\"));\n"
                "}\n"
            )
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    target.unlink(missing_ok=True)
                    src = d / "app.sal"
                    src.write_text(src_text, encoding="utf-8")
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src)],
                        cwd=d,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, "true\nhello-phi\ntrue\nhello-phi\ntrue\na.\n\n")
            if os.name == "posix":
                self.assertEqual(target.stat().st_mode & 0o777, 0o600)

            # N-M6: file::append must also create files with 0600, and bytes::is_valid_utf8 works
            app_target = Path(td) / "appended.log"
            app_src = Path(td) / "app_test.sal"
            app_src.write_text(
                "module demo.app_perm;\n"
                "fn main() {\n"
                f"    let p = \"{app_target.as_posix()}\";\n"
                "    let b = bytes::from_text(\"line1\\n\", 16);\n"
                "    io::println(file::append(p, b) == 6);\n"
                "    io::println(bytes::is_valid_utf8(b));\n"
                "    bytes::drop(b);\n"
                "    let bad = bytes::new(4);\n"
                "    bytes::push(bad, 255);\n"
                "    io::println(bytes::is_valid_utf8(bad));\n"
                "    bytes::drop(bad);\n"
                "}\n",
                encoding="utf-8",
            )
            for engine in ENGINES:
                if app_target.exists():
                    app_target.unlink()
                with self.subTest(engine=engine, case="append_0600"):
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(app_src)],
                        cwd=td,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, "true\n1\n0\n")
                    if os.name == "posix":
                        self.assertEqual(app_target.stat().st_mode & 0o777, 0o600)

    def test_m11_m12_l12_framing_mllp_and_crypto_keyed_blake2b(self) -> None:
        mllp_src = (
            "module demo.framing_mllp;\n"
            "import salus.framing;\n"
            "fn main() {\n"
            "    let wrapped = framing::mllp_wrap_str(\"MSH|^~\\\\&|A|B\").unwrap_or(\"\");\n"
            "    io::println(framing::mllp_unwrap_str(wrapped).unwrap_or(\"bad\"));\n"
            "    io::println(framing::mllp_unwrap_str(\"bad\").is_err());\n"
            "}\n"
        )
        self.assert_three_engines(mllp_src, "MSH|^~\\&|A|B\ntrue\n")

        with tempfile.TemporaryDirectory() as td:
            csrc = Path(td) / "crypto_keyed.sal"
            csrc.write_text(
                "module demo.crypto_keyed;\n"
                "import salus.crypto;\n"
                "fn main() {\n"
                "    let k1 = crypto::keyed_blake2b_hex(\"secret-key\", \"payload\");\n"
                "    let k2 = crypto::hmac_blake2b_hex(\"secret-key\", \"payload\");\n"
                "    io::println(k1);\n"
                "    io::println(k1 == k2);\n"
                "}\n",
                encoding="utf-8",
            )
            expected_mac = hashlib.blake2b(b"payload", key=b"secret-key", digest_size=32).hexdigest()
            res = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(csrc)],
                cwd=td,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, f"{expected_mac}\ntrue\n")

    def test_o6_nm5_nul_guards_and_nm6_fs_try_read_no_panic(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            latin1_path = d / "latin1.hl7"
            latin1_path.write_bytes(b"MSH|\xff\xfe|bad-utf8")
            small_path = d / "small.txt"
            small_path.write_text("ok-text", encoding="utf-8")

            fs_src = (
                "module demo.o6_fs;\n"
                "import salus.fs;\n"
                "fn main() {\n"
                f"    let r_bad = fs::try_read_text(\"{latin1_path.as_posix()}\", 64);\n"
                "    match r_bad {\n"
                "        Ok(_) => io::println(\"unexpected-ok\"),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                f"    let r_big_limit = fs::try_read_text(\"{small_path.as_posix()}\", 20000000);\n"
                "    io::println(r_big_limit.unwrap_or(\"err\"));\n"
                "    // R3-L5: legacy fs::read_text never panics on non-UTF-8 or >16MiB max_bytes\n"
                f"    io::println(text::byte_len(fs::read_text(\"{latin1_path.as_posix()}\", 64)));\n"
                f"    io::println(fs::read_text(\"{small_path.as_posix()}\", 20000000));\n"
                "}\n"
            )
            self.assert_three_engines(fs_src, "E_FS_UTF8\nok-text\n0\nok-text\n")

            nul_src = d / "nul_guards.sal"
            nul_src.write_text(
                "module demo.o6_nul;\n"
                "import salus.dicom;\n"
                "import salus.tls;\n"
                "import salus.http;\n"
                "import salus.db;\n"
                "import salus.log as slog;\n"
                "import salus.audit;\n"
                "import salus.framing;\n"
                "fn main() {\n"
                "    let bad = \"abc\\u{0000}def\";\n"
                "    io::println(dicom::write_part10(1, bad));\n"
                "    io::println(tls::write_str(1, bad, 100));\n"
                "    io::println(http::request(\"GET\", bad, 80, \"/\", \"\", \"\", 100));\n"
                "    io::println(http::err_nul() != -7 && tls::err_nul() == -10);\n"
                "    // N8-M1: HTTP request-splitting / CTL / whitespace / >300000ms rejected in http.sal wrapper\n"
                "    io::println(http::request(\"GET\", \"127.0.0.1\", 80, \"/a HTTP/1.1\\r\\nX-Inj: 1\", \"\", \"\", 1000));\n"
                "    io::println(http::request(\"GET\\r\\nX\", \"127.0.0.1\", 80, \"/\", \"\", \"\", 1000));\n"
                "    io::println(http::request(\"GET\", \"127.0.0.1\", 80, \"/\", \"text/plain\\r\\nX: 1\", \"\", 1000));\n"
                "    io::println(http::request(\"GET\", \"127.0.0.1\", 80, \"/\", \"\", \"\", 300001));\n"
                "    io::println(http::https_request(\"GET\", \"127.0.0.1\", 443, \"/a HTTP/1.1\\r\\nX: 1\", \"\", \"\", \"ca.pem\", \"\", \"\", 1000));\n"
                "    io::println(http::send_tls_response(1, 200, \"text/plain\\r\\nX: 1\", \"ok\", 1000));\n"
                "    io::println(db::open_wal(bad));\n"
                "    io::println(db::journal_append(1, bad, \"p\", 1));\n"
                "    io::println(slog::open(bad));\n"
                "    io::println(audit::open(bad));\n"
                "    let fb = framing::new_buf(64);\n"
                "    io::println(framing::mllp_encode(fb, bad));\n"
                "    io::println(framing::dicom_pdu_encode(fb, 1, bad));\n"
                "    let _ = framing::free_buf(fb);\n"
                "    // N4-M2 & N5-L6: bidirectional counter_inc overflow must return SALUS_OBS_ERR_INVALID (-1)\n"
                "    io::println(slog::counter_inc(\"ovf_test\", 9223372036854775807));\n"
                "    io::println(slog::counter_inc(\"ovf_test\", 1));\n"
                "    let min64: i64 = -9223372036854775807 - 1;\n"
                "    io::println(slog::counter_inc(\"ovf_neg\", min64));\n"
                "    io::println(slog::counter_inc(\"ovf_neg\", -1));\n"
                "    // N5-L5: try_counter_get distinguishes NUL name (None) from valid value\n"
                "    io::println(slog::try_counter_get(bad).is_none());\n"
                "    // N5-M1: FrameBuf RAII encode_mllp / encode_dicom_pdu return Ok(frame_len) and round-trip\n"
                "    match framing::new_buf_raii(64) {\n"
                "        Ok(rfb_in) => {\n"
                "            var rfb = rfb_in;\n"
                "            io::println(rfb.encode_mllp(\"MSH|A\").unwrap_or(-1));\n"
                "            io::println(rfb.decode_mllp().unwrap_or(\"bad\"));\n"
                "            io::println(rfb.encode_mllp(bad).is_err());\n"
                "            io::println(rfb.encode_dicom_pdu(1, \"ABCD\").unwrap_or(-1));\n"
                "            io::println(rfb.encode_dicom_pdu(99, \"ABCD\").is_err());\n"
                "            io::println(rfb.encode_dicom_pdu(1, bad).is_err());\n"
                "        },\n"
                "        Err(_) => io::println(\"fb-err\"),\n"
                "    }\n"
                "}\n",
                encoding="utf-8",
            )
            res = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(nul_src)],
                cwd=d,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout,
                "-7\n-10\n-10\ntrue\n-1\n-1\n-1\n-1\n-1\n-1\n-7\n-7\n-7\n-7\n-7\n-7\n0\n-1\n0\n-1\ntrue\n8\nMSH|A\ntrue\n10\ntrue\ntrue\n",
            )

            # N5-L3: non-canonical audit numeric field ("01|...") must fail verify_chain
            audit_log = d / "audit_n5.log"
            audit_src = d / "audit_n5.sal"
            audit_src.write_text(
                "module demo.n5_audit;\n"
                "import salus.audit;\n"
                "fn main() {\n"
                f"    let p = \"{audit_log.as_posix()}\";\n"
                "    let h = audit::open(p);\n"
                "    let _ = audit::append(h, \"svc\", \"READ\", \"P1\", 1000);\n"
                "    let _ = audit::close(h);\n"
                "    io::println(audit::verify_chain(p));\n"
                "}\n",
                encoding="utf-8",
            )
            ra = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(audit_src)],
                cwd=d,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(ra.returncode, 0, ra.stderr)
            self.assertEqual(ra.stdout, "0\n")
            orig = audit_log.read_text(encoding="utf-8")
            audit_log.write_text("0" + orig, encoding="utf-8")
            verify_src = d / "audit_n5_verify.sal"
            verify_src.write_text(
                "module demo.n5_audit_v;\n"
                "import salus.audit;\n"
                "fn main() {\n"
                f"    io::println(audit::verify_chain(\"{audit_log.as_posix()}\"));\n"
                "}\n",
                encoding="utf-8",
            )
            rv = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(verify_src)],
                cwd=d,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(rv.returncode, 0, rv.stderr)
            self.assertNotEqual(rv.stdout.strip(), "0")

            # N6-L3: AuditLog / OpLog RAII open_raii + NUL -7 consistency + counter_get("") == 0
            raii_audit = d / "raii_audit.log"
            raii_ops = d / "raii_ops.log"
            raii_src = d / "raii_obs.sal"
            raii_src.write_text(
                "module demo.n6_raii;\n"
                "import salus.audit;\n"
                "import salus.log as slog;\n"
                "fn main() {\n"
                "    let bad = \"x\\u{0000}y\";\n"
                "    match audit::open_raii(bad) {\n"
                "        Ok(_) => io::println(0),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                "    match slog::open_raii(bad) {\n"
                "        Ok(_) => io::println(0),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                f"    match audit::open_raii(\"{raii_audit.as_posix()}\") {{\n"
                "        Ok(al_in) => {\n"
                "            var al = al_in;\n"
                "            io::println(al.append(\"svc\", \"READ\", \"P1\", 1000).is_ok());\n"
                "        },\n"
                "        Err(_) => io::println(false),\n"
                "    }\n"
                f"    match slog::open_raii(\"{raii_ops.as_posix()}\") {{\n"
                "        Ok(ol_in) => {\n"
                "            var ol = ol_in;\n"
                "            io::println(ol.write(slog::level_info(), \"gw\", \"ok\").is_ok());\n"
                "            match ol.write(slog::level_info(), \"gw\", bad) {\n"
                "                Ok(_) => io::println(0),\n"
                "                Err(e) => io::println(e.code),\n"
                "            }\n"
                "        },\n"
                "        Err(_) => io::println(false),\n"
                "    }\n"
                "    io::println(slog::counter_get(\"\"));\n"
                "}\n",
                encoding="utf-8",
            )
            rr = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(raii_src)],
                cwd=d,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(rr.returncode, 0, rr.stderr)
            self.assertEqual(rr.stdout, "-7\n-7\ntrue\ntrue\n-7\n0\n")


if __name__ == "__main__":
    unittest.main()
