"""3-engine tests for #46: generic Phi<T> structured protected values and audited .reveal()."""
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


class TestGenericPhi(unittest.TestCase):
    def test_structured_phi_and_audited_reveal_3_engines(self) -> None:
        src = """module clinic.phi_generic;

struct PersonName {
    family: str;
    given: str;
}

struct Patient {
    name: Phi<PersonName>;
    birth_year: Phi<i32>;
    note: Phi<str>;
}

fn accept_protected(n: Phi<PersonName>, y: Phi<i32>) -> i32 {
    let raw_name: PersonName = n.reveal("treatment-display");
    let raw_year: i32 = y.reveal("age-calculation");
    io::println(raw_name.family);
    raw_year
}

fn main() -> i32 {
    let p = Patient {
        name: Phi::<PersonName>::new(PersonName { family: "SYN-KIM", given: "MIN" }),
        birth_year: Phi::new(1985),
        note: Phi::new("SYN-NOTE"),
    };
    let yr = accept_protected(p.name, p.birth_year);
    let text_note: str = p.note.reveal("chart-review");
    io::println(f"{yr}:{text_note}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_check = run_salus("check", str(f))
            self.assertEqual(r_check.returncode, 0, r_check.stderr)

            expected_out = "SYN-KIM\n1985:SYN-NOTE\n"
            expected_audit = "audit:treatment-display\naudit:age-calculation\naudit:chart-review\n"

            r_ast = run_salus("run", str(f))
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertEqual(r_ast.stdout, expected_out)
            self.assertEqual(r_ast.stderr, expected_audit)

            r_mir = run_salus("run", "--engine", "mir", str(f))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stdout, expected_out)
            self.assertEqual(r_mir.stderr, expected_audit)

            bin_path = Path(td) / "app"
            r_build = run_salus("build", "-o", str(bin_path), str(f))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertEqual(r_nat.stdout, expected_out)
            self.assertEqual(r_nat.stderr, expected_audit)

    def test_structured_phi_leak_prevention(self) -> None:
        cases = [
            (
                "f-string leak on Phi<i32>",
                "let y: Phi<i32> = Phi::new(1990); io::println(f\"{y}\");",
            ),
            (
                "arithmetic leak on Phi<i32>",
                "let y: Phi<i32> = Phi::new(1990); let z = y + 1;",
            ),
            (
                "comparison leak on Phi<i32>",
                "let a: Phi<i32> = Phi::new(1); let b: Phi<i32> = Phi::new(2); let c = a == b;",
            ),
            (
                "passing Phi<i32> to unprotected i32 param",
                "let y: Phi<i32> = Phi::new(1990); let x: i32 = y;",
            ),
            (
                "passing Phi<str> as reveal audit reason",
                "let s: Phi<str> = Phi::new(\"SYN\"); let r: Phi<str> = Phi::new(\"SECRET\"); let x = s.reveal(r);",
            ),
        ]
        for label, body in cases:
            with self.subTest(label):
                src = f"module clinic.leak;\nfn main() {{\n    {body}\n}}\n"
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(src, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0)
                    self.assertIn("[E_PHI]", r.stderr)

    def test_reject_void_and_nested_phi(self) -> None:
        for decl in ("fn f(x: Phi<void>) {}", "fn f(x: Phi<Phi<i32>>) {}"):
            with self.subTest(decl):
                src = f"module clinic.bad_phi;\n{decl}\nfn main() {{}}\n"
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(src, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0)
                    self.assertIn("[E_SYNTAX]", r.stderr)

    def test_phi_owned_struct_move_semantics(self) -> None:
        src = """module clinic.phi_move;

struct Name {
    family: str;
    ~Name() { trace::audit("drop-name"); }
}

fn main() {
    let n: Phi<Name> = Phi::new(Name { family: "SYN" });
    let a = n;
    let b = n;
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("check", str(f))
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("[E_MOVE]", r.stderr)

    def test_raw_pointers_and_extern_c_reject_protected_and_range_types(self) -> None:
        cases = [
            ("*const Phi<str>", "extern \"C\" { fn f(p: *const Phi<str>); }", "[E_PHI]"),
            ("*mut Phi<i32>", "extern \"C\" { fn f(p: *mut Phi<i32>); }", "[E_PHI]"),
            ("*const *const Phi<str>", "extern \"C\" { fn f(p: *const *const Phi<str>); }", "[E_PHI]"),
            ("Option<*const Phi<str>>", "struct S { p: Option<*const Phi<str>>; }", "[E_PHI]"),
            ("struct with Phi behind ptr", "struct S { v: Phi<str>; }\nextern \"C\" { fn f(p: *const S); }", "[E_PHI]"),
            ("extern Phi param", "extern \"C\" { fn f(p: Phi<i32>); }", "[E_PHI]"),
            ("extern Range return", "type Dose = i32 in 1..=100;\nextern \"C\" { fn f() -> Dose; }", "[E_TYPE]"),
        ]
        for label, decl, code in cases:
            with self.subTest(label):
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(f"module clinic.sealing;\n{decl}\nfn main() {{}}\n", encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0, r.stderr)
                    self.assertIn(code, r.stderr)

    def test_repl_and_debugger_mask_numeric_phi_and_phi_map_frames(self) -> None:
        src = """module clinic.masking;

fn helper(v: i32) -> i32 {
    let doubled = v * 2;
    doubled + 1
}

fn main() {
    let id: Phi<i32> = Phi::new(424242);
    let mapped = id.map(|x| helper(x));
    io::println(mapped.reveal("audit-check"));
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            repl_cmds = "let p: Phi<i32> = Phi::new(987654);\np\nlet arr = [Phi::new(\"SYN\"); 2];\narr\n"
            for engine in ("ast", "native"):
                with self.subTest(repl_engine=engine):
                    cmd = [str(SALUS), "repl"]
                    if engine == "native":
                        cmd += ["--engine", "native"]
                    cmd.append(str(f))
                    r = subprocess.run(cmd, input=repl_cmds, text=True, capture_output=True, check=False)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn("<masked>\n", r.stdout)
                    self.assertIn("<[Phi<str>; 2]>\n", r.stdout)
                    self.assertNotIn("987654", r.stdout)

            # Debugger must mask Phi<i32> and scalars in Phi.map + helper(), and reject conditions on masked locals
            dbg = subprocess.run(
                [str(SALUS), "debug", str(f)],
                input="b 5\nb 10\nc\nlocals\nb 10 if id > 0\nc\nlocals\nc\nlocals\nb 5 if doubled > 0\nc\nq\n",
                text=True, capture_output=True, check=False,
            )
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertNotIn("424242", dbg.stderr)
            self.assertIn("  id: Phi<i32> = <masked>", dbg.stderr)
            self.assertIn("  doubled: i32 = <masked>", dbg.stderr)
            self.assertIn("only bool, i32 and f64 locals", dbg.stderr)

    def test_native_extern_c_nonfinite_float_traps_at_runtime(self) -> None:
        src = """module clinic.ffi_nan;
extern "C" { fn sneaky_nan() -> f64; }
fn main() {
    let x: f64 = #[safety("test trap")] unsafe { sneaky_nan() };
    io::println(x);
}
"""
        c_src = "#include <math.h>\ndouble sneaky_nan(void) { return NAN; }\n"
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            f = p / "main.sal"
            ll_file = p / "main.ll"
            c_file = p / "sneaky.c"
            obj_file = p / "sneaky.o"
            bin_file = p / "app"
            f.write_text(src, encoding="utf-8")
            c_file.write_text(c_src, encoding="utf-8")
            cc = subprocess.run(["clang", "-c", str(c_file), "-o", str(obj_file)], capture_output=True, text=True)
            self.assertEqual(cc.returncode, 0, cc.stderr)
            emit = run_salus("emit-llvm", str(f))
            self.assertEqual(emit.returncode, 0, emit.stderr)
            ll_file.write_text(emit.stdout, encoding="utf-8")
            rt_lib = SALUS.parent / "libsalus_rt.a"
            link_cmd = [
                "clang++", "-pthread", "-Wno-override-module",
                str(ll_file), str(obj_file), str(rt_lib), "-o", str(bin_file),
            ]
            if sys.platform.startswith("linux"):
                link_cmd.append("-ldl")
            link = subprocess.run(link_cmd, capture_output=True, text=True)
            self.assertEqual(link.returncode, 0, link.stderr)
            run = subprocess.run([str(bin_file)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 1)
            self.assertIn("[E_RUNTIME]", run.stderr)
            self.assertIn("non-finite", run.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
