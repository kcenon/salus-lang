"""Track O3 tests: M-9..M-13, L-7, L-10, L-12..L-13 runtime and systems stdlib hardening."""
from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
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
                "    io::println(k1 == k2);\n"
                "    io::println(text::byte_len(k1));\n"
                "}\n",
                encoding="utf-8",
            )
            res = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(csrc)],
                cwd=td,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, "true\n64\n")


if __name__ == "__main__":
    unittest.main()
