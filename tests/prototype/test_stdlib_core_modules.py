"""Track S2 tests: 3-engine parity for salus.collections, salus.strings, and salus.math."""
from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class StdlibCoreModulesTests(unittest.TestCase):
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

    def test_collections_maps_sets_ring_buffer_and_sort_search(self) -> None:
        src = (
            "module demo.test_collections;\n"
            "import salus.collections;\n"
            "fn main() {\n"
            "    var rb = collections::ring_buffer_new::<i32>(2);\n"
            "    io::println(rb.is_empty());\n"
            "    io::println(rb.try_push(10));\n"
            "    io::println(rb.try_push(20));\n"
            "    io::println(rb.try_push(30));\n"
            "    io::println(rb.is_full());\n"
            "    rb.push_overwrite(30);\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().unwrap_or(-1));\n"
            "    io::println(rb.pop_front().is_none());\n"
            "\n"
            "    var sm = collections::string_map_new::<i32>();\n"
            "    io::println(sm.insert(\"hr\", 72));\n"
            "    io::println(sm.insert(\"spo2\", 98));\n"
            "    io::println(sm.insert(\"hr\", 75));\n"
            "    io::println(sm.len());\n"
            "    io::println(sm.get(\"hr\").unwrap_or(-1));\n"
            "    io::println(sm.remove(\"spo2\").unwrap_or(-1));\n"
            "    io::println(sm.contains(\"spo2\"));\n"
            "    sm.clear();\n"
            "    io::println(sm.is_empty());\n"
            "\n"
            "    var im = collections::int_map_new::<str>();\n"
            "    io::println(im.insert(1, \"A\"));\n"
            "    io::println(im.insert(2, \"B\"));\n"
            "    io::println(im.get(2).unwrap_or(\"none\"));\n"
            "    io::println(im.remove(1).unwrap_or(\"none\"));\n"
            "    io::println(im.len());\n"
            "\n"
            "    var ss = collections::str_set_new();\n"
            "    io::println(ss.insert(\"CT\"));\n"
            "    io::println(ss.insert(\"CT\"));\n"
            "    io::println(ss.insert(\"MR\"));\n"
            "    io::println(ss.contains(\"MR\"));\n"
            "    io::println(ss.remove(\"CT\"));\n"
            "    io::println(ss.len());\n"
            "\n"
            "    var iset = collections::int_set_new();\n"
            "    io::println(iset.insert(5));\n"
            "    io::println(iset.insert(5));\n"
            "    io::println(iset.contains(5));\n"
            "\n"
            "    var nums: Vec<i32> = Vec::<i32>::new();\n"
            "    nums.push(42);\n"
            "    nums.push(7);\n"
            "    nums.push(19);\n"
            "    nums.push(3);\n"
            "    io::println(collections::is_sorted_i32(&nums));\n"
            "    collections::sort_i32(&mut nums);\n"
            "    io::println(collections::is_sorted_i32(&nums));\n"
            "    io::println(nums[0]);\n"
            "    io::println(nums[3]);\n"
            "    io::println(collections::binary_search_i32(&nums, 19).unwrap_or(-1));\n"
            "    io::println(collections::binary_search_i32(&nums, 99).is_none());\n"
            "}\n"
        )
        expected = (
            "true\ntrue\ntrue\nfalse\ntrue\n20\n30\ntrue\n"
            "true\ntrue\nfalse\n2\n75\n98\nfalse\ntrue\n"
            "true\ntrue\nB\nA\n1\n"
            "true\nfalse\ntrue\ntrue\ntrue\n1\n"
            "true\nfalse\ntrue\n"
            "false\ntrue\n3\n42\n2\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_strings_module_three_engines(self) -> None:
        src = (
            "module demo.test_strings;\n"
            "import salus.strings;\n"
            "fn main() {\n"
            "    io::println(strings::is_empty(\"\"));\n"
            "    io::println(strings::len(\"salus\"));\n"
            "    io::println(strings::trim_start(\"  hi \"));\n"
            "    io::println(strings::trim_end(\" hi  \"));\n"
            "    io::println(strings::index_of(\"a|b|c\", \"|\").unwrap_or(-1));\n"
            "    io::println(strings::last_index_of(\"a|b|c\", \"|\").unwrap_or(-1));\n"
            "    io::println(strings::last_index_of(\"abc\", \"z\").is_none());\n"
            "    let parts = strings::split(\"MSH|PID|OBX\", \"|\");\n"
            "    io::println(parts.len());\n"
            "    io::println(parts[1]);\n"
            "    io::println(strings::join(&parts, \",\"));\n"
            "    io::println(strings::repeat(\"ab\", 3));\n"
            "    io::println(strings::pad_left(\"42\", 5, \"0\"));\n"
            "    io::println(strings::pad_right(\"hi\", 4, \"_\"));\n"
            "    io::println(strings::to_upper(\"Salus-1a\"));\n"
            "    io::println(strings::to_lower(\"Salus-1A\"));\n"
            "    io::println(strings::is_ascii_digit(\"12345\"));\n"
            "    io::println(strings::is_ascii_digit(\"12a45\"));\n"
            "    io::println(strings::is_ascii_alpha(\"Salus\"));\n"
            "    io::println(strings::parse_i32(\" -42 \").unwrap_or(0));\n"
            "    io::println(strings::parse_i32(\"nope\").is_none());\n"
            "    io::println(strings::parse_i64(\" 10000000000 \").unwrap_or(0));\n"
            "    // UTF-8 preservation in to_upper/to_lower and codepoint width in char_len/pad_left\n"
            "    io::println(strings::to_upper(\"환자-ab\"));\n"
            "    io::println(strings::to_lower(\"환자-AB\"));\n"
            "    io::println(strings::char_len(\"환자ab\"));\n"
            "    io::println(strings::char_len(strings::pad_left(\"ab\", 5, \"가\")));\n"
            "}\n"
        )
        expected = (
            "true\n5\nhi \n hi\n1\n3\ntrue\n3\nPID\nMSH,PID,OBX\n"
            "ababab\n00042\nhi__\nSALUS-1A\nsalus-1a\n"
            "true\nfalse\ntrue\n-42\ntrue\n10000000000\n"
            "환자-AB\n환자-ab\n4\n5\n"
        )
        self.assert_three_engines(src, expected)

    def test_math_module_three_engines(self) -> None:
        src = (
            "module demo.test_math;\n"
            "import salus.math;\n"
            "import salus.collections;\n"
            "import salus.codec;\n"
            "import salus.datetime;\n"
            "fn main() {\n"
            "    io::println(math::abs_i32(-17));\n"
            "    io::println(math::abs_i32(-2147483647 - 1));\n"
            "    io::println(math::clamp_i32(150, 0, 100));\n"
            "    io::println(math::gcd(48, 18));\n"
            "    io::println(math::lcm(12, 18).unwrap_or(-1));\n"
            "    io::println(math::lcm(9223372036854775807, 2).is_none());\n"
            "    io::println(math::pow_i64(2, 10).unwrap_or(-1));\n"
            "    io::println(math::pow_i64(2, 63).is_none());\n"
            "    io::println(math::sqrt_f64(-1.0).is_none());\n"
            "    let s = math::sqrt_f64(9.0).unwrap_or(0.0);\n"
            "    io::println(math::abs_f64(s - 3.0) < 1.0e-12);\n"
            "    io::println(math::lerp_f64(10.0, 20.0, 0.25));\n"
            "    var vals: Vec<f64> = Vec::<f64>::new();\n"
            "    vals.push(4.0);\n"
            "    vals.push(2.0);\n"
            "    vals.push(8.0);\n"
            "    vals.push(6.0);\n"
            "    io::println(math::mean_f64(&vals).unwrap_or(0.0));\n"
            "    io::println(math::variance_f64(&vals).unwrap_or(0.0));\n"
            "    io::println(math::median_f64(&vals).unwrap_or(0.0));\n"
            "    let nan: f64 = f64::NAN;\n"
            "    io::println(math::clamp_f64(nan, 1.0, 10.0));\n"
            "    vals.push(nan);\n"
            "    io::println(math::mean_f64(&vals).is_none());\n"
            "    io::println(math::variance_f64(&vals).is_none());\n"
            "    io::println(math::median_f64(&vals).is_none());\n"
            "    collections::sort_f64(&mut vals);\n"
            "    io::println(collections::is_sorted_f64(&vals));\n"
            "    io::println(vals[0]);\n"
            "    io::println(vals[4].is_nan());\n"
            "    io::println(codec::hex_decode_bytes_strict(\"abc\").is_none());\n"
            "    io::println(codec::hex_decode_bytes_strict(\"4142\").is_some());\n"
            "    io::println(codec::base64_decode_bytes_strict(\"abc\").is_none());\n"
            "    io::println(codec::base64_decode_bytes_strict(\"QUI=\").is_some());\n"
            "    io::println(datetime::format_iso8601(2024, 13, 45, 99, 99, 99));\n"
            "    io::println(datetime::format_iso8601(2026, 12, 14, 9, 5, 3));\n"
            "}\n"
        )
        expected = (
            "17\n2147483647\n100\n6\n36\ntrue\n1024\ntrue\ntrue\ntrue\n12.5\n"
            "5\n5\n5\n1\ntrue\ntrue\ntrue\ntrue\n2\ntrue\n"
            "true\ntrue\ntrue\ntrue\n\n2026-12-14T09:05:03Z\n"
        )
        self.assert_three_engines(src, expected)

    def test_clinical_stream_ordered_and_partitioned_three_engines(self) -> None:
        src = (
            "module demo.test_clinical_stream;\n"
            "import salus.clinical.stream;\n"
            "fn main() {\n"
            "    var items: Vec<stream::StreamItem> = Vec::<stream::StreamItem>::new();\n"
            "    items.push(stream::StreamItem { seq: 1, partition_key: \"P1\", work_units: 5, payload: \"p1-a\" });\n"
            "    items.push(stream::StreamItem { seq: 2, partition_key: \"P2\", work_units: 1, payload: \"p2-a\" });\n"
            "    items.push(stream::StreamItem { seq: 3, partition_key: \"P1\", work_units: 1, payload: \"p1-b\" });\n"
            "    items.push(stream::StreamItem { seq: 4, partition_key: \"P2\", work_units: 1, payload: \"p2-b\" });\n"
            "    items.push(stream::StreamItem { seq: 5, partition_key: \"P1\", work_units: 2, payload: \"p1-c\" });\n"
            "    // Default ordered stage preserves global FIFO order despite varying work times.\n"
            "    let ordered = stream::stage_ordered(&items);\n"
            "    io::println(ordered.len());\n"
            "    io::println(stream::verify_total_order(&ordered));\n"
            "    io::println(ordered[0].result);\n"
            "    io::println(ordered[4].result);\n"
            "    // Unpartitioned parallel stage must be rejected.\n"
            "    let bad_cfg = stream::unpartitioned_parallel_config(4);\n"
            "    io::println(stream::stage_run(&items, &bad_cfg).is_err());\n"
            "    // Partitioned parallel stage allows cross-patient concurrency while keeping strict per-patient order.\n"
            "    let par_cfg = stream::partitioned_parallel_config(4);\n"
            "    match stream::stage_run(&items, &par_cfg) {\n"
            "        Ok(out) => {\n"
            "            io::println(out.len());\n"
            "            io::println(stream::verify_partition_order(&out));\n"
            "            // P2 completes faster than P1's first 5-tick item, proving parallel progress across partitions.\n"
            "            io::println(out[0].partition_key);\n"
            "            io::println(out[0].seq);\n"
            "            io::println(out[1].partition_key);\n"
            "            io::println(out[1].seq);\n"
            "        },\n"
            "        Err(_) => io::println(\"ERR\"),\n"
            "    }\n"
            "    // Empty partition key is rejected.\n"
            "    var bad_items: Vec<stream::StreamItem> = Vec::<stream::StreamItem>::new();\n"
            "    bad_items.push(stream::StreamItem { seq: 1, partition_key: \"  \", work_units: 1, payload: \"x\" });\n"
            "    io::println(stream::stage_partitioned(&bad_items, 2).is_err());\n"
            "}\n"
        )
        expected = "5\ntrue\ndone:p1-a\ndone:p1-c\ntrue\n5\ntrue\nP2\n2\nP2\n4\ntrue\n"
        self.assert_three_engines(src, expected)


if __name__ == "__main__":
    unittest.main()
