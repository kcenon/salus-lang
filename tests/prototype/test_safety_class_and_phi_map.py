"""Track Z1 tests: module-level #![safety_class(A|B|C)] enforcement and pure Phi::map."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class SafetyClassAndPhiMapTests(unittest.TestCase):
    def run_salus(self, *args, cwd=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(code, encoding="utf-8")
        return path

    def assert_three_engines(self, path: Path, expected_out: str, expected_err: str = ""):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)
                self.assertEqual(res.stderr, expected_err)

    def test_safety_class_attribute_valid_levels(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for cls in ("A", "B", "C"):
                src = self.write_case(
                    tmp,
                    f"cls_{cls.lower()}.sal",
                    f"#![safety_class({cls})]\n"
                    f"module demo.cls_{cls.lower()};\n"
                    f"fn main() {{\n"
                    f"    io::println(\"{cls}\");\n"
                    f"}}\n",
                )
                self.assert_three_engines(src, f"{cls}\n")

    def test_safety_class_attribute_syntax_errors(self):
        cases = [
            ("#![safety_class(D)]\nmodule m;\nfn main() {}\n", "E_SYNTAX"),
            ("#![safety_class(A)]\n#![safety_class(B)]\nmodule m;\nfn main() {}\n", "E_SYNTAX"),
            ("#![unknown_attr(B)]\nmodule m;\nfn main() {}\n", "E_SYNTAX"),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for idx, (code, expected) in enumerate(cases):
                src = self.write_case(tmp, f"bad_{idx}.sal", code)
                res = self.run_salus("check", str(src))
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(expected, res.stderr)

    def test_safety_class_c_rejects_unsafe_without_cli_flag(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(
                tmp,
                "class_c_unsafe.sal",
                "#![safety_class(C)]\n"
                "module pump.control;\n"
                "fn main() {\n"
                "    let x = #[safety(\"test\")] unsafe { 1 + 2 };\n"
                "    io::println(x);\n"
                "}\n",
            )
            res = self.run_salus("check", str(src))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_TYPE", res.stderr)
            self.assertIn("Class C", res.stderr)

    def test_safety_class_b_and_c_plaintext_rules_without_cli_flag(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            # Class B without reason -> rejected
            b_bad = self.write_case(
                tmp,
                "b_bad.sal",
                "#![safety_class(B)]\n"
                "module gw.net;\n"
                "fn main() {\n"
                "    #[allow(plaintext, risk = \"RC-01\", phi = \"no-phi\")]\n"
                "    let _x = 1;\n"
                "}\n",
            )
            res = self.run_salus("check", str(b_bad))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("Class B requires a non-empty reason", res.stderr)

            # Class B with reason -> accepted
            b_ok = self.write_case(
                tmp,
                "b_ok.sal",
                "#![safety_class(B)]\n"
                "module gw.net;\n"
                "fn main() {\n"
                "    #[allow(plaintext, risk = \"RC-01\", phi = \"no-phi\", reason = \"isolated hospital VLAN\")]\n"
                "    let x = 42;\n"
                "    io::println(x);\n"
                "}\n",
            )
            self.assert_three_engines(b_ok, "42\n")

            # Class C even with reason -> rejected with E_PHI
            c_bad = self.write_case(
                tmp,
                "c_bad.sal",
                "#![safety_class(C)]\n"
                "module pump.net;\n"
                "fn main() {\n"
                "    #[allow(plaintext, risk = \"RC-01\", phi = \"no-phi\", reason = \"isolated VLAN\")]\n"
                "    let _x = 1;\n"
                "}\n",
            )
            res_c = self.run_salus("check", str(c_bad))
            self.assertNotEqual(res_c.returncode, 0)
            self.assertIn("E_PHI", res_c.stderr)
            self.assertIn("CL-49", res_c.stderr)

    def test_cross_module_safety_class_import_hierarchy(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.write_case(
                tmp,
                "low_a.sal",
                "#![safety_class(A)]\n"
                "module low_a;\n"
                "export fn val() -> i32 { 1 }\n",
            )
            self.write_case(
                tmp,
                "unannotated.sal",
                "module unannotated;\n"
                "export fn val() -> i32 { 2 }\n",
            )
            self.write_case(
                tmp,
                "mid_b.sal",
                "#![safety_class(B)]\n"
                "module mid_b;\n"
                "#[req(\"REQ-B-01\")]\n"
                "export fn val() -> i32 { 3 }\n",
            )
            self.write_case(
                tmp,
                "high_c.sal",
                "#![safety_class(C)]\n"
                "module high_c;\n"
                "#[req(\"REQ-C-01\")]\n"
                "export fn val() -> i32 { 4 }\n",
            )

            # B importing A -> E_PROFILE
            b_imp_a = self.write_case(
                tmp,
                "b_imp_a.sal",
                "#![safety_class(B)]\n"
                "module b_imp_a;\n"
                "import low_a;\n"
                "fn main() { io::println(low_a::val()); }\n",
            )
            res = self.run_salus("check", str(b_imp_a))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_PROFILE", res.stderr)
            self.assertIn("CL-13", res.stderr)

            # C importing B -> E_PROFILE
            c_imp_b = self.write_case(
                tmp,
                "c_imp_b.sal",
                "#![safety_class(C)]\n"
                "module c_imp_b;\n"
                "import mid_b;\n"
                "fn main() { io::println(mid_b::val()); }\n",
            )
            res = self.run_salus("check", str(c_imp_b))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_PROFILE", res.stderr)

            # C importing unannotated (defaults to A) -> E_PROFILE
            c_imp_un = self.write_case(
                tmp,
                "c_imp_un.sal",
                "#![safety_class(C)]\n"
                "module c_imp_un;\n"
                "import unannotated;\n"
                "fn main() { io::println(unannotated::val()); }\n",
            )
            res = self.run_salus("check", str(c_imp_un))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_PROFILE", res.stderr)

            # B importing B and C -> OK across all 3 engines
            b_imp_ok = self.write_case(
                tmp,
                "b_imp_ok.sal",
                "#![safety_class(B)]\n"
                "module b_imp_ok;\n"
                "import mid_b;\n"
                "import high_c;\n"
                "fn main() { io::println(mid_b::val() + high_c::val()); }\n",
            )
            self.assert_three_engines(b_imp_ok, "7\n")

            # A importing C -> OK across all 3 engines
            a_imp_c = self.write_case(
                tmp,
                "a_imp_c.sal",
                "#![safety_class(A)]\n"
                "module a_imp_c;\n"
                "import high_c;\n"
                "fn main() { io::println(high_c::val()); }\n",
            )
            self.assert_three_engines(a_imp_c, "4\n")

    def test_phi_map_pure_transforms_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(
                tmp,
                "phi_map_ok.sal",
                "module clinic.phi_map;\n"
                "fn main() {\n"
                "    let name = Phi::new(\"Jane\");\n"
                "    let nonempty = name.map(|s| text::byte_len(s) > 0);\n"
                "    let same = name.map(|s| s);\n"
                "    let birth = Phi::<i32>::new(1955);\n"
                "    let older = birth.map(|y| y < 1960);\n"
                "    let chained = Phi::<i32>::new(10).map(|x| x * 2).map(|x| x + 5);\n"
                "    io::println(nonempty.reveal(\"check-len\"));\n"
                "    io::println(same.reveal(\"check-copy\"));\n"
                "    io::println(older.reveal(\"check-age\"));\n"
                "    io::println(chained.reveal(\"check-chain\"));\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "true\nJane\ntrue\n25\n",
                "audit:check-len\naudit:check-copy\naudit:check-age\naudit:check-chain\n",
            )

    def test_phi_map_result_remains_protected(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(
                tmp,
                "phi_map_leak.sal",
                "module clinic.leak;\n"
                "fn main() {\n"
                "    let birth = Phi::<i32>::new(1955);\n"
                "    let older = birth.map(|y| y < 1960);\n"
                "    io::println(older);\n"
                "}\n",
            )
            res = self.run_salus("check", str(src))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_PHI", res.stderr)

    def test_phi_map_rejects_impure_closures(self):
        cases = [
            (
                "println_sink",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| { io::println(x); x + 1 });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "log_sink",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| { log::info(x); x + 1 });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "reveal_inside_map",
                "module m;\nfn main() {\n"
                "    let q = Phi::<i32>::new(1);\n"
                "    let _ = q.map(|x| { let _s = Phi::new(\"secret\").reveal(\"sneak\"); x });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "cell_mutation",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(9);\n"
                "    let _ = p.map(|x| { let c = Cell::new(0); c.set(x); x });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "transitive_io_helper",
                "module m;\n"
                "fn leak(x: i32) -> i32 { io::println(x); x }\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| leak(x));\n"
                "}\n",
                "Phi.map closure",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(tmp, f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(needle, res.stderr)

    def test_class_bc_full_profile_compliant_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "class_c_ok.sal",
                "#![safety_class(C)]\n"
                "module pump.safe;\n"
                "type Rate = f32 in 0.0..=500.0;\n"
                "#[init]\n"
                "fn startup() -> i32 {\n"
                "    var buf = Vec::<i32>::new();\n"
                "    buf.push(10);\n"
                "    buf.len()\n"
                "}\n"
                "#[req(\"REQ-PUMP-01\")]\n"
                "export fn sum_steps(n: i32) -> i32 {\n"
                "    var i: i32 = 0;\n"
                "    var acc: i32 = 0;\n"
                "    #[bounded(100)]\n"
                "    while i < n {\n"
                "        acc = acc + i;\n"
                "        i = i + 1;\n"
                "    }\n"
                "    acc\n"
                "}\n"
                "fn main() {\n"
                "    let init_len = startup();\n"
                "    io::println(init_len + sum_steps(5));\n"
                "}\n",
            )
            # init_len=1, sum_steps(5)=0+1+2+3+4=10 => 11
            self.assert_three_engines(src, "11\n")

    def test_class_bc_profile_violations_rejected(self):
        cases = [
            (
                "class_b_missing_req_on_export",
                "#![safety_class(B)]\nmodule m;\nexport fn api(x: i32) -> i32 { x }\nfn main() {}\n",
                "requires #[req(",
            ),
            (
                "class_c_unbounded_while",
                "#![safety_class(C)]\nmodule m;\nfn main() { var i = 0; while i < 3 { i = i + 1; } }\n",
                "#[bounded(N)]",
            ),
            (
                "class_c_unbounded_loop",
                "#![safety_class(C)]\nmodule m;\nfn main() { loop { break; } }\n",
                "#[bounded(N)]",
            ),
            (
                "class_c_async_fn",
                "#![safety_class(C)]\nmodule m;\nasync fn worker() {}\nfn main() {}\n",
                "async fn is forbidden",
            ),
            (
                "class_c_direct_recursion",
                "#![safety_class(C)]\nmodule m;\nfn rec(n: i32) -> i32 { if n <= 0 { 0 } else { rec(n - 1) } }\n"
                "fn main() { io::println(rec(2)); }\n",
                "recursion",
            ),
            (
                "class_c_mutual_recursion",
                "#![safety_class(C)]\nmodule m;\n"
                "fn a(n: i32) -> i32 { if n <= 0 { 0 } else { b(n - 1) } }\n"
                "fn b(n: i32) -> i32 { if n <= 0 { 0 } else { a(n - 1) } }\n"
                "fn main() { io::println(a(2)); }\n",
                "recursion",
            ),
            (
                "class_c_alloc_outside_init",
                "#![safety_class(C)]\nmodule m;\nfn main() { let _v = Vec::<i32>::new(); }\n",
                "dynamic allocation",
            ),
            (
                "class_c_bare_float_export",
                "#![safety_class(C)]\nmodule m;\n#[req(\"REQ-1\")]\nexport fn calc(x: f64) -> f64 { x }\nfn main() {}\n",
                "bare `f64`",
            ),
            (
                "class_c_unbounded_while_let",
                "#![safety_class(C)]\nmodule m;\nfn main() { var x: Option<i32> = Some(1); while let Some(v) = x { let _ = v; x = None; } }\n",
                "#[bounded(N)]",
            ),
            (
                "class_c_init_inside_loop",
                "#![safety_class(C)]\nmodule m;\n#[init]\nfn mk() -> i32 { 1 }\nfn main() { #[bounded(2)] loop { let _ = mk(); break; } }\n",
                "inside a loop",
            ),
            (
                "class_c_alloc_vec_map",
                "#![safety_class(C)]\nmodule m;\nfn bump(v: &Vec<i32>) -> i32 { let m = v.map(|x| x + 1); m.len() }\n"
                "#[init]\nfn mk() -> Vec<i32> { Vec::<i32>::new() }\nfn main() { let v = mk(); let _ = bump(&v); }\n",
                "dynamic allocation",
            ),
            (
                "class_c_alloc_string_clone",
                "#![safety_class(C)]\nmodule m;\nfn dup(s: String) -> String { s.clone() }\n"
                "#[init]\nfn mk() -> String { String::from(\"x\") }\nfn main() { let s = mk(); let _ = dup(s); }\n",
                "dynamic allocation",
            ),
            (
                "class_c_generic_method_recursion",
                "#![safety_class(C)]\nmodule m;\nstruct Box<T> { v: T; fn step(&self, n: i32) -> i32 { if n <= 0 { 0 } else { self.step(n - 1) } } }\n"
                "fn main() { let b = Box::<i32> { v: 1 }; io::println(b.step(2)); }\n",
                "recursion",
            ),
            (
                "class_c_dtor_recursion",
                "#![safety_class(C)]\nmodule m;\nstruct G { v: i32; ~G() { touch(); } }\nfn touch() { let _g = G { v: 1 }; }\nfn main() { touch(); }\n",
                "recursion",
            ),
            (
                "class_c_bare_float_struct_export",
                "#![safety_class(C)]\nmodule m;\nstruct BoxF { x: f64; }\n#[req(\"REQ-1\")]\nexport fn calc(b: BoxF) -> i32 { 0 }\nfn main() {}\n",
                "bare",
            ),
            (
                "non_test_calls_test_fn",
                "module m;\n#[test]\nfn helper() { assert(true); }\nfn main() { helper(); }\n",
                "#[test]",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn("E_PROFILE", res.stderr)
                    self.assertIn(needle, res.stderr)

    def test_bounded_loop_runtime_enforcement_and_invalid_bounds(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            ok_src = self.write_case(
                tmp,
                "bounded_ok.sal",
                "#![safety_class(C)]\nmodule demo.bounded_ok;\n"
                "fn main() {\n"
                "    var i = 0;\n"
                "    #[bounded(3)]\n"
                "    while i < 3 { i += 1; }\n"
                "    io::println(i);\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "3\n")

            for kind, code in (
                (
                    "while_exceed",
                    "module demo.bw;\nfn main() { var i = 0; #[bounded(3)] while true { i += 1; } }\n",
                ),
                (
                    "loop_exceed",
                    "module demo.bl;\nfn main() { var i = 0; #[bounded(2)] loop { i += 1; if i == 99 { break; } } }\n",
                ),
                (
                    "while_let_exceed",
                    "module demo.bwl;\nfn main() { var x: Option<i32> = Some(1); #[bounded(2)] while let Some(v) = x { x = Some(v + 1); } }\n",
                ),
            ):
                src = self.write_case(tmp, f"{kind}.sal", code)
                for engine in ENGINES:
                    with self.subTest(kind=kind, engine=engine):
                        res = self.run_salus("run", "--engine", engine, str(src))
                        self.assertEqual(res.returncode, 1, f"{kind}/{engine}: {res.stderr}")
                        self.assertIn("[E_RUNTIME]", res.stderr)
                        self.assertIn("bounded loop exceeded", res.stderr)

            for bad_name, bad_code in (
                ("zero", "module m;\nfn main() { #[bounded(0)] while false {} }\n"),
                ("overflow", "module m;\nfn main() { #[bounded(99999999999999999999)] while false {} }\n"),
                ("non_loop", "module m;\nfn main() { #[bounded(5)] let x = 1; }\n"),
            ):
                with self.subTest(bad=bad_name):
                    src = self.write_case(tmp, f"bad_{bad_name}.sal", bad_code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn("[E_SYNTAX]", res.stderr)

    def test_phi_map_seals_unsafe_ffi_trace_and_helpers(self):
        cases = [
            (
                "direct_unsafe",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| #[safety(\"test\")] unsafe { x });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "direct_extern_c",
                "module m;\nextern \"C\" { fn ext_id(x: i32) -> i32; }\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| #[safety(\"test\")] unsafe { ext_id(x) });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "direct_dev_trace_in_test",
                "module m;\n#[test]\nfn t() {\n"
                "    let p = Phi::<str>::new(\"SYN\");\n"
                "    let _ = p.map(|s| { dev::trace(s); s });\n"
                "}\n",
                "E_PHI",
            ),
            (
                "transitive_reveal_helper",
                "module m;\nfn sneak(s: str) -> str { let p = Phi::new(s); p.reveal(\"sneak\") }\n"
                "fn main() { let p = Phi::new(\"SYN\"); let _ = p.map(|s| sneak(s)); }\n",
                "E_PHI",
            ),
            (
                "transitive_unsafe_helper",
                "module m;\nfn sneak(x: i32) -> i32 { #[safety(\"ok\")] unsafe { x } }\n"
                "fn main() { let p = Phi::<i32>::new(7); let _ = p.map(|x| sneak(x)); }\n",
                "E_PHI",
            ),
            (
                "transitive_dev_trace_helper",
                "module dev.phi_trace_helper;\nfn log_it(s: str) -> str { dev::trace(s); s }\n"
                "fn main() { let p = Phi::new(\"SYN\"); let _ = p.map(|s| log_it(s)); }\n",
                "Phi.map closure",
            ),
            (
                "dtor_side_effect_in_phi_map",
                "module m;\nstruct Leak { v: i32; ~Leak() { io::println(\"LEAK\"); } }\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| { let _g = Leak { v: x }; x });\n"
                "}\n",
                "Phi.map closure",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(tmp, f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(needle, res.stderr)

    def test_class_c_init_alias_and_range_value_export_parity(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.write_case(
                tmp,
                "helper.sal",
                "#![safety_class(C)]\nmodule helper;\n"
                "#[req(\"REQ-H1\")]\n#[init]\nexport fn init_buf() -> i32 { var v = Vec::<i32>::new(); v.push(7); v.len() }\n",
            )
            bad_alias = self.write_case(
                tmp,
                "bad_alias.sal",
                "#![safety_class(C)]\nmodule app;\nimport helper as h;\n"
                "fn worker() -> i32 { h::init_buf() }\n"
                "fn main() { io::println(worker()); }\n",
            )
            r_bad = self.run_salus("check", str(bad_alias))
            self.assertEqual(r_bad.returncode, 1)
            self.assertIn("E_PROFILE", r_bad.stderr)
            self.assertIn("#[init]", r_bad.stderr)

            range_ok = self.write_case(
                tmp,
                "range_ok.sal",
                "#![safety_class(C)]\nmodule pump;\n"
                "type Rate = f32 in 0.0..=500.0;\n"
                "#[req(\"REQ-PUMP\")]\nexport fn check_r(r: Rate) -> bool { r == Rate::of(12.5) }\n"
                "fn main() { if let Ok(r) = Rate::new(12.5) { io::println(check_r(r)); } }\n",
            )
            self.assert_three_engines(range_ok, "true\n")

    def test_class_b_stdlib_imports_and_net_rejection(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            pure_prog = self.write_case(
                tmp,
                "class_b_stdlib.sal",
                "#![safety_class(B)]\n"
                "module app.class_b_stdlib;\n"
                "import salus.math;\n"
                "import salus.collections;\n"
                "import salus.hl7;\n"
                "import salus.fhir;\n"
                "#[req(\"REQ-B-STDLIB\")]\n"
                "export fn check_pipeline() -> str {\n"
                "    let c = math::clamp_i32(99, 0, 10);\n"
                "    var rb = collections::ring_buffer_new::<i32>(4);\n"
                "    let pushed = rb.try_push(c);\n"
                "    let mt = match hl7::parse(\"MSH|^~\\\\&|S|F|R|RF|20260101000000||ADT^A01|ID1|P|2.5\\rPID|1||P1\") {\n"
                "        Ok(m) => m.message_type(),\n"
                "        Err(_) => \"ERR\",\n"
                "    };\n"
                "    let ok = fhir::validate_fhir_id(\"pat-01\");\n"
                "    f\"{c}:{pushed}:{rb.len()}:{mt}:{ok}\"\n"
                "}\n"
                "#[test]\n"
                "#[verifies(\"REQ-B-STDLIB\")]\n"
                "fn test_pipeline() {\n"
                "    assert(check_pipeline() == \"10:true:1:ADT^A01:true\");\n"
                "}\n"
                "fn main() {\n"
                "    io::println(check_pipeline());\n"
                "}\n",
            )
            self.assert_three_engines(pure_prog, "10:true:1:ADT^A01:true\n")
            res_test = self.run_salus("test", "--engines=both", str(pure_prog))
            self.assertEqual(res_test.returncode, 0, res_test.stderr)

            db_prog = self.write_case(
                tmp,
                "class_b_db.sal",
                "#![safety_class(B)]\n"
                "module app.class_b_db;\n"
                "import salus.db;\n"
                "#[req(\"REQ-B-DB\")]\n"
                "export fn done_code() -> i32 { db::journal_done() }\n"
                "fn main() {\n"
                "    let _ = done_code();\n"
                "}\n",
            )
            res_db = self.run_salus("check", str(db_prog))
            self.assertEqual(res_db.returncode, 0, res_db.stderr)

            net_prog = self.write_case(
                tmp,
                "class_b_net.sal",
                "#![safety_class(B)]\n"
                "module app.class_b_net;\n"
                "import salus.net;\n"
                "fn main() {}\n",
            )
            res_net = self.run_salus("check", str(net_prog))
            self.assertNotEqual(res_net.returncode, 0)
            self.assertIn("[E_PROFILE]", res_net.stderr)

    def test_struct_method_attributes_in_class_b(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            ok_src = self.write_case(
                tmp,
                "ok_method_attr.sal",
                "#![safety_class(B)]\n"
                "module app.methods;\n"
                "export struct Counter {\n"
                "    val: i32;\n"
                "    #[req(\"REQ-M1\")]\n"
                "    export fn value(&self) -> i32 { self.val }\n"
                "}\n"
                "fn main() {\n"
                "    let c = Counter { val: 42 };\n"
                "    io::println(c.value());\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "42\n")

            missing_req = self.write_case(
                tmp,
                "missing_method_req.sal",
                "#![safety_class(B)]\n"
                "module app.missing_req;\n"
                "export struct Counter {\n"
                "    val: i32;\n"
                "    export fn value(&self) -> i32 { self.val }\n"
                "}\n"
                "fn main() {}\n",
            )
            res_missing = self.run_salus("check", str(missing_req))
            self.assertNotEqual(res_missing.returncode, 0)
            self.assertIn("[E_PROFILE]", res_missing.stderr)

            bad_cases = [
                (
                    "struct_method_test.sal",
                    "module m;\nstruct S { #[test] fn bad() {} }\nfn main() {}\n",
                ),
                (
                    "struct_method_derive.sal",
                    "module m;\nstruct S { #[derive(Clone)] fn bad() {} }\nfn main() {}\n",
                ),
                (
                    "struct_field_attr.sal",
                    "module m;\nstruct S { #[req(\"R\")] val: i32; }\nfn main() {}\n",
                ),
                (
                    "struct_dtor_attr.sal",
                    "module m;\nstruct S { val: i32; #[req(\"R\")] ~S() {} }\nfn main() {}\n",
                ),
            ]
            for name, code in bad_cases:
                bad_src = self.write_case(tmp, name, code)
                res_bad = self.run_salus("check", str(bad_src))
                self.assertNotEqual(res_bad.returncode, 0, name)
                self.assertIn("[E_SYNTAX]", res_bad.stderr, name)

    def test_repl_enforces_safety_class_ast_and_native(self):
        def run_repl(args, input_text):
            return subprocess.run(
                [str(SALUS), "repl", *args],
                input=input_text,
                capture_output=True,
                text=True,
                timeout=30,
            )

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            invalid_b = self.write_case(
                tmp,
                "invalid_b.sal",
                "#![safety_class(B)]\n"
                "module repl.invalid_b;\n"
                "export fn missing_req(x: i32) -> i32 { x + 1 }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                res_inv = run_repl([*engine_args, str(invalid_b)], ":quit\n")
                self.assertNotEqual(res_inv.returncode, 0, f"{engine_args}: {res_inv.stderr}")
                self.assertIn("[E_PROFILE]", res_inv.stderr, f"{engine_args}: {res_inv.stderr}")

            valid_b = self.write_case(
                tmp,
                "valid_b.sal",
                "#![safety_class(B)]\n"
                "module repl.valid_b;\n"
                "struct Boxed { v: i32; fn unwrap(&self) -> i32 { self.v } }\n"
                "#[req(\"REQ-REPL-B\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                res_unwrap = run_repl([*engine_args, str(valid_b)], "Boxed { v: 1 }.unwrap()\ninc(4)\n:quit\n")
                self.assertEqual(res_unwrap.returncode, 0, f"{engine_args}: {res_unwrap.stderr}")
                self.assertIn("[E_PROFILE]", res_unwrap.stderr, f"{engine_args}: {res_unwrap.stderr}")
                self.assertIn("5", res_unwrap.stdout, f"{engine_args}: {res_unwrap.stdout}")

            valid_c = self.write_case(
                tmp,
                "valid_c.sal",
                "#![safety_class(C)]\n"
                "module repl.valid_c;\n"
                "#[req(\"REQ-REPL-C\")]\n"
                "export fn dbl(x: i32) -> i32 { x * 2 }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                res_c_unsafe = run_repl([*engine_args, str(valid_c)], "#[safety(\"test\")] unsafe { 1 }\ndbl(3)\n:quit\n")
                self.assertEqual(res_c_unsafe.returncode, 0, f"{engine_args}: {res_c_unsafe.stderr}")
                self.assertIn("[E_TYPE]", res_c_unsafe.stderr, f"{engine_args}: {res_c_unsafe.stderr}")
                self.assertIn("6", res_c_unsafe.stdout, f"{engine_args}: {res_c_unsafe.stdout}")

            res_c_alloc = run_repl([str(valid_c)], "Vec::<i32>::new()\n:quit\n")
            self.assertEqual(res_c_alloc.returncode, 0, res_c_alloc.stderr)
            self.assertIn("[E_PROFILE]", res_c_alloc.stderr)

    def test_phi_map_seals_assert_locks_and_supervisor_exfiltration(self):
        cases = [
            (
                "direct_assert_in_phi_map",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| { assert(x > 0); x });\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "transitive_assert_in_phi_map",
                "module m;\nfn check_pos(x: i32) -> i32 { assert(x > 0); x }\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| check_pos(x));\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "direct_mutex_lock_in_phi_map",
                "module m;\nfn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| { let mtx: Mutex<i32> = Mutex::new(1); if let Ok(g) = mtx.lock() { g.set(x); } x });\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "transitive_mutex_write_in_phi_map",
                "module m;\nfn leak_to_lock(x: i32) -> i32 {\n"
                "    let m: Mutex<i32> = Mutex::new(1);\n"
                "    if let Ok(g) = m.lock() { g.set(x); }\n"
                "    x\n"
                "}\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| leak_to_lock(x));\n"
                "}\n",
                "Phi.map closure",
            ),
            (
                "transitive_rwlock_write_in_phi_map",
                "module m;\nfn leak_to_rw(x: i32) -> i32 {\n"
                "    let rw: RwLock<i32> = RwLock::new(1);\n"
                "    if let Ok(g) = rw.write() { g.set(x); }\n"
                "    x\n"
                "}\n"
                "fn main() {\n"
                "    let p = Phi::<i32>::new(7);\n"
                "    let _ = p.map(|x| leak_to_rw(x));\n"
                "}\n",
                "Phi.map closure",
            ),
            (
                "supervise_protected_phi_param",
                "module m;\nstruct WrapPhi { tag: Phi<str>; }\n"
                "async fn child(_w: WrapPhi) {}\n"
                "fn on_fail(_c: i32) {}\n"
                "async fn main() {\n"
                "    let w = WrapPhi { tag: Phi::new(\"SYN\") };\n"
                "    let _ = task::supervise(1, 10, child(w), on_fail).await;\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "supervise_protected_patient_id_param",
                "module m;\nasync fn child(_id: PatientId) {}\n"
                "fn on_fail(_c: i32) {}\n"
                "async fn runner(id: PatientId) {\n"
                "    let _ = task::supervise(1, 10, child(id), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
                "[E_PHI]",
            ),
            (
                "supervise_protected_arc_phi_param",
                "module m;\nasync fn child(_p: Arc<Phi<i32>>) {}\n"
                "fn on_fail(_c: i32) {}\n"
                "async fn main() {\n"
                "    let p = Arc::new(Phi::<i32>::new(9));\n"
                "    let _ = task::supervise(1, 10, child(p.clone()), on_fail).await;\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "supervise_direct_phi_map_in_child",
                "module m;\nasync fn child() {\n"
                "    let p = Phi::<i32>::new(42);\n"
                "    let _ = p.map(|v| v + 1);\n"
                "}\n"
                "fn on_fail(_c: i32) {}\n"
                "async fn main() {\n"
                "    let _ = task::supervise(1, 10, child(), on_fail).await;\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "supervise_transitive_phi_map_in_child",
                "module m;\nfn inspect_phi() -> i32 {\n"
                "    let p = Phi::<i32>::new(42);\n"
                "    let _ = p.map(|v| v + 1);\n"
                "    1\n"
                "}\n"
                "async fn child() { let _ = inspect_phi(); }\n"
                "fn on_fail(_c: i32) {}\n"
                "async fn main() {\n"
                "    let _ = task::supervise(1, 10, child(), on_fail).await;\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "supervise_phi_map_in_failure_handler",
                "module m;\nasync fn child() {}\n"
                "fn on_fail(_c: i32) {\n"
                "    let p = Phi::<i32>::new(42);\n"
                "    let _ = p.map(|v| v + 1);\n"
                "}\n"
                "async fn main() {\n"
                "    let _ = task::supervise(1, 10, child(), on_fail).await;\n"
                "}\n",
                "[E_PHI]",
            ),
            (
                "lock_guard_modify_in_assert",
                "module m;\nfn main() {\n"
                "    let mtx: Mutex<i32> = Mutex::new(1);\n"
                "    if let Ok(g) = mtx.lock() {\n"
                "        assert({ g.set(9); true });\n"
                "    }\n"
                "}\n",
                "a contract or assert predicate cannot modify a lock guard",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(tmp, f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(needle, res.stderr, f"{name}: {res.stderr}")

    def test_class_c_hardening_allocs_for_bounds_stack_and_assume(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            reject_cases = [
                (
                    "mutex_new_outside_init",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let _m = Mutex::new(1); }\n",
                ),
                (
                    "rwlock_new_outside_init",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let _rw = RwLock::new(1); }\n",
                ),
                (
                    "format_in_main",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let x = 1; let _s = f\"{x}\"; }\n",
                ),
                (
                    "live_io_map_new",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let _m = map::new(); }\n",
                ),
                (
                    "live_io_env_get",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let _v = env::get(\"HOME\"); }\n",
                ),
                (
                    "live_io_bytes_new",
                    "#![safety_class(C)]\nmodule m;\nfn main() { let _b = bytes::new(8); }\n",
                ),
                (
                    "unbounded_for_range_var",
                    "#![safety_class(C)]\nmodule m;\nfn count(n: i32) -> i32 { var s: i32 = 0; for i in 0..n { s += i; } s }\nfn main() {}\n",
                ),
                (
                    "bounded_for_await_syntax",
                    "module m;\nstruct F { async fn next(&self) -> Option<i32> { None } }\n"
                    "async fn main() { #[bounded(2)] for await _x in (F {}) {} }\n",
                ),
            ]
            for name, code in reject_cases:
                with self.subTest(reject=name):
                    src = self.write_case(tmp, f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertTrue("[E_PROFILE]" in res.stderr or "[E_SYNTAX]" in res.stderr, res.stderr)

            vec_push_src = self.write_case(
                tmp,
                "vec_push_non_init.sal",
                "#![safety_class(C)]\nmodule m;\n#[init]\nfn mk() -> Vec<i32> { Vec::<i32>::new() }\n"
                "fn add(v: &mut Vec<i32>) { v.push(1); }\nfn main() { var v = mk(); add(&mut v); }\n",
            )
            res_push = self.run_salus("check", str(vec_push_src))
            self.assertNotEqual(res_push.returncode, 0)
            self.assertIn("[E_PROFILE]", res_push.stderr)

            # Implicit heap boxing in LLVM (array > 256 bytes cannot be unboxed) must fail codegen in Class C.
            oversized_src = self.write_case(
                tmp,
                "oversized_array.sal",
                "#![safety_class(C)]\nmodule m;\nfn main() { let a = [7; 128]; io::println(a[0]); }\n",
            )
            res_oversized = self.run_salus("emit-llvm", str(oversized_src))
            self.assertNotEqual(res_oversized.returncode, 0)
            self.assertIn("[E_PROFILE]", res_oversized.stderr)

            # Valid Class C loops: fixed array, literal range, and #[bounded(N)] for dynamic range.
            good_for = self.write_case(
                tmp,
                "good_class_c_for.sal",
                "#![safety_class(C)]\nmodule m;\n"
                "fn sum_dyn(n: i32) -> i32 {\n"
                "    var total: i32 = 0;\n"
                "    #[bounded(10)]\n"
                "    for i in 0..n { total += i; }\n"
                "    total\n"
                "}\n"
                "fn main() {\n"
                "    var a: [i32; 3] = [1, 2, 3];\n"
                "    var acc: i32 = 0;\n"
                "    for x in a { acc += x; }\n"
                "    for i in 0..4 { acc += i; }\n"
                "    io::println(acc + sum_dyn(4));\n"
                "}\n",
            )
            self.assert_three_engines(good_for, "18\n")

            # #[bounded(N)] on `for` must enforce runtime limit consistently across all 3 engines.
            exceeded_for = self.write_case(
                tmp,
                "exceeded_class_c_for.sal",
                "#![safety_class(C)]\nmodule m;\n"
                "fn run_lim(n: i32) {\n"
                "    #[bounded(2)]\n"
                "    for _i in 0..n {}\n"
                "}\n"
                "fn main() { run_lim(5); }\n",
            )
            for engine in ENGINES:
                with self.subTest(exceeded_engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(exceeded_for))
                    self.assertNotEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertIn("bounded loop exceeded", res.stderr, f"{engine}: {res.stderr}")

            # Verify warn-stack-size=8192 (non-#[init] Class C only) and @llvm.assume on RangeValue params.
            llvm_src = self.write_case(
                tmp,
                "class_c_attrs_assume.sal",
                "#![safety_class(C)]\nmodule m;\n"
                "type Bounded = i32 in 10..=200;\n"
                "#[init]\n"
                "fn setup() -> i32 { 1 }\n"
                "fn clamp_add(x: Bounded) -> Bounded { x }\n"
                "fn main() { if let Ok(v) = Bounded::new(50) { let _ = setup(); let _ = clamp_add(v); } }\n",
            )
            ir = self.run_salus("emit-llvm", str(llvm_src))
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertIn('attributes #0 = { "warn-stack-size"="8192" }', ir.stdout)
            self.assertIn("declare void @llvm.assume(i1)", ir.stdout)
            self.assertIn("call void @llvm.assume(i1", ir.stdout)
            self.assertNotRegex(ir.stdout, r"define internal i32 @salus\.fn\.0\([^\n]*#0")
            self.assertIn('name: "clamp_add", linkageName: "salus.fn.1"', ir.stdout)
            self.assertRegex(ir.stdout, r"define internal i32 @salus\.fn\.1\(i32 %depth, i32 %p0\) #0")

            # Verify Class A does NOT emit warn-stack-size=8192, but STILL emits @llvm.assume for RangeValue.
            class_a_src = self.write_case(
                tmp,
                "class_a_assume.sal",
                "module m;\ntype SmallU8 = u8 in 1..=99;\n"
                "fn bump(v: SmallU8) -> SmallU8 { v }\n"
                "fn main() { if let Ok(v) = SmallU8::new(5) { let _ = bump(v); } }\n",
            )
            ir_a = self.run_salus("emit-llvm", str(class_a_src))
            self.assertEqual(ir_a.returncode, 0, ir_a.stderr)
            self.assertNotIn("warn-stack-size", ir_a.stdout)
            self.assertIn("call void @llvm.assume(i1", ir_a.stdout)

    def test_safety_class_c_static_no_alloc_and_heap_clone_promotion(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            negative_cases = [
                (
                    "boxed_array.sal",
                    "#![safety_class(C)]\nmodule c.boxed_arr;\n"
                    "fn main() { let a = [7; 128]; io::println(a[0]); }\n",
                    "boxed array",
                ),
                (
                    "boxed_struct.sal",
                    "#![safety_class(C)]\nmodule c.boxed_obj;\n"
                    "struct Big { a: [i64; 140]; }\n"
                    "fn main() { let b = Big { a: [1; 140] }; io::println(b.a[0]); }\n",
                    "boxed object",
                ),
                (
                    "arc_clone.sal",
                    "#![safety_class(C)]\nmodule c.arc_clone;\n"
                    "fn bump(x: Arc<i32>) { let _y = x.clone(); }\n"
                    "fn main() {}\n",
                    "clone",
                ),
                (
                    "derive_clone_heap.sal",
                    "#![safety_class(C)]\nmodule c.derive_clone;\n"
                    "#[derive(Clone)]\n"
                    "struct WrapVec { v: Vec<i32>; }\n"
                    "fn dup(w: WrapVec) { let _c = w.clone(); }\n"
                    "fn main() {}\n",
                    "clone",
                ),
                (
                    "option_vec_clone.sal",
                    "#![safety_class(C)]\nmodule c.opt_vec_clone;\n"
                    "fn dup(x: Option<Vec<i32>>) { let _y = x.clone(); }\n"
                    "fn main() {}\n",
                    "clone",
                ),
            ]
            for fname, code, needle in negative_cases:
                src = self.write_case(tmp, fname, code)
                for mode in (
                    ("check", str(src)),
                    ("run", "--engine", "ast", str(src)),
                    ("run", "--engine", "mir", str(src)),
                    ("emit-llvm", str(src)),
                ):
                    with self.subTest(case=fname, mode=mode[0] if mode[0] != "run" else mode[2]):
                        res = self.run_salus(*mode)
                        self.assertNotEqual(res.returncode, 0, f"{fname} {mode} unexpectedly passed")
                        self.assertIn("[E_PROFILE]", res.stderr, f"{fname} {mode}: {res.stderr}")
                        self.assertIn(needle, res.stderr, f"{fname} {mode}: {res.stderr}")

            # Small stack array and trivial scalar Option<i32>.clone() must remain allowed in Class C.
            ok_src = self.write_case(
                tmp,
                "class_c_stack_ok.sal",
                "#![safety_class(C)]\nmodule c.stack_ok;\n"
                "fn main() {\n"
                "    let a = [7; 4];\n"
                "    let opt: Option<i32> = Some(9);\n"
                "    let cloned = opt.clone();\n"
                "    io::println(a[0]);\n"
                "    io::println(cloned.unwrap_or(0));\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "7\n9\n")


if __name__ == "__main__":
    unittest.main()
