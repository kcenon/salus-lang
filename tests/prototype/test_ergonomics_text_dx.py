"""3-engine acceptance tests for Vec index assignment, text::* helpers, fmt --write, and salus new."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


VEC_AND_TEXT_PROGRAM = """module ergonomics_demo;

export fn main() {
    var nums = Vec::<i32>::new();
    nums.push(10);
    nums.push(20);
    nums.push(30);
    nums[1] = 99;
    nums[2] += 5;
    io::println(f"nums={nums[0]},{nums[1]},{nums[2]}");

    var names = Vec::<String>::new();
    names.push(String::from("alpha"));
    names.push(String::from("beta"));
    names[0] = String::from("omega");
    io::println(f"names={names[0]},{names[1]}");

    let raw = "  MSH|^~\\\\&|HIS|HOSP  \\r\\n";
    let trimmed = text::trim(raw);
    io::println(f"trimmed={trimmed}");
    io::println(f"has_his={text::contains(trimmed, "HIS")}");
    io::println(f"starts_msh={text::starts_with(trimmed, "MSH|")}");
    io::println(f"ends_hosp={text::ends_with(trimmed, "HOSP")}");
    io::println(f"replaced={text::replace("a-b-a", "a", "X")}");
    io::println(f"p32_ok={text::parse_i32_ok("-42")} p32_bad={text::parse_i32_ok("abc")}");
    io::println(f"p32_val={text::parse_i32("-42")}");
    io::println(f"p64_ok={text::parse_i64_ok("9000000000")} p64_val={text::parse_i64("9000000000")}");
}
"""

IMMUTABLE_VEC_PROGRAM = """module imm_vec;

export fn main() {
    let nums = Vec::<i32>::new();
    nums[0] = 1;
}
"""

OOB_VEC_SET_PROGRAM = """module oob_vec;

export fn main() {
    var nums = Vec::<i32>::new();
    nums.push(1);
    nums[5] = 2;
}
"""


class ErgonomicsTextDxTest(unittest.TestCase):
    EXPECTED = (
        "nums=10,99,35\n"
        "names=omega,beta\n"
        "trimmed=MSH|^~\\&|HIS|HOSP\n"
        "has_his=true\n"
        "starts_msh=true\n"
        "ends_hosp=true\n"
        "replaced=X-b-X\n"
        "p32_ok=true p32_bad=false\n"
        "p32_val=-42\n"
        "p64_ok=true p64_val=9000000000\n"
    )

    def test_three_engines_vec_set_and_text_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "ergonomics.sal"
            src.write_text(VEC_AND_TEXT_PROGRAM, encoding="utf-8")

            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, self.EXPECTED)

            exe = Path(tmp) / "ergonomics_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED)

    def test_vec_set_safety_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            imm = Path(tmp) / "imm.sal"
            imm.write_text(IMMUTABLE_VEC_PROGRAM, encoding="utf-8")
            chk = subprocess.run(
                [str(BINARY), "check", str(imm)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(chk.returncode, 1)
            self.assertIn("[E_TYPE]", chk.stderr)

            oob = Path(tmp) / "oob.sal"
            oob.write_text(OOB_VEC_SET_PROGRAM, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(oob)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("Vec index out of bounds", res.stderr)

    def test_fmt_write_and_salus_new(self):
        with tempfile.TemporaryDirectory() as tmp:
            messy = Path(tmp) / "messy.sal"
            messy.write_text("module demo;\nexport fn main() {\nlet x=1+2;\nio::println(x);\n}\n", encoding="utf-8")

            bad = subprocess.run(
                [str(BINARY), "fmt", "--write", "--stdin"],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(bad.returncode, 2)

            w = subprocess.run(
                [str(BINARY), "fmt", "--write", str(messy)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(w.returncode, 0, w.stderr)

            chk = subprocess.run(
                [str(BINARY), "fmt", "--check", str(messy)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(chk.returncode, 0, chk.stderr)

            proj_dir = Path(tmp) / "my-cli-app"
            created = subprocess.run(
                [str(BINARY), "new", str(proj_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(created.returncode, 0, created.stderr)

            dup = subprocess.run(
                [str(BINARY), "new", str(proj_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(dup.returncode, 2)

            salproj = proj_dir / "my_cli_app.salproj"
            self.assertTrue(salproj.exists())
            ver = subprocess.run(
                [str(BINARY), "verify", str(salproj)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ver.returncode, 0, ver.stderr)
            ran = subprocess.run(
                [str(BINARY), "run", str(salproj)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, "Hello, Salus!\n")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
