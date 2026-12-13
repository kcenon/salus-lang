"""3-engine tests for #47: runtime LOINC, SNOMED CT, and KCD-8/9 parsing and edition compatibility."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestCodingParse(unittest.TestCase):
    def test_runtime_parse_valid_and_invalid_3_engines(self) -> None:
        src = """module clinic.coding_parse;

fn accept_loinc(c: Code<Loinc>) -> str { "loinc-ok" }
fn accept_snomed(c: Code<Snomed>) -> str { "snomed-ok" }
fn accept_kcd8(c: Code<Kcd<8>>) -> str { "kcd8-ok" }
fn accept_kcd9(c: Code<Kcd<9>>) -> str { "kcd9-ok" }

fn main() -> i32 {
    match loinc::parse("2345-7") {
        Ok(c) => io::println(accept_loinc(c)),
        Err(_) => io::println("loinc-err"),
    }
    match loinc::parse("2345-8") {
        Ok(_) => io::println("unexpected"),
        Err(_) => io::println("loinc-err"),
    }
    match snomed::parse("44054006") {
        Ok(c) => io::println(accept_snomed(c)),
        Err(_) => io::println("snomed-err"),
    }
    match snomed::parse("44054007") {
        Ok(_) => io::println("unexpected"),
        Err(_) => io::println("snomed-err"),
    }
    match kcd8::parse("E11.9") {
        Ok(c) => io::println(accept_kcd8(c)),
        Err(_) => io::println("kcd8-err"),
    }
    match kcd9::parse("I10") {
        Ok(c) => io::println(accept_kcd9(c)),
        Err(_) => io::println("kcd9-err"),
    }
    match kcd9::parse("11.9") {
        Ok(_) => io::println("unexpected"),
        Err(_) => io::println("kcd9-err"),
    }
    0
}
"""
        expected = "\n".join([
            "loinc-ok",
            "loinc-err",
            "snomed-ok",
            "snomed-err",
            "kcd8-ok",
            "kcd9-ok",
            "kcd9-err",
        ]) + "\n"

        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")

            self.assertEqual(run_salus("check", str(f)).returncode, 0)

            r_ast = run_salus("run", str(f))
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertEqual(r_ast.stdout, expected)

            r_mir = run_salus("run", "--engine", "mir", str(f))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stdout, expected)

            out_bin = td / "app"
            r_build = run_salus("build", "-o", str(out_bin), str(f))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            r_nat = subprocess.run([str(out_bin)], text=True, capture_output=True, check=False)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertEqual(r_nat.stdout, expected)

    def test_edition_and_system_mismatch_rejected_statically(self) -> None:
        cases = [
            (
                "KCD-8 passed to KCD-9",
                "fn f(c: Code<Kcd<9>>) {}\nfn main() { match kcd8::parse(\"E11.9\") { Ok(c) => f(c), Err(_) => {} } }\n",
            ),
            (
                "LOINC passed to SNOMED",
                "fn f(c: Code<Snomed>) {}\nfn main() { match loinc::parse(\"2345-7\") { Ok(c) => f(c), Err(_) => {} } }\n",
            ),
        ]
        for label, body in cases:
            with self.subTest(label):
                src = f"module clinic.code_mismatch;\n{body}"
                with tempfile.TemporaryDirectory() as td_str:
                    f = Path(td_str) / "main.sal"
                    f.write_text(src, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertEqual(r.returncode, 1)
                    self.assertIn("[E_TYPE]", r.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
