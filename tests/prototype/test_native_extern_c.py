"""End-to-end native C ABI FFI tests for extern \"C\" codegen and external library linking."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"

C_SHIM_SOURCE = r"""
#include <stdint.h>
#include <string.h>

int32_t salus_test_add_scaled(int32_t a, int32_t b, int32_t scale) {
    return (a + b) * scale;
}

int64_t salus_test_str_checksum(const char* s) {
    int64_t sum = 0;
    if (!s) return 0;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        sum += (unsigned char)s[i];
    }
    return sum;
}

const char* salus_test_version_tag(void) {
    return "salus-c-shim-1.0";
}

double salus_test_bmi(double kg, double m) {
    return kg / (m * m);
}
"""

SALUS_FFI_PROGRAM = """module ffi_demo;

extern "C" {
    fn salus_test_add_scaled(a: i32, b: i32, scale: i32) -> i32;
    fn salus_test_str_checksum(s: str) -> i64;
    fn salus_test_version_tag() -> str;
    fn salus_test_bmi(kg: f64, m: f64) -> f64;
}

export fn main() {
    #[safety("linked static test C shim with pure value semantics")]
    unsafe {
        let sum = salus_test_add_scaled(3, 4, 10);
        let chk = salus_test_str_checksum("ABC");
        let tag = salus_test_version_tag();
        let bmi = salus_test_bmi(80.0, 2.0);
        io::println(f"sum={sum}");
        io::println(f"chk={chk}");
        io::println(f"tag={tag}");
        io::println(f"bmi={bmi}");
    }
}
"""


class NativeExternCTest(unittest.TestCase):
    EXPECTED = "sum=70\nchk=198\ntag=salus-c-shim-1.0\nbmi=20\n"

    def test_static_c_library_linking_and_release_build(self):
        cc = shutil.which("cc") or shutil.which("clang")
        ar = shutil.which("ar")
        if not cc or not ar:
            self.skipTest("cc or ar not available")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            c_file = tmp_path / "shim.c"
            o_file = tmp_path / "shim.o"
            a_file = tmp_path / "libshim.a"
            c_file.write_text(C_SHIM_SOURCE, encoding="utf-8")

            comp = subprocess.run([cc, "-c", "-O2", str(c_file), "-o", str(o_file)],
                                  capture_output=True, text=True, check=False)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            arch = subprocess.run([ar, "rcs", str(a_file), str(o_file)],
                                  capture_output=True, text=True, check=False)
            self.assertEqual(arch.returncode, 0, arch.stderr)

            src = tmp_path / "ffi_demo.sal"
            src.write_text(SALUS_FFI_PROGRAM, encoding="utf-8")

            # MIR VM fails closed cleanly on extern "C" calls
            mir = subprocess.run([str(BINARY), "run", "--engine", "mir", str(src)],
                                 cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(mir.returncode, 1)
            self.assertIn("extern \"C\" calls require native compilation", mir.stderr)

            # Native build with --link-arg static archive
            exe = tmp_path / "ffi_native"
            built = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(a_file), "-o", str(exe), str(src)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, self.EXPECTED)

            # Native --release build with --link-arg and --link-lib m
            rel_exe = tmp_path / "ffi_release"
            rel_built = subprocess.run(
                [str(BINARY), "build", "--release", "--link-arg", str(a_file), "--link-lib", "m",
                 "-o", str(rel_exe), str(src)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(rel_built.returncode, 0, rel_built.stderr)
            rel_ran = subprocess.run([str(rel_exe)], cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(rel_ran.returncode, 0, rel_ran.stderr)
            self.assertEqual(rel_ran.stdout, self.EXPECTED)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
