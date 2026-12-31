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
                "    let nonempty = name.clone().map(|s| text::byte_len(s) > 0);\n"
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

            # Implicit heap boxing in LLVM (array > 8192 bytes cannot be unboxed) must fail codegen in Class C.
            oversized_src = self.write_case(
                tmp,
                "oversized_array.sal",
                "#![safety_class(C)]\nmodule m;\nfn main() { let a = [7; 2049]; io::println(a[0]); }\n",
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
                    "fn main() { let a = [7; 2049]; io::println(a[0]); }\n",
                    "boxed array",
                ),
                (
                    "boxed_struct.sal",
                    "#![safety_class(C)]\nmodule c.boxed_obj;\n"
                    "struct Big { a: [i64; 1025]; }\n"
                    "fn main() { let b = Big { a: [1; 1025] }; io::println(b.a[0]); }\n",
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

    def test_safety_class_c_unboxed_raii_and_stack_arrays(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            raii_src = self.write_case(
                tmp,
                "class_c_raii.sal",
                "#![safety_class(C)]\nmodule c.raii;\n"
                "struct Leaf {\n"
                "    id: i32;\n"
                "    ~Leaf() { io::println(self.id); }\n"
                "}\n"
                "struct Pair {\n"
                "    a: Leaf;\n"
                "    b: Leaf;\n"
                "    ~Pair() { io::println(100); }\n"
                "}\n"
                "enum ErrUnused { Bad(Leaf) }\n"
                "fn make_res(ok: bool) -> Result<Leaf, ErrUnused> {\n"
                "    if ok { Ok(Leaf { id: 42 }) } else { Err(ErrUnused::Bad(Leaf { id: 9 })) }\n"
                "}\n"
                "fn check_cond(move_first: bool, a: Leaf, b: Leaf) -> i32 {\n"
                "    let picked = if move_first { a } else { b };\n"
                "    picked.id\n"
                "}\n"
                "fn propagate(ok: bool) -> Result<i32, ErrUnused> {\n"
                "    let l = make_res(ok)?;\n"
                "    Ok(l.id)\n"
                "}\n"
                "fn sum_buf(buf: &[i32]) -> i32 {\n"
                "    if let Some(a) = buf.get(0) {\n"
                "        if let Some(b) = buf.get(99) { return a + b; }\n"
                "    }\n"
                "    0\n"
                "}\n"
                "fn main() {\n"
                "    let arr: [i32; 100] = [5; 100];\n"
                "    let arr128: [i32; 128] = [7; 128];\n"
                "    io::println(sum_buf(&arr) + arr128[127]);\n"
                "    { let _p = Pair { a: Leaf { id: 1 }, b: Leaf { id: 2 } }; }\n"
                "    io::println(check_cond(true, Leaf { id: 11 }, Leaf { id: 22 }));\n"
                "    if let Ok(v) = propagate(true) { io::println(v); }\n"
                "    if let Err(ErrUnused::Bad(e)) = propagate(false) { io::println(e.id); }\n"
                "}\n",
            )
            expected = "17\n100\n2\n1\n11\n22\n11\n42\n42\n9\n9\n"
            self.assert_three_engines(raii_src, expected)

            rel_ir = self.run_salus("emit-llvm", "--release", str(raii_src))
            self.assertEqual(rel_ir.returncode, 0, rel_ir.stderr)
            for forbidden in ("@salus_owned_new", "@salus_owned_cell", "@salus_owned_drop"):
                self.assertNotIn(forbidden, rel_ir.stdout)
            self.assertIn("getelementptr inbounds", rel_ir.stdout)

            rel_bin = tmp / "class_c_raii_rel"
            rb = self.run_salus("build", "--release", "-o", str(rel_bin), str(raii_src))
            self.assertEqual(rb.returncode, 0, rb.stderr)
            rr = subprocess.run([str(rel_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual((rr.returncode, rr.stdout, rr.stderr), (0, expected, ""))

            san_bin = tmp / "class_c_raii_san"
            sb = self.run_salus("build", "--sanitize-native", "-o", str(san_bin), str(raii_src))
            self.assertEqual(sb.returncode, 0, sb.stderr)
            sr = subprocess.run([str(san_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual((sr.returncode, sr.stdout, sr.stderr), (0, expected, ""))

    def test_pre_typecheck_profile_bans_repl_boxing_and_emit_llvm_release(self):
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
            # Class B and Class C report E_PROFILE (not E_NAME) on Option.unwrap/expect and panic().
            for cls in ("B", "C"):
                for tag, body_line in (
                    ("unwrap", "    let _ = Option::Some(1).unwrap();\n"),
                    ("expect", "    let _ = Option::Some(1).expect(\"msg\");\n"),
                    ("panic", "    panic(\"boom\");\n"),
                ):
                    src = self.write_case(
                        tmp,
                        f"pre_{cls}_{tag}.sal",
                        f"#![safety_class({cls})]\n"
                        f"module pre_{cls.lower()}_{tag};\n"
                        "fn main() {\n"
                        f"{body_line}"
                        "}\n",
                    )
                    for cmd in (("check", str(src)), ("check", "--max-errors", "5", str(src))):
                        res = self.run_salus(*cmd)
                        self.assertNotEqual(res.returncode, 0, f"{cls} {tag}")
                        self.assertIn("[E_PROFILE]", res.stderr, f"{cls} {tag}: {res.stderr}")
                        self.assertNotIn("[E_NAME]", res.stderr, f"{cls} {tag}: {res.stderr}")

            # #[test] and #[test_only] functions remain exempt from pre-typecheck Class B/C panic bans,
            # while product code calling a custom .unwrap() is still rejected with E_PROFILE.
            test_ok = self.write_case(
                tmp,
                "pre_test_exempt.sal",
                "#![safety_class(B)]\n"
                "module pre_test_exempt;\n"
                "struct BoxVal { x: i32; fn unwrap(&self) -> i32 { self.x } }\n"
                "#[test_only]\n"
                "fn helper_ok() -> i32 {\n"
                "    let v = BoxVal { x: 7 };\n"
                "    v.unwrap()\n"
                "}\n"
                "#[test]\n"
                "fn test_ok() {\n"
                "    let v = BoxVal { x: 7 };\n"
                "    assert(helper_ok() == 7 && v.unwrap() == 7);\n"
                "}\n"
                "fn main() {\n"
                "    io::println(1);\n"
                "}\n",
            )
            self.assert_three_engines(test_ok, "1\n")

            prod_bad = self.write_case(
                tmp,
                "pre_prod_unwrap.sal",
                "#![safety_class(B)]\n"
                "module pre_prod_unwrap;\n"
                "struct BoxVal { x: i32; fn unwrap(&self) -> i32 { self.x } }\n"
                "fn main() {\n"
                "    let v = BoxVal { x: 7 };\n"
                "    io::println(v.unwrap());\n"
                "}\n",
            )
            res_prod = self.run_salus("check", str(prod_bad))
            self.assertNotEqual(res_prod.returncode, 0)
            self.assertIn("[E_PROFILE]", res_prod.stderr)

            # check --safety-class B --max-errors 5 on a file without #![safety_class] reports E_PROFILE.
            cli_b = self.write_case(
                tmp,
                "cli_b_max_err.sal",
                "module cli.b_max_err;\n"
                "fn main() {\n"
                "    let _ = Option::Some(1).unwrap();\n"
                "}\n",
            )
            res_max = self.run_salus("check", "--safety-class", "B", "--max-errors", "5", str(cli_b))
            self.assertNotEqual(res_max.returncode, 0)
            self.assertIn("[E_PROFILE]", res_max.stderr)
            self.assertNotIn("[E_NAME]", res_max.stderr)

            # AST and Native REPL module loading enforce pre-typecheck bans identically.
            repl_bad_mod = self.write_case(
                tmp,
                "repl_load_bad.sal",
                "#![safety_class(B)]\n"
                "module repl.load_bad;\n"
                "export fn bad() -> i32 { Option::Some(1).unwrap() }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                r_load = run_repl([*engine_args, str(repl_bad_mod)], ":quit\n")
                self.assertNotEqual(r_load.returncode, 0, f"{engine_args}: {r_load.stderr}")
                self.assertIn("[E_PROFILE]", r_load.stderr, r_load.stderr)

            # run --record with --safety-class enforces profile bans before recording/execution.
            rec_b = self.write_case(
                tmp,
                "rec_cli_c.sal",
                "module rec.cli_c;\n"
                "fn main() {\n"
                "    let _ = Option::Some(1).unwrap();\n"
                "}\n",
            )
            for rec_engine in ("ast", "mir"):
                rec_out = tmp / f"out_{rec_engine}.salrec"
                r_rec = self.run_salus(
                    "run", "--engine", rec_engine, "--safety-class", "C", "--record", str(rec_out), str(rec_b)
                )
                self.assertNotEqual(r_rec.returncode, 0, f"{rec_engine}: {r_rec.stderr}")
                self.assertIn("[E_PROFILE]", r_rec.stderr, r_rec.stderr)
                self.assertFalse(rec_out.exists(), f"{rec_out} must not be written")

            # Class C closure static boxing is rejected across check, AST, MIR, build, emit-llvm, and REPL.
            closure_c = self.write_case(
                tmp,
                "class_c_closure_box.sal",
                "#![safety_class(C)]\n"
                "module c.closure_box;\n"
                "fn main() {\n"
                "    let f = |x: i32| -> i32 {\n"
                "        let a: [i32; 2049] = [x; 2049];\n"
                "        a[0]\n"
                "    };\n"
                "    io::println(f(7));\n"
                "}\n",
            )
            for mode in (
                ("check", str(closure_c)),
                ("run", "--engine", "ast", str(closure_c)),
                ("run", "--engine", "mir", str(closure_c)),
                ("emit-llvm", str(closure_c)),
                ("build", "-o", str(tmp / "closure_c_bin"), str(closure_c)),
            ):
                res_cl = self.run_salus(*mode)
                self.assertNotEqual(res_cl.returncode, 0, f"{mode} unexpectedly passed")
                self.assertIn("[E_PROFILE]", res_cl.stderr, f"{mode}: {res_cl.stderr}")

            # Type-dependent heap allocation inside checked closure bodies (e.g. Vec.clone()) is rejected in Class C.
            closure_clone_c = self.write_case(
                tmp,
                "class_c_closure_clone.sal",
                "#![safety_class(C)]\n"
                "module c.closure_clone;\n"
                "#[init]\n"
                "fn mk() -> Vec<i32> { Vec::<i32>::new() }\n"
                "fn main() {\n"
                "    let f = |xs: Vec<i32>| -> i32 {\n"
                "        let c = xs.clone();\n"
                "        c.len()\n"
                "    };\n"
                "    io::println(f(mk()));\n"
                "}\n",
            )
            for mode in (
                ("check", str(closure_clone_c)),
                ("run", "--engine", "ast", str(closure_clone_c)),
                ("run", "--engine", "mir", str(closure_clone_c)),
                ("emit-llvm", str(closure_clone_c)),
                ("build", "-o", str(tmp / "closure_clone_bin"), str(closure_clone_c)),
            ):
                res_clc = self.run_salus(*mode)
                self.assertNotEqual(res_clc.returncode, 0, f"{mode} unexpectedly passed")
                self.assertIn("[E_PROFILE]", res_clc.stderr, f"{mode}: {res_clc.stderr}")

            # Immediately invoked closure calling Vec.clone() and #[init] generic with boxed parameter default.
            for fname, code in (
                (
                    "class_c_iife_clone.sal",
                    "#![safety_class(C)]\n"
                    "module c.iife_clone;\n"
                    "#[init]\n"
                    "fn mk() -> Vec<i32> { Vec::<i32>::new() }\n"
                    "fn main() {\n"
                    "    let n = (|xs: Vec<i32>| -> i32 {\n"
                    "        let c = xs.clone();\n"
                    "        c.len()\n"
                    "    })(mk());\n"
                    "    io::println(n);\n"
                    "}\n",
                ),
                (
                    "class_c_init_gen_default.sal",
                    "#![safety_class(C)]\n"
                    "module c.init_gen_default;\n"
                    "#[init]\n"
                    "fn init_bad<T>(x: T, pad: [i32; 2049] = [0; 2049]) -> T {\n"
                    "    let _p = pad;\n"
                    "    x\n"
                    "}\n"
                    "fn main() {\n"
                    "    io::println(init_bad::<i32>(1));\n"
                    "}\n",
                ),
            ):
                bad_src = self.write_case(tmp, fname, code)
                for mode in (
                    ("check", str(bad_src)),
                    ("run", "--engine", "ast", str(bad_src)),
                    ("run", "--engine", "mir", str(bad_src)),
                    ("emit-llvm", str(bad_src)),
                    ("build", "-o", str(tmp / f"{fname}_bin"), str(bad_src)),
                ):
                    res_bad = self.run_salus(*mode)
                    self.assertNotEqual(res_bad.returncode, 0, f"{fname} {mode} unexpectedly passed")
                    self.assertIn("[E_PROFILE]", res_bad.stderr, f"{fname} {mode}: {res_bad.stderr}")

            # Module-level constant initializers trigger pre-typecheck E_PROFILE (not E_TYPE).
            for cls in ("B", "C"):
                const_bad = self.write_case(
                    tmp,
                    f"pre_{cls}_const_unwrap.sal",
                    f"#![safety_class({cls})]\n"
                    f"module pre_{cls.lower()}_const;\n"
                    "const BAD: i32 = Option::Some(1).unwrap();\n"
                    "fn main() { io::println(BAD); }\n",
                )
                res_const = self.run_salus("check", str(const_bad))
                self.assertNotEqual(res_const.returncode, 0, cls)
                self.assertIn("[E_PROFILE]", res_const.stderr, res_const.stderr)
                self.assertNotIn("[E_TYPE]", res_const.stderr, res_const.stderr)

            # REPL pre-typecheck E_PROFILE, Class C closure boxing, and Class C generic specialization boxing.
            repl_c = self.write_case(
                tmp,
                "repl_class_c_box.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_box;\n"
                "struct BigC { a: [i64; 1025]; }\n"
                "#[req(\"REQ-C-GEN\")]\n"
                "export fn make_box<T>(x: T) -> [T; 2049] { [x; 2049] }\n"
                "#[req(\"REQ-C-DEF\")]\n"
                "export fn with_big_default<T>(x: T, pad: [i32; 2049] = [0; 2049]) -> T { x }\n"
                "#[req(\"REQ-C-STR\")]\n"
                "export fn label<T>(x: T) -> str { let _a = [x; 2049]; \"ok\" }\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                r_pre = run_repl([*engine_args, str(repl_c)], "Option::Some(1).unwrap()\ninc(2)\n:quit\n")
                self.assertEqual(r_pre.returncode, 0, r_pre.stderr)
                self.assertIn("[E_PROFILE]", r_pre.stderr, r_pre.stderr)
                self.assertNotIn("[E_NAME]", r_pre.stderr, r_pre.stderr)
                self.assertIn("3", r_pre.stdout, r_pre.stdout)

                r_box = run_repl(
                    [*engine_args, str(repl_c)],
                    "let small: [i32; 4] = [7; 4]\n"
                    "let arr = [7; 2049]\n"
                    "let big = BigC { a: [1; 1025] }\n"
                    "let gen = make_box::<i32>(7)\n"
                    "let gen2 = make_box::<i32>(7)\n"
                    "let gd = with_big_default::<i32>(7)\n"
                    "inc(small[0])\n:quit\n",
                )
                self.assertEqual(r_box.returncode, 0, r_box.stderr)
                self.assertEqual(r_box.stderr.count("[E_PROFILE]"), 5, r_box.stderr)
                self.assertIn("8", r_box.stdout, r_box.stdout)

                # Repeated generic returning `str` with static-boxing violation must fail every time (no text_bodies_ leak).
                r_str = run_repl(
                    [*engine_args, str(repl_c)],
                    (":type label::<i32>(7)\n" * 5) + ":quit\n",
                )
                self.assertEqual(r_str.returncode, 0, r_str.stderr)
                self.assertEqual(r_str.stderr.count("[E_PROFILE]"), 5, r_str.stderr)

            # Repeated generic struct destructor instantiation in AST REPL must also reject every submission cleanly.
            repl_dtor_c = self.write_case(
                tmp,
                "repl_class_c_dtor.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_dtor;\n"
                "struct Guard<T> {\n"
                "    value: T;\n"
                "    ~Guard() { let _a = [0; 2049]; }\n"
                "}\n"
                "#[req(\"REQ-C-ANS\")]\n"
                "export fn answer<T>(x: i32) -> i32 { x }\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            r_dtor = run_repl(
                [str(repl_dtor_c)],
                ":type answer::<Guard<i32>>(7)\n"
                ":type answer::<Guard<i32>>(7)\n"
                "answer::<Guard<i32>>(7)\n"
                "inc(2)\n"
                ":quit\n",
            )
            self.assertEqual(r_dtor.returncode, 0, r_dtor.stderr)
            self.assertEqual(r_dtor.stderr.count("[E_PROFILE]"), 3, r_dtor.stderr)
            self.assertIn("3", r_dtor.stdout, r_dtor.stdout)

            # M1a: Failed generic destructor calling #[test_only] helper must not stay Ready without destructor.
            repl_dtor_testonly = self.write_case(
                tmp,
                "repl_class_c_dtor_testonly.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_dtor_testonly;\n"
                "#[test_only] fn helper() -> i32 { 1 }\n"
                "struct Guard<T> {\n"
                "    value: T;\n"
                "    ~Guard() { let _a = helper(); }\n"
                "}\n"
                "#[req(\"REQ-C-ANS\")]\n"
                "export fn answer<T>(x: i32) -> i32 { x }\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            r_dtor_to = run_repl(
                [str(repl_dtor_testonly)],
                "answer::<Guard<i32>>(7)\n"
                "answer::<Guard<i32>>(7)\n"
                "answer::<Guard<i32>>(7)\n"
                "inc(2)\n"
                ":quit\n",
            )
            self.assertEqual(r_dtor_to.returncode, 0, r_dtor_to.stderr)
            self.assertEqual(r_dtor_to.stderr.count("[E_PROFILE]"), 3, r_dtor_to.stderr)
            self.assertIn("3", r_dtor_to.stdout, r_dtor_to.stdout)

            # M1b: Generic returning inferred Result<_> wrapped in Option must roll back cleanly on reject.
            repl_res_c = self.write_case(
                tmp,
                "repl_class_c_res_wrap.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_res_wrap;\n"
                "#[req(\"REQ-C-RES\")]\n"
                "export fn result_of<T>(x: T) -> Result<_> {\n"
                "    let _a = [0; 2049];\n"
                "    if x == x { Ok(x) } else { Err(Error::OutOfRange(0, 0, 0)) }\n"
                "}\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            r_res_wrap = run_repl(
                [str(repl_res_c)],
                "Option::Some(result_of::<i32>(7))\n"
                "Option::Some(result_of::<i32>(7))\n"
                "inc(2)\n"
                ":quit\n",
            )
            self.assertEqual(r_res_wrap.returncode, 0, r_res_wrap.stderr)
            self.assertEqual(r_res_wrap.stderr.count("[E_PROFILE]"), 2, r_res_wrap.stderr)
            self.assertIn("3", r_res_wrap.stdout, r_res_wrap.stdout)

            # M1b: Pre-existing aliased generic struct with boxed destructor must still fail every retry,
            # and unrelated cell failures must not dangle the alias's cached StructInfo pointer.
            repl_alias_box = self.write_case(
                tmp,
                "repl_class_c_alias_box.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_alias_box;\n"
                "struct Guard<T> {\n"
                "    value: T;\n"
                "    ~Guard() { let _a = [0; 2049]; }\n"
                "}\n"
                "type Alias = Guard<i32>;\n"
                "#[req(\"REQ-C-ANS\")]\n"
                "export fn answer<T>(x: i32) -> i32 { x }\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            r_alias_box = run_repl(
                [str(repl_alias_box)],
                "answer::<Guard<i32>>(7)\n"
                "answer::<Guard<i32>>(7)\n"
                "answer::<Guard<i32>>(7)\n"
                "answer::<Alias>(7)\n"
                "answer::<Alias>(7)\n"
                "inc(2)\n"
                ":quit\n",
            )
            self.assertEqual(r_alias_box.returncode, 0, r_alias_box.stderr)
            self.assertEqual(r_alias_box.stderr.count("[E_PROFILE]"), 5, r_alias_box.stderr)
            self.assertIn("3", r_alias_box.stdout, r_alias_box.stdout)

            repl_alias_ok = self.write_case(
                tmp,
                "repl_class_c_alias_ok.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_alias_ok;\n"
                "struct Pair<T> { value: T; }\n"
                "type Alias = Pair<i32>;\n",
            )
            r_alias_ok = run_repl(
                [str(repl_alias_ok)],
                "Option::Some(1).unwrap()\n"
                "let g = Alias { value: 7 }\n"
                "g.value\n"
                ":quit\n",
            )
            self.assertEqual(r_alias_ok.returncode, 0, r_alias_ok.stderr)
            self.assertEqual(r_alias_ok.stderr.count("[E_PROFILE]"), 1, r_alias_ok.stderr)
            self.assertIn("7", r_alias_ok.stdout, r_alias_ok.stdout)

            repl_alias_b_dtor = self.write_case(
                tmp,
                "repl_class_b_alias_dtor.sal",
                "#![safety_class(B)]\n"
                "module repl.class_b_alias_dtor;\n"
                "struct Guard<T> { value: T; ~Guard() {} }\n"
                "type Alias = Guard<i32>;\n",
            )
            r_alias_b_dtor = run_repl(
                [str(repl_alias_b_dtor)],
                "Option::Some(1).unwrap()\n"
                "let g = Alias { value: 7 }\n"
                "g.value\n"
                ":quit\n",
            )
            self.assertEqual(r_alias_b_dtor.returncode, 0, r_alias_b_dtor.stderr)
            self.assertEqual(r_alias_b_dtor.stderr.count("[E_PROFILE]"), 1, r_alias_b_dtor.stderr)
            self.assertIn("7", r_alias_b_dtor.stdout, r_alias_b_dtor.stdout)

            # R7 MAJOR 1: Generic destructors referencing module constants work via alias, direct param, or wrapper field.
            dtor_const_alias = self.write_case(
                tmp,
                "dtor_const_alias.sal",
                "module probe;\n"
                "const N: i32 = 42;\n"
                "struct Guard<T> { value: T; ~Guard() { io::println(N); } }\n"
                "type Alias = Guard<i32>;\n"
                "fn take(g: Alias) {}\n"
                "fn main() { take(Guard::<i32> { value: 7 }); }\n",
            )
            self.assert_three_engines(dtor_const_alias, "42\n")

            dtor_const_holder = self.write_case(
                tmp,
                "dtor_const_holder.sal",
                "module probe_holder;\n"
                "const N: i32 = 42;\n"
                "struct Guard<T> { value: T; ~Guard() { io::println(N); } }\n"
                "struct Holder { g: Guard<i32>; }\n"
                "fn take(g: Guard<i32>) {}\n"
                "fn main() {\n"
                "    take(Guard::<i32> { value: 7 });\n"
                "    let h = Holder { g: Guard::<i32> { value: 9 } };\n"
                "}\n",
            )
            self.assert_three_engines(dtor_const_holder, "42\n42\n")

            # R7 MAJOR 2: Class C REPL must reject recursive generic specializations and roll back cleanly.
            repl_rec_c = self.write_case(
                tmp,
                "repl_class_c_rec.sal",
                "#![safety_class(C)]\n"
                "module repl.class_c_rec;\n"
                "fn rec<T>(n: i32) -> i32 { if n == 0 { 0 } else { rec::<T>(n - 1) } }\n"
                "fn even<T>(n: i32) -> bool { if n == 0 { true } else { odd::<T>(n - 1) } }\n"
                "fn odd<T>(n: i32) -> bool { if n == 0 { false } else { even::<T>(n - 1) } }\n"
                "#[req(\"REQ-C-OK\")]\n"
                "export fn inc(x: i32) -> i32 { x + 1 }\n",
            )
            for engine_args in ([], ["--engine", "native"]):
                r_rec = run_repl(
                    [*engine_args, str(repl_rec_c)],
                    "rec::<i32>(2)\n"
                    "rec::<i32>(2)\n"
                    "inc(2)\n"
                    ":quit\n",
                )
                self.assertEqual(r_rec.returncode, 0, f"{engine_args}: {r_rec.stderr}")
                self.assertEqual(r_rec.stderr.count("[E_PROFILE]"), 2, f"{engine_args}: {r_rec.stderr}")
                self.assertIn("3", r_rec.stdout, f"{engine_args}: {r_rec.stdout}")

            r_mutual = run_repl(
                [str(repl_rec_c)],
                "even::<i32>(2)\n"
                "even::<i32>(2)\n"
                "inc(2)\n"
                ":quit\n",
            )
            self.assertEqual(r_mutual.returncode, 0, r_mutual.stderr)
            self.assertEqual(r_mutual.stderr.count("[E_PROFILE]"), 2, r_mutual.stderr)
            self.assertIn("3", r_mutual.stdout, r_mutual.stdout)

            # salus emit-llvm --release strips #[test_only] functions and recording instrumentation.
            rel_src = self.write_case(
                tmp,
                "emit_release.sal",
                "module emit.release;\n"
                "#[test_only]\n"
                "fn only_for_tests_marker_fn() -> i32 { 99 }\n"
                "#[test]\n"
                "fn test_marker() { assert(only_for_tests_marker_fn() == 99); }\n"
                "fn main() { io::println(42); }\n",
            )
            res_dbg = self.run_salus("emit-llvm", str(rel_src))
            self.assertEqual(res_dbg.returncode, 0, res_dbg.stderr)
            self.assertIn("only_for_tests_marker_fn", res_dbg.stdout)

            res_rel = self.run_salus("emit-llvm", "--release", str(rel_src))
            self.assertEqual(res_rel.returncode, 0, res_rel.stderr)
            self.assertNotIn("only_for_tests_marker_fn", res_rel.stdout)
            self.assertNotIn("salus_hit", res_rel.stdout)
            self.assertNotIn("SALNAT01", res_rel.stdout)

            for bad_flag in ("--sanitize-native", "--trace-mir", "--trace-tasks", "--trace-result"):
                res_bad = self.run_salus("emit-llvm", "--release", bad_flag, str(rel_src))
                self.assertEqual(res_bad.returncode, 2, f"{bad_flag}: {res_bad.stderr}")

            # emit-llvm --release --no-salus-runtime allows runtime-free code and rejects runtime calls.
            rt_free = self.write_case(
                tmp,
                "emit_release_rtfree.sal",
                "module emit.rtfree;\n"
                "#[test_only]\n"
                "fn test_only_helper() -> i32 { 1 }\n"
                "fn main() -> i32 { 7 }\n",
            )
            ok_rtfree = self.run_salus("emit-llvm", "--release", "--no-salus-runtime", str(rt_free))
            self.assertEqual(ok_rtfree.returncode, 0, ok_rtfree.stderr)
            self.assertNotIn("test_only_helper", ok_rtfree.stdout)
            bad_rtfree = self.run_salus("emit-llvm", "--release", "--no-salus-runtime", str(rel_src))
            self.assertEqual(bad_rtfree.returncode, 2, bad_rtfree.stderr)
            self.assertIn("--no-salus-runtime", bad_rtfree.stderr)

    def test_cl18_hal_approved_and_unchecked_indexing(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            # 1. #![hal_approved] on Class C allows justified #[safety] unsafe blocks across all 3 engines.
            hal_ok = self.write_case(
                tmp,
                "hal_ok.sal",
                "#![safety_class(C)]\n"
                "#![hal_approved]\n"
                "module hal.ok;\n"
                "type Idx4 = i32 in 0..=3;\n"
                "fn read_slot(a: &[i32; 4], idx: Idx4) -> i32 { a[idx] }\n"
                "fn main() {\n"
                "    let v: i32 = #[safety(\"HAL MMIO read\")] unsafe { 77 };\n"
                "    let arr: [i32; 4] = [1, 2, 3, 4];\n"
                "    if let Ok(i) = Idx4::new(3) {\n"
                "        io::println(v + arr[0] + read_slot(&arr, i));\n"
                "    }\n"
                "}\n",
            )
            self.assert_three_engines(hal_ok, "82\n")

            # 2. #![hal_approved] without #![safety_class(C)] is rejected with E_PROFILE.
            hal_bad_cls = self.write_case(
                tmp,
                "hal_bad_cls.sal",
                "#![safety_class(B)]\n"
                "#![hal_approved]\n"
                "module hal.bad_cls;\n"
                "fn main() {}\n",
            )
            r_b = self.run_salus("check", str(hal_bad_cls))
            self.assertNotEqual(r_b.returncode, 0)
            self.assertIn("[E_PROFILE]", r_b.stderr)

            # 3. Unchecked dynamic array indexing a[i] and out-of-range RangeValue indexing rejected in Class C.
            for name, code in (
                (
                    "dyn_idx.sal",
                    "#![safety_class(C)]\nmodule c.dyn_idx;\n"
                    "fn f(a: &[i32; 4], i: i32) -> i32 { a[i] }\n"
                    "fn main() { let a = [1, 2, 3, 4]; io::println(f(&a, 1)); }\n",
                ),
                (
                    "wide_range_idx.sal",
                    "#![safety_class(C)]\nmodule c.wide_idx;\n"
                    "type Idx8 = i32 in 0..=7;\n"
                    "fn f(a: &[i32; 4], i: Idx8) -> i32 { a[i] }\n"
                    "fn main() {}\n",
                ),
            ):
                with self.subTest(case=name):
                    src = self.write_case(tmp, name, code)
                    r = self.run_salus("check", str(src))
                    self.assertNotEqual(r.returncode, 0, f"{name} unexpectedly passed")
                    self.assertIn("[E_PROFILE]", r.stderr, r.stderr)
                    self.assertIn("CL-18", r.stderr, r.stderr)


if __name__ == "__main__":
    unittest.main()
