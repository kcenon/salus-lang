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
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, needle in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn("E_PROFILE", res.stderr)
                    self.assertIn(needle, res.stderr)


if __name__ == "__main__":
    unittest.main()
