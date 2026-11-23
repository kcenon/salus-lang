"""짝지은 결함과 그 수정본으로 두 공개 컴파일러를 비교한다."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "review/prototype-rust/Cargo.toml"
SALUS = ROOT / "compiler/prototype/build/salus"


def run(*args, timeout=30):
    return subprocess.run(list(map(str, args)), text=True, capture_output=True, timeout=timeout)


class Comparison(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        built = run("cargo", "build", "--locked", "--message-format=json", "--manifest-path", MANIFEST, timeout=300)
        if built.returncode:
            raise RuntimeError(built.stderr + built.stdout)
        artifacts = [json.loads(line) for line in built.stdout.splitlines()]
        cls.rlib = next(Path(path) for obj in artifacts if obj.get("reason") == "compiler-artifact"
                        and obj["target"]["name"] == "salus_comparison"
                        for path in obj["filenames"] if path.endswith(".rlib"))
        # Cargo가 의존 크레이트를 한 디렉터리에 두는지에 상관없이 실제 rlib 위치를 쓴다.
        cls.deps = sorted({Path(path).parent for obj in artifacts if obj.get("reason") == "compiler-artifact"
                           and obj["target"]["name"] != "salus_comparison"
                           for path in obj["filenames"] if path.endswith(".rlib")})
        cls.demo = next(Path(obj["executable"]) for obj in artifacts
                        if obj.get("executable") and obj["target"]["name"] == "salus-comparison")

    def test_public_demo(self):
        rust = run(self.demo)
        salus = run(SALUS, "run", ROOT / "examples/prototype.sal")
        for output in (rust, salus):
            self.assertEqual((output.returncode, output.stderr, output.stdout), (0, "", "1 g\n0 mm\naccepted\n"))

    # 동일한 오류를 두 언어에서 재현한 뒤 각각 고친 경로를 확인한다. 진단과 정상 출력은 서로 다른 기대값으로 비교한다.
    def paired(self, code, rust_codes, salus_setup, rust_setup, bad_salus, bad_rust, good_salus, good_rust, output):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            sal, rs, exe = tmp / "case.sal", tmp / "case.rs", tmp / "case"
            for valid, sal_action, rs_action in [(False, bad_salus, bad_rust), (True, good_salus, good_rust)]:
                sal.write_text("module pair;\nfn main() {\n" + salus_setup + "\n" + sal_action + "\n}\n")
                rs.write_text("fn main() {\n" + rust_setup + "\n" + rs_action + "\n}\n")
                sal_result = run(SALUS, "run", sal)
                rust = run("rustc", "--edition=2021", "--error-format=json", "--extern",
                           f"salus_comparison={self.rlib}", *(f"-Ldependency={directory}" for directory in self.deps),
                           rs, "-o", exe)
                if valid:
                    self.assertEqual((sal_result.returncode, sal_result.stdout), (0, output), sal_result.stderr)
                    self.assertEqual(rust.returncode, 0, rust.stderr)
                    rust_result = run(exe)
                    self.assertEqual((rust_result.returncode, rust_result.stdout), (0, output), rust_result.stderr)
                else:
                    self.assertEqual((sal_result.returncode, sal_result.stdout), (1, ""))
                    self.assertIn(f"[{code}]", sal_result.stderr)
                    sal_line = sal.read_text().splitlines().index(sal_action) + 1
                    self.assertTrue(sal_result.stderr.startswith(f"{sal}:{sal_line}:"), sal_result.stderr)
                    self.assertNotEqual(rust.returncode, 0)
                    line = rs.read_text().splitlines().index(rs_action) + 1
                    errors = [json.loads(item) for item in rust.stderr.splitlines()]
                    self.assertTrue(any((e.get("code") or {}).get("code") in rust_codes and
                                        any(s["is_primary"] and s["line_start"] == line for s in e["spans"])
                                        for e in errors), rust.stderr)

    def test_units(self):
        for label, unit, other, number, second, expected in [
            ("mass", "mg", "milligram", 8, 3, 11), ("time", "s", "second", 7, 2, 9)
        ]:
            with self.subTest(label=label):
                inverse = "s" if unit == "mg" else "mg"
                quantity, wrong = ("Mass", "Time") if unit == "mg" else ("Time", "Mass")
                wrong_unit = "second" if unit == "mg" else "milligram"
                self.paired("E_UNIT", {"E0308", "E0271", "E0277"},
                            f"let a = {number}[{unit}]; let b = {second}[{unit}]; let c = 1[{inverse}];",
                            "use salus_comparison::uom::si::{f64::{Mass, Time}, mass::milligram, time::second};\n"
                            f"let a = {quantity}::new::<{other}>({number}.0); let b = {quantity}::new::<{other}>({second}.0);\n"
                            f"let c = {wrong}::new::<{wrong_unit}>(1.0);",
                            "io::println(a+c);", "let _ = a + c;",
                            "io::println(a+b);", f'println!("{{}} {unit}", (a + b).get::<{other}>());',
                            f"{expected} {unit}\n")

    def test_frames(self):
        for frame, target, method in [("Lps", "Ras", "to_ras"), ("Ras", "Lps", "to_lps")]:
            with self.subTest(frame=frame):
                self.paired("E_SPACE", {"E0308", "E0277"},
                            f"let a = Point3::<{frame}>::new(3[mm], -1[mm], 2[mm]);\n"
                            f"let b = Point3::<{target}>::new(-3[mm], 1[mm], 7[mm]);",
                            "use salus_comparison::{Point3,Lps,Ras,uom::si::length::millimeter};\n"
                            f"let a = Point3::<{frame}>::new(3., -1., 2.); let b = Point3::<{target}>::new(-3., 1., 7.);",
                            "io::println(a.distance(b));", "let _ = a.distance(&b);",
                            f"io::println((Affine::<{frame},{target}>::flip_xy() * a).distance(b));",
                            f'println!("{{}} mm", a.{method}().distance(&b).get::<millimeter>());', "5 mm\n")

    def test_phi(self):
        for bad_sal, bad_rs in [("log::info(alias);", "log_info(&alias);"),
                                ('io::println(f"entry {alias}");', 'println!("entry {}", alias);')]:
            with self.subTest(sink=bad_sal):
                self.paired("E_PHI", {"E0277"}, 'let id = Phi::new("SYNTHETIC"); let alias = id.clone();',
                            'use salus_comparison::{log_info, PatientId};\nlet id = PatientId::new("SYNTHETIC"); let alias = id.clone();',
                            bad_sal, bad_rs, 'log::info("entry recorded");', 'log_info("entry recorded");', "entry recorded\n")


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
