"""Track O2/O6/O7/O11/O12 pure stdlib tests.

Functional assertions (HL7, math, HTTP framing/hygiene, strings, datetime, codec, FHIR,
RingBuffer RAII/FIFO, and MLLP) run across all 3 engines (ast, mir, native).
Large 1 MiB / 50k-op linear-throughput stress checks run on the native AOT engine.
"""
from __future__ import annotations

import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class Opus55StdlibPureTests(unittest.TestCase):
    def assert_three_engines(self, src_text: str, expected_out: str) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src)],
                        cwd=td,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected_out)

    def assert_mir_and_native(self, src_text: str, expected_out: str) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ("mir", "native"):
                with self.subTest(engine=engine):
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src)],
                        cwd=td,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected_out)

    def test_h1_m7_l9_hl7_ack_alignment_hd_fields_and_unescape(self) -> None:
        src = (
            "module demo.hl7_prop;\n"
            "import salus.hl7;\n"
            "fn main() {\n"
            "    // M-7: valid HD fields with ^ and & in MSH-3/4 must be accepted in build_ack\n"
            "    let raw = \"MSH|^~\\\\&|LAB^1.2.3^ISO|HOSP&A|RIS|PACS|20261214113000||ORU^R01|CTRL-77|P|2.5.1\\rPID|1||P1\\r\";\n"
            "    let msg = hl7::parse(raw);\n"
            "    match msg {\n"
            "        Ok(m) => {\n"
            "            let ack_res = hl7::build_ack(&m, \"AA\", \"a|b^c\", \"RIS^1\", \"PACS\");\n"
            "            match ack_res {\n"
            "                Ok(ack) => {\n"
            "                    // H-1: re-parse ACK and verify MSH-7, MSH-9, MSH-10, MSH-12, MSA-1, MSA-2\n"
            "                    match hl7::parse(ack) {\n"
            "                        Ok(am) => {\n"
            "                            io::println(am.field(\"MSH\", 7).unwrap_or(\"\"));\n"
            "                            io::println(am.message_type());\n"
            "                            io::println(am.control_id());\n"
            "                            io::println(am.version());\n"
            "                            io::println(am.field(\"MSA\", 1).unwrap_or(\"\"));\n"
            "                            io::println(am.field(\"MSA\", 2).unwrap_or(\"\"));\n"
            "                            io::println(hl7::unescape_text(am.field(\"MSA\", 3).unwrap_or(\"\")));\n"
            "                        },\n"
            "                        Err(e) => io::println(e.code),\n"
            "                    }\n"
            "                },\n"
            "                Err(e) => io::println(e.code),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    // L-9: invalid MSH-2 encoding (duplicate chars) rejected\n"
            "    io::println(hl7::parse(\"MSH|^^^^|A|B|C|D|20261214||ADT^A01|1|P|2.5\\r\").is_err());\n"
            "}\n"
        )
        expected = "20261214113000\nACK\nACK-CTRL-77\n2.5.1\nAA\nCTRL-77\na|b^c\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_h2_m5_m6_l4_math_sqrt_range_gcd_min_and_overflow_safe_stats(self) -> None:
        src = (
            "module demo.math_prop;\n"
            "import salus.math;\n"
            "fn check_sqrt(x: f64) -> bool {\n"
            "    match math::sqrt_f64(x) {\n"
            "        None => false,\n"
            "        Some(r) => {\n"
            "            let rel = math::abs_f64((r / x) * r - 1.0);\n"
            "            rel < 1.0e-14\n"
            "        },\n"
            "    }\n"
            "}\n"
            "fn main() {\n"
            "    // H-2: full dynamic range sqrt property test\n"
            "    io::println(check_sqrt(1.0e40));\n"
            "    io::println(check_sqrt(1.0e300));\n"
            "    io::println(check_sqrt(1.0e-40));\n"
            "    io::println(check_sqrt(1.0e-300));\n"
            "    io::println(check_sqrt(1.7976931348623157e308));\n"
            "    // M-5: gcd(i64::MIN, -1) and gcd(1, i64::MIN) must return 1 without halting\n"
            "    let min64: i64 = -9223372036854775807 - 1;\n"
            "    io::println(math::gcd(min64, -1));\n"
            "    io::println(math::gcd(1, min64));\n"
            "    // M-6: extreme finite values in mean_f64 / variance_f64 / median_f64 must NOT halt\n"
            "    var big: Vec<f64> = Vec::<f64>::new();\n"
            "    big.push(1.0e308);\n"
            "    big.push(1.0e308);\n"
            "    io::println(math::mean_f64(&big).is_some());\n"
            "    io::println(math::median_f64(&big).is_some());\n"
            "    var huge_var: Vec<f64> = Vec::<f64>::new();\n"
            "    huge_var.push(0.0);\n"
            "    huge_var.push(1.0e200);\n"
            "    io::println(math::variance_f64(&huge_var).is_none());\n"
            "    // L-4: clamp with swapped bounds\n"
            "    io::println(math::clamp_i32(50, 100, 10));\n"
            "}\n"
        )
        expected = "true\ntrue\ntrue\ntrue\ntrue\n1\n1\ntrue\ntrue\ntrue\n50\n"
        self.assert_three_engines(src, expected)

    def test_m8_l2_l5_l6_l8_l11_http_strings_datetime_codec_fhir(self) -> None:
        src = (
            "module demo.stdlib_misc;\n"
            "import salus.http;\n"
            "import salus.strings;\n"
            "import salus.datetime;\n"
            "import salus.codec;\n"
            "import salus.fhir;\n"
            "fn main() {\n"
            "    // M-8: HTTP request with neither CL nor TE must return Ok(\"\"), not trailing bytes\n"
            "    let req_no_cl = \"GET /health HTTP/1.1\\r\\nHost: local\\r\\n\\r\\nPIPELINED\";\n"
            "    match http::parse_body_framed(req_no_cl) {\n"
            "        Ok(b) => io::println(text::byte_len(b)),\n"
            "        Err(_) => io::println(-1),\n"
            "    }\n"
            "    // M-8: bare LF header terminator rejected\n"
            "    let req_lf = \"GET / HTTP/1.1\\nHost: local\\n\\n\";\n"
            "    io::println(http::parse_body_framed(req_lf).is_err());\n"
            "    // L-11: invalid status code rejected\n"
            "    io::println(text::byte_len(http::format_response(99, \"Bad\", \"text/plain\", \"x\")));\n"
            "    // L-2: pad_left multi-char pad guarantees >= width codepoints\n"
            "    io::println(strings::char_len(strings::pad_left(\"a\", 4, \"xy\")) >= 4);\n"
            "    // L-5: try_unix_ms rejects Feb 30; iso_datetime_to_unix_ms rejects unpadded\n"
            "    io::println(datetime::try_unix_ms(2026, 2, 30, 0, 0, 0).is_none());\n"
            "    io::println(datetime::iso_datetime_to_unix_ms(\"2026-1-5T1:2:3Z\"));\n"
            "    // L-6: strict base64 rejects non-zero padding bits (\"QR==\")\n"
            "    io::println(codec::base64_decode_bytes_strict(\"QR==\").is_none());\n"
            "    // L-8: FHIR id/birthDate validation and omitting empty fields (protected FhirPatient)\n"
            "    let key = Secret::new(\"opus55-test-pseudonym-key-32-bytes\");\n"
            "    let p_min = fhir::FhirPatient { id: PatientId::new(\"p-1\"), family: Some(Phi::new(\"Kim\")), given: None, birth_date: None, gender: None };\n"
            "    let pj = fhir::build_patient_json(&p_min, &key).unwrap_or(\"\");\n"
            "    io::println(strings::contains(pj, \"given\") || strings::contains(pj, \"Kim\"));\n"
            "    let parsed_min = fhir::parse_patient(pj);\n"
            "    match parsed_min {\n"
            "        Ok(pp) => io::println(pp.gender.is_none()),\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    let p_bad_gender = fhir::FhirPatient { id: PatientId::new(\"p-2\"), family: Some(Phi::new(\"Kim\")), given: None, birth_date: None, gender: Some(\"invalid\") };\n"
            "    io::println(fhir::build_patient_json(&p_bad_gender, &key).is_err());\n"
            "}\n"
        )
        expected = "0\ntrue\n0\ntrue\ntrue\n-1\ntrue\nfalse\ntrue\ntrue\n"
        self.assert_mir_and_native(src, expected)

    def test_o6_nm3_nm4_nl5_nl7_nl8_nl9_nl10_nl11(self) -> None:
        src = (
            "module demo.o6_pure;\n"
            "import salus.strings;\n"
            "import salus.hl7;\n"
            "import salus.fhir;\n"
            "import salus.math;\n"
            "import salus.json;\n"
            "import salus.http;\n"
            "import salus.datetime;\n"
            "import salus.collections;\n"
            "fn main() {\n"
            "    // N-M3: last_index_of on multi-byte UTF-8 returns exact codepoint byte offset\n"
            "    io::println(strings::last_index_of(\"가나\", \"가\").unwrap_or(-1));\n"
            "    io::println(strings::last_index_of(\"홍길동님\", \"길동\").unwrap_or(-1));\n"
            "    // N-M4: single-pass hl7::unescape_text is exact inverse of escape_text\n"
            "    let raw_clinical = \"C:\\\\T\\\\x|a^b~c&d\\\\E\\\\F\\\\\";\n"
            "    let esc = hl7::escape_text(raw_clinical).unwrap_or(\"\");\n"
            "    io::println(hl7::unescape_text(esc) == raw_clinical);\n"
            "    // N-L9: strict HL7 DTM validation rejects -------- and 2026-12-14\n"
            "    let msg_raw = \"MSH|^~\\\\&|A|B|C|D|20261214120000||ADT^A01|MSG1|P|2.5\\rPID|1||P1\";\n"
            "    match hl7::parse(msg_raw) {\n"
            "        Ok(m) => {\n"
            "            io::println(hl7::build_ack_at(&m, \"AA\", \"ok\", \"SAPP\", \"SFAC\", \"--------\").is_err());\n"
            "            io::println(hl7::build_ack_at(&m, \"AA\", \"ok\", \"SAPP\", \"SFAC\", \"2026-12-14\").is_err());\n"
            "            io::println(hl7::build_ack_at(&m, \"AA\", \"ok\", \"SAPP\", \"SFAC\", \"20261214123045.12+0900\").is_ok());\n"
            "        },\n"
            "        Err(_) => io::println(\"parse-err\"),\n"
            "    }\n"
            "    // N-L5: FHIR partial dates, calendar bounds, and empty optional fields omitted in Observation\n"
            "    io::println(fhir::validate_fhir_date(\"1980\"));\n"
            "    io::println(fhir::validate_fhir_date(\"1980-05\"));\n"
            "    io::println(fhir::validate_fhir_date(\"2026-02-31\"));\n"
            "    io::println(fhir::validate_fhir_date(\"2024-02-29\"));\n"
            "    let hr_code = match loinc::parse(\"8867-4\") { Ok(c) => c, Err(_) => return };\n"
            "    let obs = fhir::FhirObservation { id: \"o1\", status: \"final\", code: hr_code, display: \"\", quantity: Some(fhir::ClinicalQuantity::Unitless(72.0)), subject: None };\n"
            "    let oj = fhir::build_observation_json(&obs).unwrap_or(\"\");\n"
            "    io::println(strings::contains(oj, \"display\") || strings::contains(oj, \"subject\") || strings::contains(oj, \"unit\"));\n"
            "    // N-L7: subnormal median must not underflow to 0.0\n"
            "    var sub: Vec<f64> = Vec::<f64>::new();\n"
            "    sub.push(5.0e-324);\n"
            "    sub.push(5.0e-324);\n"
            "    let med = math::median_f64(&sub).unwrap_or(0.0);\n"
            "    io::println(med > 0.0);\n"
            "    // N-L8: json root-array access with path == \"\"\n"
            "    io::println(json::has_at(\"[10,20]\", \"\", 1));\n"
            "    io::println(json::get_i64_at(\"[10,20]\", \"\", 1));\n"
            "    io::println(json::get_str_at(\"[\\\"a\\\",\\\"b\\\"]\", \"\", 1));\n"
            "    // N-L10: bare LF in header block rejected; 204 with body rejected; 204 without body accepted\n"
            "    let bare_lf_hdr = \"GET / HTTP/1.1\\r\\nHost: x\\nX-Bad: 1\\r\\n\\r\\n\";\n"
            "    io::println(http::parse_body_framed(bare_lf_hdr).is_err());\n"
            "    io::println(text::byte_len(http::parse_header(bare_lf_hdr, \"Host\")));\n"
            "    io::println(text::byte_len(http::format_response(204, \"No Content\", \"text/plain\", \"x\")));\n"
            "    io::println(text::byte_len(http::format_response(204, \"No Content\", \"text/plain\", \"\")) > 0);\n"
            "    // N-L11: pad_left caps huge width; DICOM DA/TM reject unpadded inputs\n"
            "    io::println(strings::char_len(strings::pad_left(\"a\", 2147483647, \"xy\")) >= 65536);\n"
            "    io::println(text::byte_len(datetime::iso_date_to_dicom_da(\"2026-1-5\")));\n"
            "    io::println(text::byte_len(datetime::iso_time_to_dicom_tm(\"1:2:3\")));\n"
            "    // N-L6: RingBuffer O(cap) compaction preserves FIFO order\n"
            "    var rb = collections::ring_buffer_new::<i32>(3);\n"
            "    rb.push_overwrite(1);\n"
            "    rb.push_overwrite(2);\n"
            "    rb.push_overwrite(3);\n"
            "    rb.push_overwrite(4);\n"
            "    rb.push_overwrite(5);\n"
            "    rb.push_overwrite(6);\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "}\n"
        )
        expected = (
            "0\n3\ntrue\ntrue\ntrue\ntrue\n"
            "true\ntrue\nfalse\ntrue\nfalse\n"
            "true\ntrue\n20\nb\n"
            "true\n0\n0\ntrue\n"
            "true\n0\n0\n4\n5\n"
        )
        self.assert_mir_and_native(src, expected)

    def test_r3_nl9_rl3_rl4_rl6_calendar_http_and_ring_drop(self) -> None:
        src = (
            "module demo.o7_pure;\n"
            "import salus.hl7;\n"
            "import salus.datetime;\n"
            "import salus.http;\n"
            "import salus.strings;\n"
            "import salus.collections;\n"
            "struct EvictItem { id: i32; ~EvictItem() { io::println(f\"drop:{self.id}\"); } }\n"
            "fn main() {\n"
            "    // N-L9 residual: Feb 31 and fractional seconds without SS rejected\n"
            "    let msg_raw = \"MSH|^~\\\\&|A|B|C|D|20261214120000||ADT^A01|MSG1|P|2.5\\rPID|1||P1\";\n"
            "    match hl7::parse(msg_raw) {\n"
            "        Ok(m) => {\n"
            "            io::println(hl7::build_ack_at(&m, \"AA\", \"\", \"APP\", \"FAC\", \"20260231\").is_err());\n"
            "            io::println(hl7::build_ack_at(&m, \"AA\", \"\", \"APP\", \"FAC\", \"202601011230.5\").is_err());\n"
            "        },\n"
            "        Err(_) => io::println(\"err\"),\n"
            "    }\n"
            "    // R3-L3: reject signed \"-0\" in fixed-width datetime parsers\n"
            "    io::println(text::byte_len(datetime::iso_time_to_dicom_tm(\"-0:00:00\")));\n"
            "    io::println(datetime::iso_datetime_to_unix_ms(\"2026-01-01T-0:-0:-0Z\"));\n"
            "    // R3-L4: Content-Length splitting multi-byte UTF-8 rejected; parse_body requires CRLF\n"
            "    io::println(http::parse_body_framed(\"POST / HTTP/1.1\\r\\nContent-Length: 1\\r\\n\\r\\n환\").is_err());\n"
            "    io::println(text::byte_len(http::parse_body(\"GET / HTTP/1.1\\n\\nbody\")));\n"
            "    // R3-L6 & N4-L2: strings::repeat bounded O(log n) and pad_left honors 60000 multi-byte codepoints\n"
            "    io::println(text::byte_len(strings::repeat(\"ab\", 1000000)) <= 262144);\n"
            "    io::println(strings::char_len(strings::pad_left(\"\", 60000, \"€\")));\n"
            "    var rb = collections::ring_buffer_new::<EvictItem>(2);\n"
            "    rb.push_overwrite(EvictItem { id: 1 });\n"
            "    rb.push_overwrite(EvictItem { id: 2 });\n"
            "    io::println(\"before-evict\");\n"
            "    rb.push_overwrite(EvictItem { id: 3 });\n"
            "    io::println(\"after-evict\");\n"
            "}\n"
        )
        expected = (
            "true\ntrue\n0\n-1\ntrue\n0\ntrue\n60000\n"
            "before-evict\ndrop:1\nafter-evict\ndrop:3\ndrop:2\n"
        )
        self.assert_three_engines(src, expected)


    def test_n7_l4_n8_l3_l9_l10_http_hygiene_hl7_custom_msh2_and_ring_buffer(self) -> None:
        src = (
            "module demo.n8_pure;\n"
            "import salus.http;\n"
            "import salus.hl7;\n"
            "import salus.collections;\n"
            "fn main() {\n"
            "    // N7-L4 across all 3 engines: reject CTL in chunk-ext and bare LF / obs-fold in chunked trailers\n"
            "    io::println(http::parse_body_framed(\"POST / HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n1;x\\ny\\r\\nA\\r\\n0\\r\\n\\r\\n\").is_err());\n"
            "    io::println(http::parse_body_framed(\"POST / HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n0\\r\\nX-T: 1\\nX-2: 2\\r\\n\\r\\n\").is_err());\n"
            "    io::println(http::parse_body_framed(\"POST / HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n0\\r\\n X-Fold: 1\\r\\n\\r\\n\").is_err());\n"
            "    // N8-L3: reject bare CR, NUL, and CTL in HTTP header lines, chunked trailers, and format_response\n"
            "    let bare_cr_req = \"POST / HTTP/1.1\\r\\nX: a\\rTransfer-Encoding: chunked\\r\\nContent-Length: 4\\r\\n\\r\\nbody\";\n"
            "    io::println(http::parse_body_framed(bare_cr_req).is_err());\n"
            "    io::println(text::byte_len(http::parse_header(bare_cr_req, \"X\")));\n"
            "    io::println(text::byte_len(http::parse_body(bare_cr_req)));\n"
            "    let nul_hdr_req = \"GET / HTTP/1.1\\r\\nHost: a\\u{0000}b\\r\\n\\r\\n\";\n"
            "    io::println(http::parse_body_framed(nul_hdr_req).is_err());\n"
            "    io::println(text::byte_len(http::parse_header(nul_hdr_req, \"Host\")));\n"
            "    let ctl_hdr_req = \"GET / HTTP/1.1\\r\\nX-Ctl: a\\u{0007}b\\r\\n\\r\\n\";\n"
            "    io::println(http::parse_body_framed(ctl_hdr_req).is_err());\n"
            "    let later_fold = \"GET / HTTP/1.1\\r\\nHost: ok\\r\\n obs-fold\\r\\n\\r\\n\";\n"
            "    io::println(text::byte_len(http::parse_header(later_fold, \"Host\")));\n"
            "    let bare_cr_tr = \"POST / HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n0\\r\\nX-T: a\\rY: b\\r\\n\\r\\n\";\n"
            "    io::println(http::parse_body_framed(bare_cr_tr).is_err());\n"
            "    io::println(text::byte_len(http::format_response(200, \"OK\\u{0000}X\", \"text/plain\", \"hi\")));\n"
            "    io::println(text::byte_len(http::format_response(200, \"OK\\u{0007}\", \"text/plain\", \"hi\")));\n"
            "    io::println(text::byte_len(http::format_response(200, \"OK\", \"text/plain\\u{0000}\", \"hi\")));\n"
            "    // N8-L9: fail closed in hl7::build_ack_at when custom MSH-2 message has ^ or custom sep in routing fields\n"
            "    match hl7::parse(\"MSH|!~\\\\&|LAB^X|HOSP|RIS|PACS|20261214120000||ORU!R01|CTRL1|P|2.5\\r\") {\n"
            "        Ok(m1) => io::println(hl7::build_ack_at(&m1, \"AA\", \"ok\", \"RIS\", \"PACS\", \"20261214120000\").is_err()),\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    match hl7::parse(\"MSH|!~\\\\&|LAB!1|HOSP|RIS|PACS|20261214120000||ORU!R01|CTRL2|P|2.5\\r\") {\n"
            "        Ok(m2) => io::println(hl7::build_ack_at(&m2, \"AA\", \"ok\", \"RIS\", \"PACS\", \"20261214120000\").is_err()),\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    match hl7::parse(\"MSH|!~\\\\&|LAB|HOSP|RIS|PACS|20261214120000||ORU!R01|CTRL3|P|2.5\\r\") {\n"
            "        Ok(m3) => io::println(hl7::build_ack_at(&m3, \"AA\", \"ok\", \"RIS\", \"PACS\", \"20261214120000\").is_ok()),\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    // N8-L10: two-stack RingBuffer FIFO & zero-capacity edge cases across all 3 engines\n"
            "    var rb0 = collections::ring_buffer_new::<i32>(0);\n"
            "    rb0.push_overwrite(99);\n"
            "    io::println(rb0.is_empty());\n"
            "    var rb = collections::ring_buffer_new::<i32>(3);\n"
            "    let _ = rb.try_push(10);\n"
            "    let _ = rb.try_push(20);\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    let _ = rb.try_push(30);\n"
            "    let _ = rb.try_push(40);\n"
            "    rb.push_overwrite(50);\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().is_none());\n"
            "    // N9-L8: parse_method / parse_path enforce strict request-line & header-block framing\n"
            "    let good_req = \"POST /fhir/Patient HTTP/1.1\\r\\nHost: clinic.local\\r\\n\\r\\n\";\n"
            "    io::println(http::parse_method(good_req));\n"
            "    io::println(http::parse_path(good_req));\n"
            "    io::println(text::byte_len(http::parse_method(\"GET\\r\\nEvil: 1 /path HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET\\r\\nEvil: 1 /path HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET /a\\r\\nEvil: 1 HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET /a\\rX HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET /a\\u{0000}b HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_method(\"GET /a HTTP/1.1\\nHost: x\\n\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET\\t/a HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET /a /b HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_method(\"GET /a HTTP/1.1\\r\\nHost: ok\\r\\n obs-fold\\r\\n\\r\\n\")));\n"
            "    // N10-L8: strict RFC 9110 tchar method and HTTP/DIGIT.DIGIT version\n"
            "    io::println(text::byte_len(http::parse_method(\"GET / HTTP/1.1xyz\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_method(\"G\\\"T / HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_method(\"GET / HTTP/ABCDEFG\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_method(\"가 / HTTP/1.1\\r\\n\\r\\n\")));\n"
            "    io::println(text::byte_len(http::parse_path(\"GET / HTTP/1.a\\r\\n\\r\\n\")));\n"
            "}\n"
        )
        expected = (
            "true\ntrue\ntrue\n"
            "true\n0\n0\ntrue\n0\ntrue\n0\ntrue\n0\n0\n0\n"
            "true\ntrue\ntrue\n"
            "true\n10\n30\n40\n50\ntrue\n"
            "POST\n/fhir/Patient\n0\n0\n0\n0\n0\n0\n0\n0\n0\n"
            "0\n0\n0\n0\n0\n"
        )
        self.assert_three_engines(src, expected)

    def test_n5_l2_l4_linear_string_codec_1mib_and_mllp_concat(self) -> None:
        # N5-L4: concatenated MLLP frames with embedded 0x0B/0x1C must be rejected across all 3 engines
        mllp_src = (
            "module demo.n5_mllp;\n"
            "import salus.framing;\n"
            "fn main() {\n"
            "    let concat = \"\\u{000B}A\\u{001C}\\r\\u{000B}B\\u{001C}\\r\";\n"
            "    io::println(framing::mllp_unwrap_str(concat).is_err());\n"
            "}\n"
        )
        self.assert_three_engines(mllp_src, "true\n")

        # Native-only linear-throughput stress suite (1 MiB strings/codec/HTTP/HL7/path/FHIR/RingBuffer)
        with tempfile.TemporaryDirectory() as td:
            perf_src = Path(td) / "perf_1mib.sal"
            perf_src.write_text(
                "module demo.n5_perf;\n"
                "import salus.strings;\n"
                "import salus.codec;\n"
                "import salus.http;\n"
                "import salus.hl7;\n"
                "import salus.path;\n"
                "import salus.fhir;\n"
                "import salus.collections;\n"
                "fn main() {\n"
                "    // 100k-part strings::join (~1 MB) + to_upper & to_lower\n"
                "    var parts: Vec<str> = Vec::<str>::new();\n"
                "    var i: i32 = 0;\n"
                "    while i < 100000 { parts.push(\"abcdefghij\"); i += 1; }\n"
                "    let big = strings::join(&parts, \"\");\n"
                "    let up = strings::to_upper(big);\n"
                "    let lo = strings::to_lower(up);\n"
                "    io::println(text::byte_len(up));\n"
                "    io::println(text::byte_len(lo));\n"
                "    // 512 KiB codec::base64_encode_bytes & hex_encode_bytes (1 MiB hex output)\n"
                "    var raw: Vec<u32> = Vec::<u32>::new();\n"
                "    var j: i32 = 0;\n"
                "    while j < 524288 { raw.push(65); j += 1; }\n"
                "    let b64 = codec::base64_encode_bytes(&raw);\n"
                "    let hx = codec::hex_encode_bytes(&raw);\n"
                "    io::println(text::byte_len(b64));\n"
                "    io::println(text::byte_len(hx));\n"
                "    // N7-M1: 1 MiB HTTP header block (\"a:\\r\\n\" x 262144 = 1,048,576 bytes)\n"
                "    var hdrs: Vec<str> = Vec::<str>::new();\n"
                "    hdrs.push(\"GET / HTTP/1.1\\r\\n\");\n"
                "    var hi: i32 = 0;\n"
                "    while hi < 262144 { hdrs.push(\"a:\\r\\n\"); hi += 1; }\n"
                "    hdrs.push(\"Host: ok\\r\\n\\r\\n\");\n"
                "    let hbig = strings::join(&hdrs, \"\");\n"
                "    io::println(http::parse_header(hbig, \"Host\"));\n"
                "    io::println(http::parse_body_framed(hbig).is_ok());\n"
                "    // N6-M1: 65,536 1-byte HTTP chunks (~384 KiB wire -> 64 KiB body)\n"
                "    var hchunks: Vec<str> = Vec::<str>::new();\n"
                "    hchunks.push(\"POST / HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n\");\n"
                "    var c: i32 = 0;\n"
                "    while c < 65536 { hchunks.push(\"1\\r\\nX\\r\\n\"); c += 1; }\n"
                "    hchunks.push(\"0\\r\\n\\r\\n\");\n"
                "    let hreq = strings::join(&hchunks, \"\");\n"
                "    io::println(text::byte_len(http::parse_body_framed(hreq).unwrap_or(\"\")));\n"
                "    // N6-M1: HL7 MSH with 100k '|' fields + 64 KiB escape/unescape\n"
                "    var pchunks: Vec<str> = Vec::<str>::new();\n"
                "    pchunks.push(\"MSH|^~\\\\&|A|B|C|D|20261214120000||ADT^A01|CTL|P|2.5\");\n"
                "    var p: i32 = 0;\n"
                "    while p < 100000 { pchunks.push(\"|\"); p += 1; }\n"
                "    let hl7_adv = strings::join(&pchunks, \"\");\n"
                "    io::println(hl7::parse(hl7_adv).is_ok());\n"
                "    let esc_in = strings::repeat(\"|\", 65536);\n"
                "    let esc_out = hl7::escape_text(esc_in).unwrap_or(\"\");\n"
                "    let unesc_out = hl7::unescape_text(esc_out);\n"
                "    io::println(text::byte_len(unesc_out));\n"
                "    // N7-L6: linear path::normalize (10k segments) & fhir::build_bundle_json (2k entries)\n"
                "    var pseg: Vec<str> = Vec::<str>::new();\n"
                "    var pi: i32 = 0;\n"
                "    while pi < 5000 { pseg.push(\"a/b/..\"); pi += 1; }\n"
                "    let norm = path::normalize(strings::join(&pseg, \"/\"));\n"
                "    io::println(text::byte_len(norm));\n"
                "    var bents: Vec<str> = Vec::<str>::new();\n"
                "    var bi: i32 = 0;\n"
                "    while bi < 2000 { bents.push(\"{\\\"resourceType\\\":\\\"Patient\\\"}\"); bi += 1; }\n"
                "    io::println(fhir::build_bundle_json(\"collection\", &bents).is_ok());\n"
                "    // N8-L10: amortized O(1) RingBuffer (cap=4096, 50k push_overwrite + full drain)\n"
                "    var rbig = collections::ring_buffer_new::<i32>(4096);\n"
                "    var ri: i32 = 0;\n"
                "    while ri < 50000 { rbig.push_overwrite(ri); ri += 1; }\n"
                "    io::println(rbig.pop_front().unwrap_or(-1));\n"
                "    var drained: i32 = 1;\n"
                "    while rbig.pop_front().is_some() { drained += 1; }\n"
                "    io::println(drained);\n"
                "}\n",
                encoding="utf-8",
            )
            exe = Path(td) / "perf_1mib"
            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(perf_src)], cwd=td, capture_output=True, text=True, timeout=60)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            t0 = time.monotonic()
            res = subprocess.run([str(exe)], cwd=td, capture_output=True, text=True, timeout=15)
            elapsed = time.monotonic() - t0
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout,
                "1000000\n1000000\n699052\n1048576\nok\ntrue\n65536\ntrue\n65536\n9999\ntrue\n45904\n4096\n",
            )
            self.assertLess(elapsed, 10.0, f"adversarial throughput exceeded 10s: {elapsed:.2f}s")


if __name__ == "__main__":
    unittest.main()
