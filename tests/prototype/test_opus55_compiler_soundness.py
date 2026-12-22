"""Track O1 tests: C-1 borrow provenance, H-3 JSON surrogates, M-1 single index eval, M-2 cross-module concepts, M-3 scope-aware bound checks, L-1 UTF-8 slice."""
from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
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
            self.assertEqual(ra.returncode, 1, ra.stderr)
            self.assertIn("[E_BORROW]", ra.stderr)

            # (B) if-wrapped returned ref: passes type-checker, ownership rejects mutation while r2 is live
            case_b = d / "uaf_if.sal"
            case_b.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn pick(a: &Counter, b: &Counter) -> &Counter { a }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r2 = if true { pick(&c, &c) } else { pick(&c, &c) };\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                encoding="utf-8",
            )
            rb = self.run_salus("check", str(case_b))
            self.assertEqual(rb.returncode, 1, rb.stderr)
            self.assertIn("[E_BORROW]", rb.stderr)
            self.assertNotIn("a shared structure parameter can only", rb.stderr)

            # (C) block-wrapped returned ref: passes type-checker, ownership rejects mutation while r2 is live
            case_c = d / "uaf_block.sal"
            case_c.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn pick(a: &Counter, b: &Counter) -> &Counter { a }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r2 = { let tmp = pick(&c, &c); pick(tmp, tmp) };\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                encoding="utf-8",
            )
            rc = self.run_salus("check", str(case_c))
            self.assertEqual(rc.returncode, 1, rc.stderr)
            self.assertIn("[E_BORROW]", rc.stderr)
            self.assertNotIn("a shared structure parameter can only", rc.stderr)

            # (D) match-wrapped returned ref: passes type-checker, ownership rejects mutation while r2 is live
            case_d = d / "uaf_match.sal"
            case_d.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn pick(a: &Counter, b: &Counter) -> &Counter { a }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r2 = match 1 { 1 => pick(&c, &c), _ => pick(&c, &c) };\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                encoding="utf-8",
            )
            rd = self.run_salus("check", str(case_d))
            self.assertEqual(rd.returncode, 1, rd.stderr)
            self.assertIn("[E_BORROW]", rd.stderr)
            self.assertNotIn("a shared structure parameter can only", rd.stderr)

            # Positive NLL for If/Block/Match + nested shadowed block alias (N-M1)
            ok_nm1 = d / "ok_nm1_shadow.sal"
            ok_nm1.write_text(
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn pick(a: &Counter, b: &Counter) -> &Counter { a }\n"
                "fn main() {\n"
                "    var c = Counter { count: 7 };\n"
                "    let r = pick(&c, &c);\n"
                "    let r2 = { let r = pick(r, r); pick(r, r) };\n"
                "    let r3 = if true { pick(r2, r2) } else { pick(r2, r2) };\n"
                "    io::println(r3.count);\n"
                "    c = Counter { count: 42 };\n"
                "    io::println(c.count);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(ok_nm1, "7\n42\n")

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
            self.assertEqual(ra.returncode, 1, ra.stderr)
            self.assertIn("[E_TYPE]", ra.stderr)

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
            self.assertEqual(rf.returncode, 1, rf.stderr)
            self.assertIn("[E_TYPE]", rf.stderr)

            # N-L1: pattern, closure, and local fn parameter shadowing of concept param x
            shadow_nl1 = d / "shadow_nl1.sal"
            shadow_nl1.write_text(
                "module shadow_nl1;\n"
                "import mod_c;\n"
                "struct Metric { v: i32; }\n"
                "impl mod_c::Scoreable for Metric { fn score(&self) -> i32 { self.v } }\n"
                "struct Other { fn extra(&self) -> i32 { 10 } }\n"
                "fn run<T: mod_c::Scoreable>(x: &T) -> i32 {\n"
                "    let a = x.score();\n"
                "    let opt: Option<Other> = Some(Other {});\n"
                "    let b = match opt { Some(x) => x.extra(), None => 0 };\n"
                "    fn local_f(x: Other) -> i32 { x.extra() }\n"
                "    let c = local_f(Other {});\n"
                "    a + b + c\n"
                "}\n"
                "fn main() {\n"
                "    let m = Metric { v: 5 };\n"
                "    io::println(run(&m));\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(shadow_nl1, "25\n")

            # N-L3: selective import of concept gives clear diagnostic
            bad_sel = d / "bad_sel.sal"
            bad_sel.write_text(
                "module bad_sel;\n"
                "import mod_c.{Scoreable};\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            rsel = self.run_salus("check", str(bad_sel), cwd=d)
            self.assertEqual(rsel.returncode, 1, rsel.stderr)
            self.assertIn("[E_TYPE]", rsel.stderr)
            self.assertIn("cannot be selectively imported", rsel.stderr)

    def test_nc1_borrowed_receiver_method_ref_provenance_five_cases(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            header = (
                "module m;\n"
                "struct Tag { name: String; }\n"
                "struct Rec {\n"
                "    tag: Tag;\n"
                "    fn view(&self) -> &Tag { &self.tag }\n"
                "    fn reset(&mut self) { self.tag = Tag { name: String::from(\"z\") }; }\n"
                "}\n"
                "fn consume(r: Rec) { io::println(r.tag.name); }\n"
            )
            cases = {
                "consume.sal": (
                    header
                    + "fn main() {\n"
                    + "    let rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                    + "    let p = rec.view();\n"
                    + "    consume(rec);\n"
                    + "    io::println(p.name);\n"
                    + "}\n"
                ),
                "reassign.sal": (
                    header
                    + "fn main() {\n"
                    + "    var rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                    + "    let p = rec.view();\n"
                    + "    rec = Rec { tag: Tag { name: String::from(\"beta\") } };\n"
                    + "    io::println(p.name);\n"
                    + "}\n"
                ),
                "field_assign.sal": (
                    header
                    + "fn main() {\n"
                    + "    var rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                    + "    let p = rec.view();\n"
                    + "    rec.tag = Tag { name: String::from(\"beta\") };\n"
                    + "    io::println(p.name);\n"
                    + "}\n"
                ),
                "mut_method.sal": (
                    header
                    + "fn main() {\n"
                    + "    var rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                    + "    let p = rec.view();\n"
                    + "    rec.reset();\n"
                    + "    io::println(p.name);\n"
                    + "}\n"
                ),
                "return_local.sal": (
                    header
                    + "fn leak(dummy: &Tag) -> &Tag {\n"
                    + "    let rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                    + "    rec.view()\n"
                    + "}\n"
                    + "fn main() {\n"
                    + "    let t = Tag { name: String::from(\"ok\") };\n"
                    + "    let p = leak(&t);\n"
                    + "    io::println(p.name);\n"
                    + "}\n"
                ),
            }
            for fname, code in cases.items():
                with self.subTest(case=fname):
                    f = d / fname
                    f.write_text(code, encoding="utf-8")
                    r = self.run_salus("check", str(f))
                    self.assertEqual(r.returncode, 1, f"{fname} should fail: {r.stderr}")
                    self.assertIn("[E_BORROW]", r.stderr, f"{fname}: {r.stderr}")

            # Positive NLL: after p's last use, rec can be mutated/consumed across all 3 engines
            ok = d / "ok_method_nll.sal"
            ok.write_text(
                header
                + "fn main() {\n"
                + "    var rec = Rec { tag: Tag { name: String::from(\"alpha\") } };\n"
                + "    let p = rec.view();\n"
                + "    io::println(p.name);\n"
                + "    rec.reset();\n"
                + "    consume(rec);\n"
                + "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(ok, "alpha\nz\n")

    def test_nm2_oob_index_assign_rhs_parity_and_nl8_big_json_int(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            # N-M2: v[5] = noisy() must evaluate RHS before OOB panic across all 3 engines
            oob = d / "oob_rhs.sal"
            oob.write_text(
                "module m;\n"
                "fn noisy() -> i32 {\n"
                "    io::println(\"rhs\");\n"
                "    7\n"
                "}\n"
                "fn main() {\n"
                "    var v: Vec<i32> = Vec::<i32>::new();\n"
                "    v.push(1);\n"
                "    v[5] = noisy();\n"
                "}\n",
                encoding="utf-8",
            )
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(oob), cwd=d)
                    self.assertEqual(res.returncode, 1, f"{engine} should panic OOB: {res.stderr}")
                    self.assertIn("[E_RUNTIME]", res.stderr, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, "rhs\n", f"{engine} stdout mismatch")

            # N-L8: JSON integer exceeding i64 stays valid JSON and is readable via get_num_str
            big = d / "big_int.sal"
            big.write_text(
                "module m;\n"
                "import salus.json;\n"
                "fn main() {\n"
                "    let doc = \"{\\\"big\\\":99999999999999999999999999}\";\n"
                "    io::println(json::is_valid(doc));\n"
                "    io::println(json::try_get_num_str(doc, \"big\").unwrap_or(\"bad\"));\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(big, "true\n99999999999999999999999999\n")

    def test_r3_c1_c2_l2_inflow_ref_provenance_and_loop_borrows(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            # R3-C1(a): block-local owner escape must fail with E_BORROW
            c1a = d / "r3_c1_block.sal"
            c1a.write_text(
                "module m;\n"
                "struct Rec { tag: String; }\n"
                "fn pick(a: &Rec, b: &Rec) -> &Rec { a }\n"
                "fn main() {\n"
                "    let p = { let x = Rec { tag: String::from(\"alpha\") }; pick(&x, &x) };\n"
                "    io::println(p.tag);\n"
                "}\n",
                encoding="utf-8",
            )
            r1a = self.run_salus("check", str(c1a))
            self.assertEqual(r1a.returncode, 1, r1a.stderr)
            self.assertIn("[E_BORROW]", r1a.stderr)

            # R3-C1(b): temporary receiver method returning &T must fail with E_BORROW
            c1b = d / "r3_c1_temp_recv.sal"
            c1b.write_text(
                "module m;\n"
                "struct Tag { name: String; }\n"
                "struct Rec { tag: Tag; fn view(&self) -> &Tag { &self.tag } }\n"
                "fn make() -> Rec { Rec { tag: Tag { name: String::from(\"alpha\") } } }\n"
                "fn main() {\n"
                "    let p = make().view();\n"
                "    io::println(p.name);\n"
                "}\n",
                encoding="utf-8",
            )
            r1b = self.run_salus("check", str(c1b))
            self.assertEqual(r1b.returncode, 1, r1b.stderr)
            self.assertIn("[E_BORROW]", r1b.stderr)

            # R3-C1(c): shadowed parameter escape must fail with E_BORROW
            c1c = d / "r3_c1_shadow.sal"
            c1c.write_text(
                "module m;\n"
                "struct Tag { name: String; }\n"
                "struct Rec { tag: Tag; fn view(&self) -> &Tag { &self.tag } }\n"
                "fn leak(rec: &Rec) -> &Tag {\n"
                "    { let rec = Rec { tag: Tag { name: String::from(\"x\") } }; rec.view() }\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r1c = self.run_salus("check", str(c1c))
            self.assertEqual(r1c.returncode, 1, r1c.stderr)
            self.assertIn("[E_BORROW]", r1c.stderr)

            # R3-C1(d): match-arm local binding escape must fail with E_BORROW
            c1d = d / "r3_c1_match.sal"
            c1d.write_text(
                "module m;\n"
                "struct Tag { name: String; }\n"
                "struct Rec { tag: Tag; fn view(&self) -> &Tag { &self.tag } }\n"
                "fn main() {\n"
                "    let outer = Rec { tag: Tag { name: String::from(\"o\") } };\n"
                "    let opt: Option<Rec> = Some(Rec { tag: Tag { name: String::from(\"in\") } });\n"
                "    let p = match opt { Some(r) => r.view(), None => outer.view() };\n"
                "    io::println(p.name);\n"
                "}\n",
                encoding="utf-8",
            )
            r1d = self.run_salus("check", str(c1d))
            self.assertEqual(r1d.returncode, 1, r1d.stderr)
            self.assertIn("[E_BORROW]", r1d.stderr)

            # R3-C2: loop yielding &T runs destructor exactly once across all 3 engines
            c2_ok = d / "r3_c2_loop_ok.sal"
            c2_ok.write_text(
                "module m;\n"
                "struct Noisy { tag: String; ~Noisy() { io::println(\"drop\"); } }\n"
                "fn pick(a: &Noisy, b: &Noisy) -> &Noisy { a }\n"
                "fn main() {\n"
                "    let c = Noisy { tag: String::from(\"alpha\") };\n"
                "    let r = loop { break pick(&c, &c); };\n"
                "    io::println(r.tag);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(c2_ok, "alpha\ndrop\n")

            # R3-C2 negative: consuming c while loop-returned ref r is live must fail with E_BORROW
            c2_bad = d / "r3_c2_loop_bad.sal"
            c2_bad.write_text(
                "module m;\n"
                "struct Noisy { tag: String; }\n"
                "fn pick(a: &Noisy, b: &Noisy) -> &Noisy { a }\n"
                "fn consume(n: Noisy) { io::println(n.tag); }\n"
                "fn main() {\n"
                "    let c = Noisy { tag: String::from(\"alpha\") };\n"
                "    let r = loop { break pick(&c, &c); };\n"
                "    consume(c);\n"
                "    io::println(r.tag);\n"
                "}\n",
                encoding="utf-8",
            )
            r2b = self.run_salus("check", str(c2_bad))
            self.assertEqual(r2b.returncode, 1, r2b.stderr)
            self.assertIn("[E_BORROW]", r2b.stderr)

            # R3-L2: concept definition-site check propagates through if/else, clone(), and compound receivers (N4-L1)
            l2_bad = d / "r3_l2_concept_if.sal"
            l2_bad.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn bad<T: Scoreable>(x: &T) -> i32 {\n"
                "    let y = if true { x } else { x };\n"
                "    y.missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            rl2 = self.run_salus("check", str(l2_bad))
            self.assertEqual(rl2.returncode, 1, rl2.stderr)
            self.assertIn("[E_TYPE]", rl2.stderr)

            l1_clone = d / "n4_l1_clone.sal"
            l1_clone.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn bad<T: Scoreable>(x: T) -> i32 {\n"
                "    let y = x.clone();\n"
                "    y.missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_clone = self.run_salus("check", str(l1_clone))
            self.assertEqual(r_clone.returncode, 1, r_clone.stderr)
            self.assertIn("[E_TYPE]", r_clone.stderr)

            l1_compound = d / "n4_l1_compound.sal"
            l1_compound.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn bad<T: Scoreable>(x: &T) -> i32 {\n"
                "    (if true { x } else { x }).missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_comp = self.run_salus("check", str(l1_compound))
            self.assertEqual(r_comp.returncode, 1, r_comp.stderr)
            self.assertIn("[E_TYPE]", r_comp.stderr)

            # N5-L1: Call-result receiver, &mut self violation on &T, and instantiated boundary leak
            n5_call = d / "n5_l1_call.sal"
            n5_call.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn ident<T: Scoreable>(x: &T) -> &T { x }\n"
                "fn bad<T: Scoreable>(x: &T) -> i32 { ident(x).missing() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n5_call = self.run_salus("check", str(n5_call))
            self.assertEqual(r_n5_call.returncode, 1, r_n5_call.stderr)
            self.assertIn("[E_TYPE]", r_n5_call.stderr)

            n5_mut = d / "n5_l1_mut_recv.sal"
            n5_mut.write_text(
                "module m;\n"
                "concept MutScore { fn bump(&mut self) -> i32; }\n"
                "fn bad<T: MutScore>(x: &T) -> i32 { x.bump() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n5_mut = self.run_salus("check", str(n5_mut))
            self.assertEqual(r_n5_mut.returncode, 1, r_n5_mut.stderr)
            self.assertIn("[E_TYPE]", r_n5_mut.stderr)

            n5_leak = d / "n5_l1_concrete_leak.sal"
            n5_leak.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct Metric { v: i32; fn extra(&self) -> i32 { self.v } }\n"
                "impl Scoreable for Metric { fn score(&self) -> i32 { self.v } }\n"
                "fn ident<T: Scoreable>(x: &T) -> &T { x }\n"
                "fn leak<T: Scoreable>(x: &T) -> i32 { ident(x).extra() }\n"
                "fn main() { let m = Metric { v: 1 }; io::println(leak(&m)); }\n",
                encoding="utf-8",
            )
            r_n5_leak = self.run_salus("check", str(n5_leak))
            self.assertEqual(r_n5_leak.returncode, 1, r_n5_leak.stderr)
            self.assertIn("[E_TYPE]", r_n5_leak.stderr)

            # N6-L1(a): var local binding of generic param T allows &mut self concept method across all 3 engines
            n6_var_ok = d / "n6_l1_var_ok.sal"
            n6_var_ok.write_text(
                "module m;\n"
                "concept Counter { fn bump(&mut self) -> i32; }\n"
                "struct Cnt { v: i32; }\n"
                "impl Counter for Cnt { fn bump(&mut self) -> i32 { self.v += 1; self.v } }\n"
                "fn run<T: Counter>(x: T) -> i32 { var y = x; y.bump() }\n"
                "fn main() { let c = Cnt { v: 41 }; io::println(run(c)); }\n",
                encoding="utf-8",
            )
            self.assert_three_engines(n6_var_ok, "42\n")

            # N6-L1(b): calling by-value `self` concept method on `&T` must fail with E_TYPE
            n6_byval = d / "n6_l1_byval.sal"
            n6_byval.write_text(
                "module m;\n"
                "concept Consumable { fn take(self) -> i32; }\n"
                "fn bad<T: Consumable>(x: &T) -> i32 { x.take() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_byval = self.run_salus("check", str(n6_byval))
            self.assertEqual(r_byval.returncode, 1, r_byval.stderr)
            self.assertIn("[E_TYPE]", r_byval.stderr)
            self.assertIn("takes `self` by value", r_byval.stderr)

            # N6-L1(c): calling static concept method with receiver syntax must fail with E_TYPE
            n6_static = d / "n6_l1_static.sal"
            n6_static.write_text(
                "module m;\n"
                "concept Zeroable { fn zero() -> i32; }\n"
                "fn bad<T: Zeroable>(x: &T) -> i32 { x.zero() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_static = self.run_salus("check", str(n6_static))
            self.assertEqual(r_static.returncode, 1, r_static.stderr)
            self.assertIn("[E_TYPE]", r_static.stderr)
            self.assertIn("cannot be called with receiver syntax", r_static.stderr)

            # N7-L1: var binding initialized from &T must NOT promote to &mut self or by-value self
            n7_var_ref = d / "n7_l1_var_ref.sal"
            n7_var_ref.write_text(
                "module m;\n"
                "concept Counter { fn bump(&mut self) -> i32; }\n"
                "fn bad<T: Counter>(x: &T) -> i32 { var y = x; y.bump() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n7_1 = self.run_salus("check", str(n7_var_ref))
            self.assertEqual(r_n7_1.returncode, 1, r_n7_1.stderr)
            self.assertIn("[E_TYPE]", r_n7_1.stderr)

            n7_var_addr = d / "n7_l1_var_addr.sal"
            n7_var_addr.write_text(
                "module m;\n"
                "concept Consumable { fn take(self) -> i32; }\n"
                "fn bad<T: Consumable>(x: T) -> i32 { var y = &x; y.take() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n7_2 = self.run_salus("check", str(n7_var_addr))
            self.assertEqual(r_n7_2.returncode, 1, r_n7_2.stderr)
            self.assertIn("[E_TYPE]", r_n7_2.stderr)
            self.assertIn("takes `self` by value", r_n7_2.stderr)

            # N8-L1: shadowed bindings inside Block / Match / IfLet must NOT leak concept bounds
            n8_shadow_ok = d / "n8_l1_shadow_ok.sal"
            n8_shadow_ok.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct P { v: i32; fn get(&self) -> i32 { self.v } }\n"
                "impl Scoreable for P { fn score(&self) -> i32 { self.v } }\n"
                "fn f<T: Scoreable>(x: &T) -> i32 {\n"
                "    let y = { let x = P { v: 11 }; x };\n"
                "    y.get()\n"
                "}\n"
                "fn g<T: Scoreable>(x: &T, o: P?) -> i32 {\n"
                "    let y = match o { Some(x) => x, None => P { v: 22 } };\n"
                "    y.get()\n"
                "}\n"
                "fn h<T: Scoreable>(x: &T, o: P?) -> i32 {\n"
                "    let y = if let Some(x) = o { x } else { P { v: 33 } };\n"
                "    y.get()\n"
                "}\n"
                "fn main() {\n"
                "    let p = P { v: 1 };\n"
                "    io::println(f(&p));\n"
                "    io::println(g(&p, Some(P { v: 7 })));\n"
                "    io::println(h(&p, None));\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(n8_shadow_ok, "11\n7\n33\n")

            # N8-L1 soundness: unshadowed alias inside block / loop break must STILL be rejected
            n8_block_alias_bad = d / "n8_l1_block_alias_bad.sal"
            n8_block_alias_bad.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn bad<T: Scoreable>(x: &T) -> i32 {\n"
                "    let y = { let z = x; z };\n"
                "    y.missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n8_blk = self.run_salus("check", str(n8_block_alias_bad))
            self.assertEqual(r_n8_blk.returncode, 1, r_n8_blk.stderr)
            self.assertIn("[E_TYPE]", r_n8_blk.stderr)

            n8_loop_bad = d / "n8_l1_loop_bad.sal"
            n8_loop_bad.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn bad<T: Scoreable>(x: &T) -> i32 {\n"
                "    let y = loop { break x; };\n"
                "    y.missing()\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_n8_loop = self.run_salus("check", str(n8_loop_bad))
            self.assertEqual(r_n8_loop.returncode, 1, r_n8_loop.stderr)
            self.assertIn("[E_TYPE]", r_n8_loop.stderr)

            # N8-L2: extern "C" returning invalid UTF-8 (Latin-1 "\xB0C") must fail closed at FFI boundary
            import shutil as _shutil
            cc = _shutil.which("cc") or _shutil.which("clang")
            if cc:
                c_src = d / "n8_l2_ffi.c"
                c_obj = d / "n8_l2_ffi.o"
                c_src.write_text(
                    "const char* salus_test_bad_utf8(void) { return \"\\xB0\" \"C\"; }\n"
                    "const char* salus_test_good_utf8(void) { return \"\\xC2\\xB0\" \"C\"; }\n",
                    encoding="utf-8",
                )
                comp = subprocess.run([cc, "-O2", "-c", str(c_src), "-o", str(c_obj)], capture_output=True, text=True, timeout=30)
                self.assertEqual(comp.returncode, 0, comp.stderr)
                good_sal = d / "n8_l2_good.sal"
                good_exe = d / "n8_l2_good"
                good_sal.write_text(
                    "module m;\n"
                    "extern \"C\" { fn salus_test_good_utf8() -> str; }\n"
                    "fn main() {\n"
                    "    #[safety(\"test valid UTF-8 C string\")]\n"
                    "    unsafe { io::println(salus_test_good_utf8()); }\n"
                    "}\n",
                    encoding="utf-8",
                )
                bg = subprocess.run([str(SALUS), "build", "--link-arg", str(c_obj), "-o", str(good_exe), str(good_sal)], capture_output=True, text=True, timeout=60)
                self.assertEqual(bg.returncode, 0, bg.stderr)
                rg = subprocess.run([str(good_exe)], capture_output=True, text=True, timeout=15)
                self.assertEqual(rg.returncode, 0, rg.stderr)
                self.assertEqual(rg.stdout, "°C\n")

                bad_sal = d / "n8_l2_bad.sal"
                bad_exe = d / "n8_l2_bad"
                bad_sal.write_text(
                    "module m;\n"
                    "extern \"C\" { fn salus_test_bad_utf8() -> str; }\n"
                    "fn main() {\n"
                    "    #[safety(\"test invalid UTF-8 C string fails closed\")]\n"
                    "    unsafe { io::println(salus_test_bad_utf8()); }\n"
                    "}\n",
                    encoding="utf-8",
                )
                bb = subprocess.run([str(SALUS), "build", "--link-arg", str(c_obj), "-o", str(bad_exe), str(bad_sal)], capture_output=True, text=True, timeout=60)
                self.assertEqual(bb.returncode, 0, bb.stderr)
                rb = subprocess.run([str(bad_exe)], capture_output=True, text=True, timeout=15)
                self.assertEqual(rb.returncode, 1, "invalid UTF-8 from extern C must fail closed")
                self.assertIn("[E_RUNTIME]", rb.stderr)
                self.assertIn("invalid UTF-8", rb.stderr)

            # N9-L1: opaque concept-witness probe rejects container/struct-wrapped generic values
            # calling undeclared concrete methods even when called with a concrete struct having that method
            for label, body in (
                ("some", "let o = Some(x); match o { Some(v) => v.get(), None => 0 }"),
                ("tuple", "let t = (x, 1); t.0.get()"),
                ("vec", "var v: Vec<T> = Vec::<T>::new(); v.push(x); v[0].get()"),
                ("box", "let b = Wrap::<T> { item: x }; b.item.get()"),
            ):
                p_bad = d / f"n9_l1_{label}_bad.sal"
                p_bad.write_text(
                    "module m;\n"
                    "concept Scoreable { fn score(&self) -> i32; }\n"
                    "struct Wrap<A> { item: A; }\n"
                    "struct P { v: i32; fn get(&self) -> i32 { self.v } }\n"
                    "impl Scoreable for P { fn score(&self) -> i32 { self.v } }\n"
                    f"fn f<T: Scoreable>(x: T) -> i32 {{ {body} }}\n"
                    "fn main() { let p = P { v: 1 }; io::println(f(p)); }\n",
                    encoding="utf-8",
                )
                r_bad = self.run_salus("check", str(p_bad))
                self.assertEqual(r_bad.returncode, 1, f"N9-L1 {label} bypass must fail check: {r_bad.stderr}")
                self.assertIn("[E_NAME]", r_bad.stderr)
                self.assertIn("has no method `.get()`", r_bad.stderr)

            n9_l1_ok = d / "n9_l1_some_ok.sal"
            n9_l1_ok.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct P { v: i32; fn get(&self) -> i32 { self.v } }\n"
                "impl Scoreable for P { fn score(&self) -> i32 { self.v } }\n"
                "fn f<T: Scoreable>(x: T) -> i32 {\n"
                "    let o = Some(x);\n"
                "    match o { Some(v) => v.score(), None => 0 }\n"
                "}\n"
                "fn main() { let p = P { v: 42 }; io::println(f(p)); }\n",
                encoding="utf-8",
            )
            self.assert_three_engines(n9_l1_ok, "42\n")

            # N9-L2: uncalled concept-bounded and Quantity-bounded generic functions must typecheck bodies
            n9_l2_concept = d / "n9_l2_uncalled_concept.sal"
            n9_l2_concept.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn uncalled<T: Scoreable>(x: &T) -> i32 {\n"
                "    let q: i32 = missing;\n"
                "    x.score() + q\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_l2c = self.run_salus("check", str(n9_l2_concept))
            self.assertEqual(r_l2c.returncode, 1, r_l2c.stderr)
            self.assertIn("[E_NAME]", r_l2c.stderr)

            n9_l2_qty = d / "n9_l2_uncalled_quantity.sal"
            n9_l2_qty.write_text(
                "module m;\n"
                "fn uncalled_q<Q: Quantity>(a: Q) -> Q {\n"
                "    let q: i32 = missing;\n"
                "    a\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_l2q = self.run_salus("check", str(n9_l2_qty))
            self.assertEqual(r_l2q.returncode, 1, r_l2q.stderr)
            self.assertIn("[E_NAME]", r_l2q.stderr)

            n9_l2_ret = d / "n9_l2_uncalled_ret.sal"
            n9_l2_ret.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "fn uncalled<T: Scoreable>(x: &T) -> str { x.score() }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_l2r = self.run_salus("check", str(n9_l2_ret))
            self.assertEqual(r_l2r.returncode, 1, r_l2r.stderr)
            self.assertIn("[E_TYPE]", r_l2r.stderr)

            # N10-L1: method 2nd+ type param concept bounds validated at declaration, call, and probe sites
            n10_l1_unimpl = d / "n10_l1_unimpl.sal"
            n10_l1_unimpl.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct P { v: i32; fn score(&self) -> i32 { self.v } }\n"
                "struct S { k: i32; fn m<T, U: Scoreable>(&self, t: T, x: U) -> i32 { x.score() } }\n"
                "fn main() { let s = S { k: 0 }; io::println(s.m::<i32, P>(1, P { v: 7 })); }\n",
                encoding="utf-8",
            )
            r_10_1a = self.run_salus("check", str(n10_l1_unimpl))
            self.assertEqual(r_10_1a.returncode, 1, r_10_1a.stderr)
            self.assertIn("[E_TYPE]", r_10_1a.stderr)
            self.assertIn("does not implement concept `Scoreable`", r_10_1a.stderr)

            n10_l1_unknown = d / "n10_l1_unknown.sal"
            n10_l1_unknown.write_text(
                "module m;\n"
                "struct S { k: i32; fn m<T, U: NoSuchConcept>(&self, t: T, x: U) -> i32 { 1 } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_10_1b = self.run_salus("check", str(n10_l1_unknown))
            self.assertEqual(r_10_1b.returncode, 1, r_10_1b.stderr)
            self.assertIn("[E_TYPE]", r_10_1b.stderr)

            n10_l1_wrap = d / "n10_l1_wrap.sal"
            n10_l1_wrap.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct P { v: i32; fn get(&self) -> i32 { self.v } }\n"
                "impl Scoreable for P { fn score(&self) -> i32 { self.v } }\n"
                "struct S {\n"
                "    k: i32;\n"
                "    fn m<T, U: Scoreable>(&self, t: T, x: U) -> i32 {\n"
                "        let o = Some(x); match o { Some(v) => v.get(), None => 0 }\n"
                "    }\n"
                "}\n"
                "fn main() { let s = S { k: 0 }; io::println(s.m::<i32, P>(1, P { v: 7 })); }\n",
                encoding="utf-8",
            )
            r_10_1c = self.run_salus("check", str(n10_l1_wrap))
            self.assertEqual(r_10_1c.returncode, 1, r_10_1c.stderr)
            self.assertIn("[E_NAME]", r_10_1c.stderr)

            n10_l1_ok = d / "n10_l1_ok.sal"
            n10_l1_ok.write_text(
                "module m;\n"
                "concept Scoreable { fn score(&self) -> i32; }\n"
                "struct P { v: i32; }\n"
                "impl Scoreable for P { fn score(&self) -> i32 { self.v } }\n"
                "struct S { k: i32; fn m<T, U: Scoreable>(&self, t: T, x: U) -> i32 { x.score() } }\n"
                "fn main() { let s = S { k: 0 }; io::println(s.m::<i32, P>(1, P { v: 7 })); }\n",
                encoding="utf-8",
            )
            self.assert_three_engines(n10_l1_ok, "7\n")

            # N10-L2: generic impl<T> Concept for Struct<T> must validate parameter and return types
            n10_l2_ret = d / "n10_l2_ret.sal"
            n10_l2_ret.write_text(
                "module m;\n"
                "concept Tagable { fn tag(&self) -> str; }\n"
                "struct Envelope<T> { label: str; payload: T; }\n"
                "impl<T> Tagable for Envelope<T> { fn tag(&self) -> i32 { 1 } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_10_2a = self.run_salus("check", str(n10_l2_ret))
            self.assertEqual(r_10_2a.returncode, 1, r_10_2a.stderr)
            self.assertIn("[E_TYPE]", r_10_2a.stderr)
            self.assertIn("expects return type str but got i32", r_10_2a.stderr)

            n10_l2_param = d / "n10_l2_param.sal"
            n10_l2_param.write_text(
                "module m;\n"
                "concept Adder { fn add(&self, x: i32) -> i32; }\n"
                "struct Envelope<T> { payload: T; }\n"
                "impl<T> Adder for Envelope<T> { fn add(&self, x: str) -> i32 { 1 } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_10_2b = self.run_salus("check", str(n10_l2_param))
            self.assertEqual(r_10_2b.returncode, 1, r_10_2b.stderr)
            self.assertIn("[E_TYPE]", r_10_2b.stderr)
            self.assertIn("expects i32 but got str", r_10_2b.stderr)

            # N10-L3: Quantity bound probe uses opaque orthogonal units (never equals mg, never wraps at 6)
            for label, src_txt in (
                ("only_mg", "module m;\nfn only_mg<Q: Quantity>(a: Q) -> f64[mg] { a }\nfn main() {}\n"),
                ("cast_mg", "module m;\nfn cast_mg<Q: Quantity>(a: Q) -> f64[mg] { a as f64[mg] }\nfn main() {}\n"),
                ("mix7", "module m;\nfn mix7<Q0: Quantity, Q1: Quantity, Q2: Quantity, Q3: Quantity, "
                         "Q4: Quantity, Q5: Quantity, Q6: Quantity>(a0: Q0, a1: Q1, a2: Q2, a3: Q3, "
                         "a4: Q4, a5: Q5, a6: Q6) -> Q0 { a0 + a6 }\nfn main() {}\n"),
            ):
                pq = d / f"n10_l3_{label}.sal"
                pq.write_text(src_txt, encoding="utf-8")
                rq = self.run_salus("check", str(pq))
                self.assertEqual(rq.returncode, 1, f"N10-L3 {label} must fail check: {rq.stderr}")
                self.assertIn("[E_UNIT]", rq.stderr)

    def test_generic_entry_constexpr_test_and_supervise_handler_rejected_with_e_type(self) -> None:
        seed_path = ROOT / "tests/fuzz/seeds/check/generic_main_crash.sal"
        self.assertTrue(seed_path.is_file(), f"missing regression fuzz seed: {seed_path}")
        cases = [
            ("generic_main", "module p; fn main<T>() {}\n"),
            ("generic_constexpr_const", "module p; constexpr fn t<T>(x: T) -> T { x } const A: i32 = t(1); fn main() {}\n"),
            ("generic_constexpr_call", "module p; constexpr fn t<T>(x: T) -> T { x } constexpr fn u() -> i32 { t(1) } fn main() {}\n"),
            (
                "generic_supervise_on_fail",
                "module p; async fn w() {} fn f<T>(n: i32) {} "
                "async fn main() { let _ = task::supervise(1, 10, w(), f).await; }\n",
            ),
            ("generic_test_fn", "module p; #[test] fn t<T>() {} fn main() {}\n"),
            ("fuzz_seed_generic_main", seed_path.read_text(encoding="utf-8")),
        ]
        commands = (
            ("check", ("check",)),
            ("run", ("run",)),
            ("test", ("test",)),
            ("emit-llvm", ("emit-llvm",)),
        )
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            for name, src_txt in cases:
                src = d / f"{name}.sal"
                src.write_text(src_txt, encoding="utf-8")
                for cmd_name, cmd_args in commands:
                    with self.subTest(case=name, command=cmd_name):
                        res = self.run_salus(*cmd_args, str(src), cwd=d)
                        self.assertGreater(res.returncode, 0, f"{name} {cmd_name} should exit cleanly > 0: rc={res.returncode}")
                        combined = res.stdout + res.stderr
                        self.assertIn("[E_TYPE]", combined, f"{name} {cmd_name}: {combined}")
                        for forbidden in ("unordered_map::at", "E_TEST_TOOL", "out_of_range", "logic_error"):
                            self.assertNotIn(forbidden, combined, f"{name} {cmd_name}: {combined}")


if __name__ == "__main__":
    unittest.main()
