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


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
