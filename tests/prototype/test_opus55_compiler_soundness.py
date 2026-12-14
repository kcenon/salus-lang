"""Track O1 tests: C-1 borrow provenance, H-3 JSON surrogates, M-1 single index eval, M-2 cross-module concepts, M-3 scope-aware bound checks, L-1 UTF-8 slice."""
from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
ENGINES = ("ast", "mir", "native")


class Opus55CompilerSoundnessTests(unittest.TestCase):
    def run_salus(self, *args: str, cwd: Path | None = None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def assert_three_engines(self, entry: Path, expected_out: str) -> None:
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(entry), cwd=entry.parent)
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)

    def test_c1_returned_ref_and_if_block_aliases_reject_uaf(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            # (A) &T returned from call: consuming a while p is live must fail with E_BORROW
            case_a = d / "uaf_call.sal"
            case_a.write_text(
                "module m;\n"
                "struct Rec { tag: String; }\n"
                "fn pick(a: &Rec, b: &Rec) -> &Rec { a }\n"
                "fn consume(r: Rec) { io::println(r.tag); }\n"
                "fn main() {\n"
                "    let a = Rec { tag: String::from(\"alpha\") };\n"
                "    let b = Rec { tag: String::from(\"beta\") };\n"
                "    let p = pick(&a, &b);\n"
                "    consume(a);\n"
                "    io::println(p.tag);\n"
                "}\n",
                encoding="utf-8",
            )
            ra = self.run_salus("check", str(case_a))
            self.assertNotEqual(ra.returncode, 0)
            self.assertIn("E_BORROW", ra.stderr)

            # (B) if-wrapped alias: reassigning c while r2 is live must fail with E_BORROW
            case_b = d / "uaf_if.sal"
            case_b.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r = &c;\n"
                "    let r2 = if true { r } else { r };\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                encoding="utf-8",
            )
            rb = self.run_salus("check", str(case_b))
            self.assertNotEqual(rb.returncode, 0)
            self.assertIn("E_BORROW", rb.stderr)

            # (C) block-wrapped alias: reassigning c while r2 is live must fail with E_BORROW
            case_c = d / "uaf_block.sal"
            case_c.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r2 = { let tmp = &c; tmp };\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                encoding="utf-8",
            )
            rc = self.run_salus("check", str(case_c))
            self.assertNotEqual(rc.returncode, 0)
            self.assertIn("E_BORROW", rc.stderr)

            # Positive NLL: consuming after p's last use still works across all 3 engines
            ok_case = d / "ok_nll.sal"
            ok_case.write_text(
                "module m;\n"
                "struct Rec { tag: String; }\n"
                "fn pick(a: &Rec, b: &Rec) -> &Rec { a }\n"
                "fn consume(r: Rec) { io::println(r.tag); }\n"
                "fn main() {\n"
                "    let a = Rec { tag: String::from(\"alpha\") };\n"
                "    let b = Rec { tag: String::from(\"beta\") };\n"
                "    let p = pick(&a, &b);\n"
                "    io::println(p.tag);\n"
                "    consume(a);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(ok_case, "alpha\nalpha\n")

    def test_h3_json_surrogate_pairs_and_l1_utf8_slice(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "json_utf8.sal"
            src.write_text(
                "module m;\n"
                "import salus.json;\n"
                "fn main() {\n"
                "    let good = \"{\\\"emoji\\\":\\\"\\\\uD83D\\\\uDE00\\\"}\";\n"
                "    let val = json::try_get_str(good, \"emoji\").unwrap_or(\"bad\");\n"
                "    io::println(text::byte_len(val));\n"
                "    let unpaired_hi = \"{\\\"x\\\":\\\"\\\\uD83D\\\"}\";\n"
                "    io::println(json::try_get_str(unpaired_hi, \"x\").is_none());\n"
                "    let unpaired_lo = \"{\\\"x\\\":\\\"\\\\uDE00\\\"}\";\n"
                "    io::println(json::try_get_str(unpaired_lo, \"x\").is_none());\n"
                "    let nul_doc = \"{\\\"x\\\":\\\"a\\\\u0000b\\\"}\";\n"
                "    io::println(json::try_get_str(nul_doc, \"x\").is_none());\n"
                "    // L-1: text::slice aligns to UTF-8 codepoint boundary (never splits 3-byte Hangul)\n"
                "    io::println(text::byte_len(text::slice(\"환자\", 0, 1)));\n"
                "    io::println(text::slice(\"환자\", 0, 3));\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(src, "4\ntrue\ntrue\ntrue\n0\n환\n")

    def test_m1_compound_index_assign_evaluates_index_once(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "idx_once.sal"
            src.write_text(
                "module m;\n"
                "fn get_idx() -> i32 {\n"
                "    io::println(\"eval-idx\");\n"
                "    1\n"
                "}\n"
                "fn main() {\n"
                "    var v: Vec<i32> = Vec::<i32>::new();\n"
                "    v.push(10);\n"
                "    v.push(20);\n"
                "    v[get_idx()] += 5;\n"
                "    io::println(v[1]);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(src, "eval-idx\n25\n")

    def test_m2_cross_module_concept_and_m3_scope_aware_bound_checks(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / "mod_c.sal").write_text(
                "module mod_c;\n"
                "export concept Scoreable {\n"
                "    fn score(&self) -> i32;\n"
                "}\n",
                encoding="utf-8",
            )
            main = d / "main.sal"
            main.write_text(
                "module app;\n"
                "import mod_c;\n"
                "struct Metric { v: i32; }\n"
                "impl mod_c::Scoreable for Metric {\n"
                "    fn score(&self) -> i32 { self.v * 2 }\n"
                "}\n"
                "struct Shadow { fn extra(&self) -> i32 { 99 } }\n"
                "fn show<T: mod_c::Scoreable>(x: &T) -> i32 {\n"
                "    let s = x.score();\n"
                "    // M-3: shadowing parameter x with local struct must NOT false-positive\n"
                "    let y = {\n"
                "        let x = Shadow {};\n"
                "        x.extra()\n"
                "    };\n"
                "    s + y\n"
                "}\n"
                "fn main() {\n"
                "    let m = Metric { v: 11 };\n"
                "    io::println(show(&m));\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(main, "121\n")

            # M-3 negative: aliased local calling undeclared method on concept param must fail
            bad_alias = d / "bad_alias.sal"
            bad_alias.write_text(
                "module bad_alias;\n"
                "import mod_c;\n"
                "fn bad<T: mod_c::Scoreable>(x: &T) -> i32 {\n"
                "    let y = x;\n"
                "    y.missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            ra = self.run_salus("check", str(bad_alias), cwd=d)
            self.assertNotEqual(ra.returncode, 0)
            self.assertIn("E_TYPE", ra.stderr)

            # M-3 negative: field access on concept-bounded param must fail at definition site
            bad_field = d / "bad_field.sal"
            bad_field.write_text(
                "module bad_field;\n"
                "import mod_c;\n"
                "fn bad<T: mod_c::Scoreable>(x: &T) -> i32 {\n"
                "    x.secret\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            rf = self.run_salus("check", str(bad_field), cwd=d)
            self.assertNotEqual(rf.returncode, 0)
            self.assertIn("E_TYPE", rf.stderr)


if __name__ == "__main__":
    unittest.main()
