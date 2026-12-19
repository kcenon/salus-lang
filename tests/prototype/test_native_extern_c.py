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
#include <stdbool.h>
#include <string.h>

typedef struct ClinicalPacket {
    uint32_t magic;
    int32_t count;
    double dose_mg;
    uint8_t flags;
    bool active;
} ClinicalPacket;

int32_t salus_test_verify_packets(const ClinicalPacket* a, const ClinicalPacket* b) {
    if (!a || !b) return -1;
    if (a != b || a->magic != 0xCAFEBABEu || !a->active) return -2;
    return a->count + b->count;
}

void salus_test_apply_bolus(ClinicalPacket* pkt, int32_t delta, double extra_mg) {
    if (!pkt) return;
    pkt->count += delta;
    pkt->dose_mg += extra_mg;
    pkt->flags = (uint8_t)(pkt->flags | 2u);
    pkt->active = false;
}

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

            # AST and MIR interpreters fail closed with identical diagnostics on extern "C" calls
            ast = subprocess.run([str(BINARY), "run", "--engine", "ast", str(src)],
                                 cwd=ROOT, capture_output=True, text=True, check=False)
            mir = subprocess.run([str(BINARY), "run", "--engine", "mir", str(src)],
                                 cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(ast.returncode, 1)
            self.assertEqual(mir.returncode, 1)
            self.assertEqual(ast.stderr, mir.stderr)
            self.assertIn("[E_RUNTIME]", mir.stderr)
            self.assertIn('extern "C" call `salus_test_add_scaled`', mir.stderr)
            self.assertIn("requires native compilation (salus build)", mir.stderr)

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

    def test_repr_c_zero_copy_struct_ffi_and_safety_rejections(self):
        cc = shutil.which("cc") or shutil.which("clang")
        ar = shutil.which("ar")
        if not cc or not ar:
            self.skipTest("cc or ar not available")

        prog_src = """module repr_c_ffi;

#[repr(C)]
struct ClinicalPacket {
    magic: u32;
    count: i32;
    dose_mg: f64[mg];
    flags: u8;
    active: bool;
}

extern "C" {
    fn salus_test_verify_packets(a: &ClinicalPacket, b: &ClinicalPacket) -> i32;
    fn salus_test_apply_bolus(pkt: &mut ClinicalPacket, delta: i32, extra_mg: f64);
}

export fn main() {
    var pkt = ClinicalPacket {
        magic: 3405691582 as u32,
        count: 15,
        dose_mg: 25.0[mg],
        flags: 1 as u8,
        active: true,
    };
    #[safety("zero-copy repr(C) struct FFI test")]
    unsafe {
        let sum = salus_test_verify_packets(&pkt, &pkt);
        salus_test_apply_bolus(&mut pkt, 5, 12.5);
        io::println(f"sum={sum} count={pkt.count} dose={pkt.dose_mg} flags={pkt.flags} active={pkt.active}");
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            c_file = tmp_path / "shim.c"
            o_file = tmp_path / "shim.o"
            a_file = tmp_path / "libshim.a"
            c_file.write_text(C_SHIM_SOURCE, encoding="utf-8")
            self.assertEqual(
                subprocess.run([cc, "-c", "-O2", str(c_file), "-o", str(o_file)],
                               capture_output=True, text=True).returncode,
                0,
            )
            self.assertEqual(
                subprocess.run([ar, "rcs", str(a_file), str(o_file)],
                               capture_output=True, text=True).returncode,
                0,
            )
            src = tmp_path / "repr_c_ffi.sal"
            src.write_text(prog_src, encoding="utf-8")

            ir = subprocess.run([str(BINARY), "emit-llvm", str(src)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertNotIn("@salus_owned_new", ir.stdout)
            self.assertNotIn("@salus_owned_cell", ir.stdout)
            self.assertNotIn("@salus_owned_drop", ir.stdout)

            expected = "sum=30 count=20 dose=37.5 mg flags=3 active=false\n"
            for extra_flags in ([], ["--release"], ["--sanitize-native"]):
                exe = tmp_path / f"pkt_{len(extra_flags)}_{'_'.join(extra_flags).replace('-', '')}"
                built = subprocess.run(
                    [str(BINARY), "build", *extra_flags, "--link-arg", str(a_file), "-o", str(exe), str(src)],
                    cwd=ROOT, capture_output=True, text=True,
                )
                self.assertEqual(built.returncode, 0, built.stderr)
                ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, expected, ""))

            # Compile-time rejections for #[repr(...)] and unsafe extern "C" struct signatures
            bad_cases = [
                ("module b;\n#[repr(packed)]\nstruct S { x: i32; }\nfn main() {}", "[E_SYNTAX]"),
                ("module b;\n#[repr(C)]\nfn f() {}\nfn main() {}", "[E_SYNTAX]"),
                ("module b;\n#[repr(C)]\nstruct Empty {}\nfn main() {}", "[E_TYPE]"),
                ("module b;\n#[repr(C)]\nstruct D { x: i32; ~D() {} }\nfn main() {}", "[E_TYPE]"),
                ("module b;\n#[repr(C)]\nstruct S { s: str; }\nfn main() {}", "[E_TYPE]"),
                ("module b;\n#[repr(C)]\nstruct P { x: Phi<f64>; }\nfn main() {}", "[E_PHI]"),
                ("module b;\nstruct Plain { x: i32; }\nextern \"C\" { fn f(p: &Plain); }\nfn main() {}", "[E_TYPE]"),
                ("module b;\n#[repr(C)]\nstruct S { x: i32; }\nextern \"C\" { fn f(p: S); }\nfn main() {}", "[E_TYPE]"),
                ("module b;\n#[repr(C)]\nstruct S { x: i32; }\nextern \"C\" { fn f() -> S; }\nfn main() {}", "[E_TYPE]"),
                (
                    "module b;\n#[repr(C)]\nstruct S { x: i32; }\nextern \"C\" { fn f(a: &mut S, b: &S); }\n"
                    "fn main() { var s = S { x: 1 }; #[safety(\"test\")] unsafe { f(&mut s, &s); } }",
                    "[E_BORROW]",
                ),
            ]
            for idx, (bad_src, err_code) in enumerate(bad_cases):
                bad_file = tmp_path / f"bad_{idx}.sal"
                bad_file.write_text(bad_src, encoding="utf-8")
                chk = subprocess.run([str(BINARY), "check", str(bad_file)], cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(chk.returncode, 1, f"case {idx} unexpectedly succeeded: {bad_src}")
                self.assertIn(err_code, chk.stderr, f"case {idx} wrong diagnostic: {chk.stderr}")

    def test_ast_and_mir_extern_c_capability_boundary_and_arg_parity(self) -> None:
        prog_src = """module ffi_boundary;

#[repr(C)]
struct Packet {
    tag: i32;
}

struct ScopeGuard {
    id: i32;
    ~ScopeGuard() {
        io::println(f"drop={self.id}");
    }
}

extern "C" {
    fn ext_verify(pkt: &Packet, code: i32) -> i32;
}

fn eval_code(v: i32) -> i32 {
    io::println(f"arg={v}");
    return v;
}

export fn main() {
    let g = ScopeGuard { id: 1 };
    let pkt = Packet { tag: g.id + 40 };
    #[safety("capability boundary parity probe")]
    unsafe {
        let _ = ext_verify(&pkt, eval_code(7));
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "ffi_boundary.sal"
            src.write_text(prog_src, encoding="utf-8")
            ast = subprocess.run([str(BINARY), "run", "--engine", "ast", str(src)],
                                 cwd=ROOT, capture_output=True, text=True, check=False)
            mir = subprocess.run([str(BINARY), "run", "--engine", "mir", str(src)],
                                 cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual((ast.returncode, mir.returncode), (1, 1))
            self.assertEqual(ast.stdout, "arg=7\ndrop=1\n")
            self.assertEqual(mir.stdout, "arg=7\ndrop=1\n")
            self.assertEqual(ast.stderr, mir.stderr)
            self.assertIn('extern "C" call `ext_verify`', mir.stderr)
            self.assertIn("requires native compilation (salus build)", mir.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
