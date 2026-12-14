"""Track O2 tests: H-1, H-2, M-5..M-8, L-2..L-6, L-8..L-9, L-11 across all 3 engines."""
from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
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
            "    // L-8: FHIR id/birthDate validation and omitting empty fields\n"
            "    let p_min = fhir::FhirPatient { id: \"p-1\", family: \"Kim\", given: \"\", birth_date: \"\", gender: \"\" };\n"
            "    let pj = fhir::build_patient_json(&p_min).unwrap_or(\"\");\n"
            "    io::println(strings::contains(pj, \"given\"));\n"
            "    let parsed_min = fhir::parse_patient(pj);\n"
            "    match parsed_min {\n"
            "        Ok(pp) => io::println(strings::is_empty(pp.gender)),\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    let p_bad_id = fhir::FhirPatient { id: \"bad id!\", family: \"Kim\", given: \"\", birth_date: \"\", gender: \"male\" };\n"
            "    io::println(fhir::build_patient_json(&p_bad_id).is_err());\n"
            "}\n"
        )
        expected = "0\ntrue\n0\ntrue\ntrue\n-1\ntrue\nfalse\ntrue\ntrue\n"
        self.assert_three_engines(src, expected)


if __name__ == "__main__":
    unittest.main()
