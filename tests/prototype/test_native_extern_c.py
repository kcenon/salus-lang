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


class TestExternCSoundness517(unittest.TestCase):
    def _salus_bin(self) -> Path:
        import os

        return Path(os.environ.get("SALUS_BIN") or BINARY)

    def _compile_c(self, tmp: Path, c_src: str, sanitize: bool = False) -> Path:
        import os

        c_file = tmp / "helper.c"
        obj_file = tmp / ("helper_san.o" if sanitize else "helper.o")
        c_file.write_text(c_src, encoding="utf-8")
        cc = os.environ.get("SALUS_CLANGXX") or "clang++"
        cmd = [cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", "-c", str(c_file), "-o", str(obj_file)]
        if sanitize:
            cmd.extend(["-fsanitize=address,undefined", "-fno-sanitize-recover=all"])
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        self.assertEqual(res.returncode, 0, res.stderr)
        return obj_file

    def test_extern_c_cstr_return_aliasing_input_survives_asan(self):
        c_src = """
#include <stddef.h>
const char* salus_test_echo_suffix(const char* input) {
    if (!input) return "";
    size_t n = 0;
    while (input[n] != '\\0') ++n;
    return n > 4 ? input + 4 : input;
}
"""
        sal_src = """module ffi_cstr_alias;
extern "C" {
    fn salus_test_echo_suffix(s: str) -> str;
}
fn main() {
    let prefix = "HDR:";
    let full = f"{prefix}synthetic-payload";
    let res = #[safety("test-echo-suffix")] unsafe { salus_test_echo_suffix(full) };
    io::println(res);
}
"""
        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            obj = self._compile_c(tmp, c_src, sanitize=True)
            src = tmp / "entry.sal"
            src.write_text(sal_src, encoding="utf-8")
            exe = tmp / "entry_asan"
            build = subprocess.run(
                [str(salus), "build", "--sanitize-native", "-o", str(exe), "--link-arg", str(obj), str(src)],
                cwd=ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
            self.assertEqual((run.returncode, run.stdout), (0, "synthetic-payload\n"), run.stderr)

    def test_raw_ptr_extern_lowers_to_llvm_ptr(self):
        sal_src = """module ffi_raw_ptr;
extern "C" {
    fn ffi_ptr_ping(p: *const u8, q: *mut u8) -> *const u8;
}
fn main() {}
"""
        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = tmp / "raw_ptr.sal"
            src.write_text(sal_src, encoding="utf-8")
            ir = subprocess.run(
                [str(salus), "emit-llvm", str(src)], cwd=ROOT, capture_output=True, text=True, check=False
            )
            self.assertEqual(ir.returncode, 0, ir.stderr)
            self.assertIn("declare ptr @ffi_ptr_ping(ptr, ptr)", ir.stdout)

    def test_repr_c_size_caps_rejected_and_boxed_struct_in_vec_marshals_safely(self):
        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            big_arr = tmp / "big_arr.sal"
            big_arr.write_text(
                "module m;\n#[repr(C)]\nstruct TooBigArr { buf: [u8; 4097]; }\nfn main() {}\n",
                encoding="utf-8",
            )
            r_arr = subprocess.run([str(salus), "check", str(big_arr)], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_arr.returncode, 0)
            self.assertIn("[E_TYPE]", r_arr.stderr)
            self.assertIn("4096", r_arr.stderr)

            big_struct = tmp / "big_struct.sal"
            fields = "\n".join(f"    a{i}: [u8; 4096];" for i in range(17))
            big_struct.write_text(
                f"module m;\n#[repr(C)]\nstruct TooBigStruct {{\n{fields}\n}}\nfn main() {{}}\n",
                encoding="utf-8",
            )
            r_st = subprocess.run([str(salus), "check", str(big_struct)], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_st.returncode, 0)
            self.assertIn("[E_TYPE]", r_st.stderr)
            self.assertIn("65536", r_st.stderr)

            c_src = """
#include <stdint.h>
#include <stdbool.h>
struct BigC {
    int32_t tag;
    int64_t code;
    bool active;
    int32_t vals[8];
};
int64_t c_read_big(const struct BigC* p) {
    if (!p) return -1;
    int64_t sum = p->code + p->tag + (p->active ? 10 : 0);
    for (int i = 0; i < 8; ++i) sum += p->vals[i];
    return sum;
}
void c_mutate_big(struct BigC* p) {
    if (!p) return;
    p->tag += 5;
    p->code *= 2;
    p->active = !p->active;
    p->vals[0] += 100;
    p->vals[7] += 200;
}
"""
            sal_src = """module big_repr_c_marshal;
#[repr(C)]
struct BigC {
    tag: i32;
    code: i64;
    active: bool;
    vals: [i32; 8];
}
extern "C" {
    fn c_read_big(p: &BigC) -> i64;
    fn c_mutate_big(p: &mut BigC);
}
fn main() {
    var vec = Vec::<BigC>::new();
    let x: i32 = 3;
    let c: i64 = 1000;
    vec.push(BigC { tag: x, code: c, active: true, vals: [1, 2, 3, 4, 5, 6, 7, 8] });
    var item = vec.pop();
    if let Some(orig) = item {
        var big = orig;
        let s1 = #[safety("read-big")] unsafe { c_read_big(&big) };
        #[safety("mutate-big")] unsafe { c_mutate_big(&mut big) };
        let s2 = #[safety("read-big-after")] unsafe { c_read_big(&big) };
        io::println(f"sum={s1}->{s2},tag={big.tag},code={big.code},active={big.active},v0={big.vals[0]},v7={big.vals[7]}");
    }
}
"""
            sal_file = tmp / "big_marshal.sal"
            sal_file.write_text(sal_src, encoding="utf-8")
            for mode_name, sanitize, build_flags in (
                ("debug", False, []),
                ("release", False, ["--release"]),
                ("asan", True, ["--sanitize-native"]),
            ):
                with self.subTest(mode=mode_name):
                    obj = self._compile_c(tmp, c_src, sanitize=sanitize)
                    exe = tmp / f"big_{mode_name}"
                    build = subprocess.run(
                        [str(salus), "build", *build_flags, "-o", str(exe), "--link-arg", str(obj), str(sal_file)],
                        cwd=ROOT,
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    self.assertEqual(build.returncode, 0, build.stderr)
                    run = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
                    self.assertEqual(
                        (run.returncode, run.stdout),
                        (0, "sum=1049->2344,tag=8,code=2000,active=false,v0=101,v7=208\n"),
                        run.stderr,
                    )

    def test_ffi_fenv_preservation_and_fp_contract_off(self) -> None:
        salus = self._salus_bin()
        c_src = r"""
#include <fenv.h>
#include <stdint.h>

int32_t c_set_round_toward_zero(void) {
    fesetround(FE_TOWARDZERO);
    return 1;
}

int32_t c_sticky_inexact_only(void) {
    volatile double x = 1.0;
    volatile double y = 3.0;
    volatile double z = x / y;
    (void)z;
    feraiseexcept(FE_INEXACT);
    return 1;
}

int32_t c_is_round_nearest(void) {
    return fegetround() == FE_TONEAREST ? 1 : 0;
}
"""
        sal_fenv = """module ffi_fenv_test;
extern "C" {
    fn c_set_round_toward_zero() -> i32;
    fn c_sticky_inexact_only() -> i32;
    fn c_is_round_nearest() -> i32;
}
fn main() {
    #[safety("test sticky inexact")]
    unsafe {
        let _ = c_sticky_inexact_only();
    }
    let initial_nearest = #[safety("check initial")] unsafe { c_is_round_nearest() };
    io::println(initial_nearest == 1);
    #[safety("test rounding alteration restore")]
    unsafe {
        let _ = c_set_round_toward_zero();
    }
    let after_restore = 1.0 + 3.0 / 18014398509481984.0;
    let is_nearest = #[safety("check restored")] unsafe { c_is_round_nearest() };
    io::println(is_nearest == 1);
    io::println(after_restore > 1.0);
}
"""
        sal_fma = """module fma_contract_off;
fn main() {
    let a = 1.0 + 1.0 / 134217728.0;
    let b = 1.0 - 1.0 / 134217728.0;
    let diff = a * b - 1.0;
    io::println(diff == 0.0);
}
"""
        with tempfile.TemporaryDirectory() as tmp_str:
            tmp = Path(tmp_str)
            sf = tmp / "fenv.sal"
            sf.write_text(sal_fenv, encoding="utf-8")
            obj = self._compile_c(tmp, c_src, sanitize=False)
            exe = tmp / "fenv_bin"
            bld = subprocess.run(
                [str(salus), "build", "-o", str(exe), "--link-arg", str(obj), str(sf)],
                cwd=ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(bld.returncode, 0, bld.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, "true\ntrue\ntrue\n")
            self.assertIn("[W_FP_ENV]", run.stderr)
            self.assertIn("c_set_round_toward_zero", run.stderr)
            self.assertNotIn("c_sticky_inexact_only", run.stderr)

            fma_file = tmp / "fma.sal"
            fma_file.write_text(sal_fma, encoding="utf-8")
            fma_exe = tmp / "fma_rel"
            bld_fma = subprocess.run(
                [str(salus), "build", "--release", "-o", str(fma_exe), str(fma_file)],
                cwd=ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(bld_fma.returncode, 0, bld_fma.stderr)
            run_fma = subprocess.run([str(fma_exe)], capture_output=True, text=True, check=False)
            self.assertEqual((run_fma.returncode, run_fma.stdout, run_fma.stderr), (0, "true\n", ""))

    def test_cl69_ir_no_fast_math_nan_canonicalization_and_ano007_release(self) -> None:
        salus = self._salus_bin()
        c_src = r"""
#include <fenv.h>
#include <stdint.h>
#include <string.h>

double c_nan_from_bits(uint64_t bits) {
    double out = 0.0;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

int32_t c_alter_round_and_ftz(void) {
    fesetround(FE_TOWARDZERO);
#if defined(__aarch64__)
    uint64_t fpcr = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    fpcr |= (1ULL << 24);
    __asm__ __volatile__("msr fpcr, %0" :: "r"(fpcr));
#elif defined(__x86_64__)
    unsigned int mxcsr = __builtin_ia32_stmxcsr();
    mxcsr |= (1U << 15) | (1U << 6);
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return 1;
}
"""
        sal_nan_and_fp = """module cl69_nan_and_fp;
extern "C" {
    fn c_alter_round_and_ftz() -> i32;
}
fn main() {
    let a = 1.0 + 1.0 / 134217728.0;
    let b = 1.0 - 1.0 / 134217728.0;
    let diff = a * b - 1.0;
    let n_pos = f64::NAN;
    let n_neg = -f64::NAN;
    let n_min = f64::NAN.min(1.0);
    let n_max = (-f64::NAN).max(-1.0);
    io::println(f"diff={diff == 0.0}");
    io::println(f"ser={n_pos}|{n_neg}|{n_min}|{n_max}");
    io::println(f"ieee={n_pos == n_pos}|{n_pos != n_neg}|{n_neg.is_nan()}");
    let _ = #[safety("alter fp env")] unsafe { c_alter_round_and_ftz() };
    let after_restore = 1.0 + 3.0 / 18014398509481984.0;
    io::println(f"restored={after_restore > 1.0}");
}
"""
        sal_ffi_nan_reject = """module cl69_ffi_nan_reject;
extern "C" {
    fn c_nan_from_bits(bits: u64) -> f64;
}
fn main() {
    let x = #[safety("nonfinite return")] unsafe { c_nan_from_bits(18444492273895866434) };
    io::println(x);
}
"""
        sal_ir = """module cl69_ir_check;
export fn fma_sensitive(a: f64, b: f64, c: f64) -> f64 {
    a * b + c
}
fn main() {
    let a = 1.0 + 1.0 / 134217728.0;
    let b = 1.0 - 1.0 / 134217728.0;
    io::println(fma_sensitive(a, b, -1.0) == 0.0);
    let neg_nan = -f64::NAN;
    io::println(f"{f64::NAN}|{neg_nan}|{neg_nan == neg_nan}");
}
"""
        sal_ano007_div = """module ano007_div;
fn div_f(a: f64, b: f64) -> f64 { a / b }
fn main() {
    io::println(div_f(1.0, -0.0));
}
"""
        sal_ano007_ovf = """module ano007_ovf;
fn mul_f(a: f64, b: f64) -> f64 { a * b }
fn main() {
    io::println(mul_f(1.0e308, 10.0));
}
"""
        with tempfile.TemporaryDirectory() as tmp_str:
            tmp = Path(tmp_str)
            # 1. Verify emitted LLVM IR disables fast-math and FMA contraction.
            ir_src = tmp / "ir.sal"
            ir_src.write_text(sal_ir, encoding="utf-8")
            ir_emit = subprocess.run([str(salus), "emit-llvm", str(ir_src)], cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual(ir_emit.returncode, 0, ir_emit.stderr)
            for forbidden in ("fmul fast", "fadd fast", "fsub fast", "fmul contract", "fadd contract", "fmul reassoc", "@llvm.fmuladd"):
                self.assertNotIn(forbidden, ir_emit.stdout)
            mir_ir = subprocess.run([str(salus), "run", "--engine", "mir", str(ir_src)], cwd=ROOT, capture_output=True, text=True, check=False)
            self.assertEqual((mir_ir.returncode, mir_ir.stdout, mir_ir.stderr), (0, "true\nnan|nan|false\n", ""))
            for label, extra in (("debug", []), ("release", ["--release"])):
                exe = tmp / f"ir_{label}"
                b = subprocess.run([str(salus), "build", *extra, "-o", str(exe), str(ir_src)], cwd=ROOT, capture_output=True, text=True, check=False)
                self.assertEqual(b.returncode, 0, b.stderr)
                r = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
                self.assertEqual((r.returncode, r.stdout, r.stderr), (0, mir_ir.stdout, ""), label)

            # 2. Verify multi-payload/signed NaN canonicalization and FFI rounding/FTZ restoration in Debug & Release.
            sf = tmp / "nan_fp.sal"
            sf.write_text(sal_nan_and_fp, encoding="utf-8")
            obj = self._compile_c(tmp, c_src, sanitize=False)
            for label, extra in (("debug", []), ("release", ["--release"])):
                exe = tmp / f"nan_fp_{label}"
                b = subprocess.run(
                    [str(salus), "build", *extra, "-o", str(exe), "--link-arg", str(obj), str(sf)],
                    cwd=ROOT,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(b.returncode, 0, b.stderr)
                r = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(
                    r.stdout,
                    "diff=true\nser=nan|nan|nan|nan\nieee=false|true|true\nrestored=true\n",
                    label,
                )
                self.assertIn("[W_FP_ENV]", r.stderr, label)
                self.assertIn("c_alter_round_and_ftz", r.stderr, label)

            # Verify FFI non-finite NaN return is blocked fail-closed at boundary.
            sf_nan = tmp / "ffi_nan.sal"
            sf_nan.write_text(sal_ffi_nan_reject, encoding="utf-8")
            exe_nan = tmp / "ffi_nan_bin"
            bn = subprocess.run(
                [str(salus), "build", "--release", "-o", str(exe_nan), "--link-arg", str(obj), str(sf_nan)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(bn.returncode, 0, bn.stderr)
            rn = subprocess.run([str(exe_nan)], capture_output=True, text=True, check=False)
            self.assertEqual(rn.returncode, 1)
            self.assertIn("[E_RUNTIME]", rn.stderr)

            # 3. Verify ANO-007 float div-by-zero (-0.0) and non-finite arithmetic overflow across MIR, Debug, and --release (-O3).
            for name, src_text, expect_msg in (
                ("div_zero", sal_ano007_div, "division by zero"),
                ("ovf", sal_ano007_ovf, "numeric overflow"),
            ):
                p = tmp / f"{name}.sal"
                p.write_text(src_text, encoding="utf-8")
                mir_r = subprocess.run([str(salus), "run", "--engine", "mir", str(p)], cwd=ROOT, capture_output=True, text=True, check=False)
                self.assertEqual(mir_r.returncode, 1, mir_r.stderr)
                self.assertIn("[E_RUNTIME]", mir_r.stderr)
                self.assertIn(expect_msg, mir_r.stderr)
                for label, extra in (("debug", []), ("release", ["--release"])):
                    exe = tmp / f"{name}_{label}"
                    b = subprocess.run([str(salus), "build", *extra, "-o", str(exe), str(p)], cwd=ROOT, capture_output=True, text=True, check=False)
                    self.assertEqual(b.returncode, 0, b.stderr)
                    nr = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
                    self.assertEqual(nr.returncode, 1, (name, label, nr.stderr))
                    self.assertIn("[E_RUNTIME]", nr.stderr, (name, label))
                    self.assertIn(expect_msg, nr.stderr, (name, label))


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
