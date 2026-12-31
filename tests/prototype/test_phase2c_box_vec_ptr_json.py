#!/usr/bin/env python3
"""Phase 2C (#591) tests for Box<T>, general nested Vec<T>, FFI-bounded unsafe raw pointers, and JsonValue DOM."""
import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv
ENGINES = ("mir", "native")


def sanitizer_env():
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


C_FFI_SHIM = r"""
#include <stdint.h>

int32_t p2c_sum_opaque(const void* buf, int32_t count) {
    if (!buf || count <= 0) return 0;
    const int32_t* p = (const int32_t*)buf;
    int32_t sum = 0;
    for (int32_t i = 0; i < count; ++i) {
        sum += p[i];
    }
    return sum;
}

void p2c_scale_mut(int32_t* buf, int32_t count, int32_t factor) {
    if (!buf || count <= 0) return;
    for (int32_t i = 0; i < count; ++i) {
        buf[i] *= factor;
    }
}

int32_t* p2c_identity_ptr(int32_t* p) {
    return p;
}
"""


class Phase2CBoxVecPtrJsonTests(unittest.TestCase):
    def run_salus(self, *args, cwd=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd or ROOT,
            capture_output=True,
            text=True,
            timeout=90,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return path

    def assert_two_engines(self, tmp: Path, name: str, code: str, expected_out: str, expected_audits=None):
        src = self.write_case(tmp, name, code)
        for engine in ENGINES:
            with self.subTest(case=name, engine=engine):
                res = self.run_salus("run", "--engine", engine, str(src))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out, f"{engine}: {res.stdout!r}")
                if expected_audits is not None:
                    audits = [ln for ln in res.stderr.splitlines() if ln.startswith("audit:")]
                    self.assertEqual(audits, expected_audits, f"{engine}: {res.stderr}")

    def assert_no_sanitizer_errors(self, proc):
        self.assertGreaterEqual(proc.returncode, 0, f"killed by signal: {proc.stderr}")
        self.assertNotIn(proc.returncode, (42, 43), f"sanitizer error ({proc.returncode}):\n{proc.stderr}")
        for marker in ("AddressSanitizer", "UndefinedBehaviorSanitizer", "LeakSanitizer", "runtime error:"):
            self.assertNotIn(marker, proc.stderr, proc.stderr)

    def run_sanitized_native(self, tmp: Path, name: str, code: str, extra_args=()):
        src = self.write_case(tmp, name, code)
        out_bin = tmp / f"{Path(name).stem}_asan"
        bld = self.run_salus("build", "--sanitize-native", *extra_args, "-o", str(out_bin), str(src))
        self.assertEqual(bld.returncode, 0, bld.stderr)
        ran = subprocess.run([str(out_bin)], cwd=ROOT, capture_output=True, text=True, env=sanitizer_env(), timeout=90)
        self.assert_no_sanitizer_errors(ran)
        return ran

    def test_box_core_compat_class_c_and_iterative_deep_drop(self):
        core_code = """
        module box_core;

        struct Counter {
            base: i32;
            step: i32;
            fn sum(&self) -> i32 { self.base + self.step }
            fn bump(&mut self, delta: i32) { self.step += delta; }
        }

        enum Chain {
            End(i32),
            Link(i32, Box<Chain>),
        }

        fn clone_chain(c: &Chain) -> Chain {
            match c {
                Chain::End(v) => Chain::End(v),
                Chain::Link(head, next) => Chain::Link(head, Box::new(clone_chain(&**next))),
            }
        }

        struct Holder {
            inner: Box<String>;
        }

        fn chain_sum(c: &Chain) -> i32 {
            match c {
                Chain::End(v) => v,
                Chain::Link(head, next) => head + chain_sum(&**next),
            }
        }

        fn main() {
            var b = Box::new(10);
            *b = 42;
            let r = &*b;
            io::println(f"scalar={*b}:{*r}");

            var c = Box::new(Counter { base: 3, step: 4 });
            io::println(f"field={c.base}:{c.sum()}");
            c.bump(8);
            let rm = &mut *c;
            rm.base += 7;
            io::println(f"mut={c.base}:{c.step}:{c.sum()}");

            let s1 = Box::new(String::from("salus-box"));
            let s2 = s1.clone();
            let h = Holder { inner: s1 };
            io::println(f"clone={*h.inner}:{*s2}");

            let ch = Chain::Link(10, Box::new(Chain::Link(20, Box::new(Chain::End(5)))));
            let ch2 = clone_chain(&ch);
            io::println(f"chain={chain_sum(&ch)}:{chain_sum(&ch2)}");

            var mb = Box::new(10);
            let rmb: &mut Box<i32> = &mut mb;
            let ri: &mut i32 = &mut **rmb;
            *ri = 99;
            var ch_mut = Box::new(Chain::Link(1, Box::new(Chain::End(2))));
            let rmc: &mut Box<Chain> = &mut ch_mut;
            let ch_ref: &Chain = &**rmc;
            io::println(f"reborrow={*mb}:{chain_sum(ch_ref)}");
        }
        """
        core_expected = (
            "scalar=42:42\n"
            "field=3:7\n"
            "mut=10:12:22\n"
            "clone=salus-box:salus-box\n"
            "chain=35:35\n"
            "reborrow=99:3\n"
        )

        user_box_compat = """
        module user_box_compat;

        struct Box<T> {
            val: T;
            fn get(&self) -> &T { &self.val }
        }

        fn main() {
            let u = Box::<i32> { val: 77 };
            io::println(*u.get());
        }
        """

        class_c_ok = """
        #![safety_class(C)]
        module class_c_box_ok;

        #[init]
        fn make_box() -> Box<i32> {
            let a = Box::new(11);
            let b = a.clone();
            Box::new(*a + *b)
        }

        fn main() {
            let r = make_box();
            io::println(*r);
        }
        """

        deep_drop_ok = """
        module deep_box_ok;

        enum Tree {
            Empty,
            Node(i32, Box<Tree>),
        }

        fn main() {
            var t = Tree::Empty;
            var i: i32 = 0;
            while i < 25000 {
                t = Tree::Node(i, Box::new(t));
                i += 1;
            }
            io::println("built-25000");
        }
        """

        deep_drop_unwind = """
        module deep_box_unwind;

        enum Tree {
            Empty,
            Node(i32, Box<Tree>),
        }

        fn build_and_unwind() {
            var t = Tree::Empty;
            var i: i32 = 0;
            while i < 25000 {
                t = Tree::Node(i, Box::new(t));
                i += 1;
            }
            assert(false);
            let _ = t;
        }

        fn main() {
            build_and_unwind();
        }
        """

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_two_engines(tmp, "box_core.sal", core_code, core_expected)
            self.assert_two_engines(tmp, "user_box_compat.sal", user_box_compat, "77\n")
            self.assert_two_engines(tmp, "class_c_box_ok.sal", class_c_ok, "22\n")
            self.assert_two_engines(tmp, "deep_box_ok.sal", deep_drop_ok, "built-25000\n")

            san_ok = self.run_sanitized_native(tmp, "deep_box_ok_san.sal", deep_drop_ok)
            self.assertEqual(san_ok.returncode, 0)
            self.assertEqual(san_ok.stdout, "built-25000\n")

            # Deep iterative drop during panic unwinding across MIR + native and ASan/LSan
            unwind_src = self.write_case(tmp, "deep_box_unwind.sal", deep_drop_unwind)
            for engine in ENGINES:
                with self.subTest(case="deep_box_unwind", engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(unwind_src))
                    self.assertEqual(res.returncode, 1, f"{engine}: {res.stderr}")
            san_unwind = self.run_sanitized_native(tmp, "deep_box_unwind_san.sal", deep_drop_unwind)
            self.assertEqual(san_unwind.returncode, 1)

            bad_mut_reborrow = """
            module bad_mut_reborrow;
            fn bad(rb: &Box<i32>) {
                let _m = &mut **rb;
            }
            fn main() {}
            """
            bad_src = self.write_case(tmp, "bad_mut_reborrow.sal", bad_mut_reborrow)
            chk = self.run_salus("check", str(bad_src))
            self.assertNotEqual(chk.returncode, 0)
            self.assertIn("[E_BORROW]", chk.stderr, chk.stderr)

    def test_nested_vectors_and_unwind_leak_free(self):
        nested_code = """
        module nested_vecs;

        #[derive(Clone)]
        struct Node {
            val: i32;
            next: Option<Box<Node>>;
        }

        #[derive(Clone)]
        struct Label {
            text: String;
        }

        fn sum_node(n: &Node) -> i32 {
            match &n.next {
                Some(b) => n.val + sum_node(&**b),
                None => n.val,
            }
        }

        fn main() {
            var vv = Vec::<Vec<i32>>::new();
            var r0 = Vec::<i32>::new();
            r0.push(1);
            r0.push(2);
            var r1 = Vec::<i32>::new();
            r1.push(3);
            r1.push(4);
            vv.push(r0);
            vv.push(r1);
            var vv2 = vv.clone();
            vv2[0].push(99);
            io::println(f"vv={vv.len()}:{vv[0].len()}:{vv[0][1]}:{vv2[0].len()}:{vv2[0][2]}");

            var opt_boxes = Vec::<Option<Box<i32>>>::new();
            opt_boxes.push(Some(Box::new(10)));
            opt_boxes.push(None);
            opt_boxes.push(Some(Box::new(30)));
            var ob_sum: i32 = 0;
            for ob in &opt_boxes {
                match ob {
                    Some(b) => { let r = &**b; ob_sum += *r; },
                    None => { ob_sum += 1; },
                }
            }
            io::println(f"opt_boxes={ob_sum}");

            var nodes = Vec::<Box<Node>>::new();
            nodes.push(Box::new(Node { val: 5, next: Some(Box::new(Node { val: 6, next: None })) }));
            let nodes2 = nodes.clone();
            let n0 = &nodes[0];
            let n20 = &nodes2[0];
            io::println(f"nodes={sum_node(&**n0)}:{sum_node(&**n20)}");

            var arr_vec = Vec::<[i32; 3]>::new();
            arr_vec.push([10, 20, 30]);
            arr_vec.push([1, 2, 3]);
            io::println(f"arr_vec={arr_vec[0][2]}:{arr_vec[1][0]}");

            var tup_vec = Vec::<(str, i32)>::new();
            tup_vec.push(("alpha", 7));
            tup_vec.push(("beta", 8));
            io::println(f"tup_vec={tup_vec[0].0}:{tup_vec[1].1}");

            var phis = Vec::<Phi<str>>::new();
            phis.push(Phi::new("MRN-1"));
            phis.push(Phi::new("MRN-2"));
            let _ = phis[0].clone().reveal("vec-phi-0");
            io::println(f"phis={phis.len()}");

            var owned_strs = Vec::<Box<Label>>::new();
            owned_strs.push(Box::new(Label { text: String::from("a") }));
            owned_strs.push(Box::new(Label { text: String::from("bb") }));
            owned_strs.push(Box::new(Label { text: String::from("ccc") }));
            owned_strs.push(Box::new(Label { text: String::from("dddd") }));
            owned_strs.remove(0);
            owned_strs.swap_remove(0);
            owned_strs.retain(|item| text::byte_len(item.text) > 2);
            io::println(f"rem={owned_strs.len()}:{owned_strs[0].text}");
        }
        """
        # Hand-derived: remove(0) -> [bb, ccc, dddd]; swap_remove(0) -> [dddd, ccc]; retain(len > 2) -> [dddd, ccc].
        nested_expected = (
            "vv=2:2:2:3:99\n"
            "opt_boxes=41\n"
            "nodes=11:11\n"
            "arr_vec=30:1\n"
            "tup_vec=alpha:8\n"
            "phis=2\n"
            "rem=2:dddd\n"
        )

        nested_unwind = """
        module nested_vecs_unwind;

        fn work(fail: bool) {
            var vv = Vec::<Vec<Box<String>>>::new();
            var inner = Vec::<Box<String>>::new();
            inner.push(Box::new(String::from("x")));
            inner.push(Box::new(String::from("yy")));
            inner.push(Box::new(String::from("zzz")));
            inner.remove(0);
            inner.swap_remove(0);
            vv.push(inner);
            var second = Vec::<Box<String>>::new();
            second.push(Box::new(String::from("drop-me")));
            vv.push(second);
            vv.retain(|row| row.len() > 0);
            let _dup = vv.clone();
            if fail {
                assert(false);
            }
        }

        fn main() {
            work(false);
            work(true);
        }
        """

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_two_engines(
                tmp,
                "nested_vecs.sal",
                nested_code,
                nested_expected,
                expected_audits=["audit:vec-phi-0"],
            )
            san_normal = self.run_sanitized_native(tmp, "nested_vecs_san.sal", nested_code)
            self.assertEqual(san_normal.returncode, 0)
            self.assertEqual(san_normal.stdout, nested_expected)

            unwind_src = self.write_case(tmp, "nested_vecs_unwind.sal", nested_unwind)
            for engine in ENGINES:
                with self.subTest(case="nested_vecs_unwind", engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(unwind_src))
                    self.assertEqual(res.returncode, 1, f"{engine}: {res.stderr}")
            san_unwind = self.run_sanitized_native(tmp, "nested_vecs_unwind_san.sal", nested_unwind)
            self.assertEqual(san_unwind.returncode, 1)

    def test_ffi_raw_ptrs_slices_and_c_abi_roundtrip(self):
        ptr_parity = """
        module raw_ptr_parity;

        struct Packet {
            tag: i32;
            val: i64;
        }

        fn main() {
            var x: i32 = 15;
            let pc: *const i32 = ptr::from_ref(&x);
            let pv: *const void = pc.cast::<void>();
            let back: *const i32 = pv.cast::<i32>();
            let nptr: *const i32 = ptr::null::<i32>();
            let mnull: *mut i32 = ptr::null_mut::<i32>();
            io::println(f"null={nptr.is_null()}:{mnull.is_null()}:{pc.is_null()}");

            let pm: *mut i32 = ptr::from_mut(&mut x);
            #[safety("bounded local pointer deref/write")]
            unsafe {
                let before = *back;
                *pm = before + 25;
                let len1: usize = 1;
                let s1 = slice::from_raw_parts(ptr::from_ref(&x), len1);
                let len0: usize = 0;
                let s0 = slice::from_raw_parts(ptr::from_ref(&x), len0);
                io::println(f"after={x}:{s1.len()}:{s1[0]}:{s0.len()}");
            }

            var arr: [i32; 4] = [2, 4, 6, 8];
            let ap = ptr::from_mut(&mut arr[0]);
            #[safety("contiguous array raw slice")]
            unsafe {
                let len4: usize = 4;
                let ms = slice::from_raw_parts_mut(ap, len4);
                ms[1] = 40;
                ms[3] = 80;
                let cs = slice::from_raw_parts(ptr::from_ref(&arr[0]), len4);
                io::println(f"arr={cs[0]}:{cs[1]}:{cs[2]}:{cs[3]}");
            }

            var pkt = Packet { tag: 7, val: 900 };
            let sp: *mut Packet = ptr::from_mut(&mut pkt);
            #[safety("FFI-safe Copy struct pointer read/write")]
            unsafe {
                let cp = *sp;
                *sp = Packet { tag: cp.tag + 1, val: cp.val + 100 };
                io::println(f"pkt={pkt.tag}:{pkt.val}");
            }
        }
        """
        ptr_expected = (
            "null=true:true:false\n"
            "after=40:1:40:0\n"
            "arr=2:40:6:80\n"
            "pkt=8:1000\n"
        )

        panic_two_engines = [
            (
                "null_read",
                """
                module panic_null_read;
                fn main() {
                    let p = ptr::null::<i32>();
                    #[safety("test null read trap")]
                    unsafe {
                        let _v = *p;
                    }
                }
                """,
                "null pointer",
            ),
            (
                "null_write",
                """
                module panic_null_write;
                fn main() {
                    let p = ptr::null_mut::<i32>();
                    #[safety("test null write trap")]
                    unsafe {
                        *p = 5;
                    }
                }
                """,
                "null pointer",
            ),
            (
                "null_slice_nonempty",
                """
                module panic_null_slice;
                fn main() {
                    let p = ptr::null::<i32>();
                    #[safety("test null slice trap")]
                    unsafe {
                        let len: usize = 1;
                        let _s = slice::from_raw_parts(p, len);
                    }
                }
                """,
                "null pointer passed to slice::from_raw_parts",
            ),
            (
                "null_slice_zero",
                """
                module panic_null_slice_zero;
                fn main() {
                    let p = ptr::null::<i32>();
                    #[safety("test zero-len null slice trap")]
                    unsafe {
                        let len: usize = 0;
                        let _s = slice::from_raw_parts(p, len);
                    }
                }
                """,
                "null pointer passed to slice::from_raw_parts",
            ),
        ]

        panic_extent_mir = [
            (
                "single_var_overrun",
                """
                module panic_single_overrun;
                fn main() {
                    let x = 42;
                    let p = ptr::from_ref(&x);
                    #[safety("test extent bounds trap on single var")]
                    unsafe {
                        let len: usize = 2;
                        let _s = slice::from_raw_parts(p, len);
                    }
                }
                """,
                "exceeds accessible extent",
            ),
            (
                "array_overrun",
                """
                module panic_array_overrun;
                fn main() {
                    let a = [1, 2];
                    let p = ptr::from_ref(&a[0]);
                    #[safety("test extent bounds trap on fixed array")]
                    unsafe {
                        let len: usize = 3;
                        let _s = slice::from_raw_parts(p, len);
                    }
                }
                """,
                "exceeds accessible extent",
            ),
        ]

        static_rejects = [
            (
                "ptr_sub",
                """
                module reject_ptr_sub;
                fn main() {
                    let a = [1, 2];
                    let p = ptr::from_ref(&a[0]);
                    #[safety("reject pointer subtraction")]
                    unsafe { let _q = p.sub(1); }
                }
                """,
                "[E_TYPE]",
            ),
            (
                "ptr_offset",
                """
                module reject_ptr_offset;
                fn main() {
                    let a = [1, 2];
                    let p = ptr::from_ref(&a[0]);
                    #[safety("reject pointer offset")]
                    unsafe { let _q = p.offset(1); }
                }
                """,
                "[E_TYPE]",
            ),
            (
                "ptr_minus_op",
                """
                module reject_ptr_minus;
                fn main() {
                    let a = [1, 2];
                    let p = ptr::from_ref(&a[0]);
                    #[safety("reject pointer - op")]
                    unsafe { let _q = p - 1; }
                }
                """,
                "[E_TYPE]",
            ),
            (
                "return_raw_slice_no_param",
                """
                module reject_ret_raw_slice;
                fn make(p: *const i32, len: usize) -> &[i32] {
                    #[safety("reject return of raw slice")]
                    unsafe { slice::from_raw_parts(p, len) }
                }
                fn main() {}
                """,
                "[E_BORROW]",
            ),
        ]

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_two_engines(tmp, "raw_ptr_parity.sal", ptr_parity, ptr_expected)

            for name, src_code, needle in panic_two_engines:
                src = self.write_case(tmp, f"{name}.sal", src_code)
                for engine in ENGINES:
                    with self.subTest(case=name, engine=engine):
                        res = self.run_salus("run", "--engine", engine, str(src))
                        self.assertNotEqual(res.returncode, 0, f"{engine}: {res.stdout}")
                        self.assertIn(needle, res.stderr, f"{engine}: {res.stderr}")

            for name, src_code, needle in panic_extent_mir:
                src = self.write_case(tmp, f"{name}.sal", src_code)
                with self.subTest(case=name, engine="mir"):
                    res = self.run_salus("run", "--engine", "mir", str(src))
                    self.assertNotEqual(res.returncode, 0, f"mir: {res.stdout}")
                    self.assertIn(needle, res.stderr, f"mir: {res.stderr}")

            for name, src_code, needle in static_rejects:
                src = self.write_case(tmp, f"{name}.sal", src_code)
                with self.subTest(case=name):
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} unexpectedly passed check")
                    self.assertIn(needle, res.stderr, res.stderr)

            cc = shutil.which("cc") or shutil.which("clang")
            ar = shutil.which("ar")
            if cc and ar:
                c_file = tmp / "p2c_shim.c"
                o_file = tmp / "p2c_shim.o"
                a_file = tmp / "libp2c_shim.a"
                c_file.write_text(C_FFI_SHIM, encoding="utf-8")
                comp = subprocess.run([cc, "-c", "-O2", str(c_file), "-o", str(o_file)], capture_output=True, text=True)
                self.assertEqual(comp.returncode, 0, comp.stderr)
                arch = subprocess.run([ar, "rcs", str(a_file), str(o_file)], capture_output=True, text=True)
                self.assertEqual(arch.returncode, 0, arch.stderr)

                ffi_code = """
                module c_ffi_raw_ptr;

                extern "C" {
                    fn p2c_sum_opaque(buf: *const void, count: i32) -> i32;
                    fn p2c_scale_mut(buf: *mut i32, count: i32, factor: i32);
                    fn p2c_identity_ptr(p: *mut i32) -> *mut i32;
                }

                export fn main() {
                    var nums: [i32; 4] = [3, 5, 7, 11];
                    var single: i32 = 19;
                    #[safety("FFI round-trip with opaque void* and contiguous slice bounds")]
                    unsafe {
                        let initial = p2c_sum_opaque(ptr::from_ref(&nums[0]).cast::<void>(), 4);
                        p2c_scale_mut(ptr::from_mut(&mut nums[0]), 4, 3);
                        let len4: usize = 4;
                        let scaled = slice::from_raw_parts(ptr::from_ref(&nums[0]), len4);
                        let sp = p2c_identity_ptr(ptr::from_mut(&mut single));
                        let len1: usize = 1;
                        let one = slice::from_raw_parts_mut(sp, len1);
                        one[0] += 1;
                        io::println(f"sum={initial}:{scaled[0]}:{scaled[3]}:single={single}");
                    }
                }
                """
                ran = self.run_sanitized_native(
                    tmp,
                    "c_ffi_raw_ptr.sal",
                    ffi_code,
                    extra_args=("--link-arg", str(a_file)),
                )
                self.assertEqual(ran.returncode, 0, ran.stderr)
                self.assertEqual(ran.stdout, "sum=26:9:33:single=20\n")

    def test_json_value_dom_zero_reparse_and_asan(self):
        nested_128_ok = ("[" * 128) + "1" + ("]" * 128)
        nested_129_bad = ("[" * 129) + "1" + ("]" * 129)
        dom_code = r"""
        module json_dom_demo;
        import salus.json;

        fn describe_scalar(v: &json::JsonValue) -> str {
            match v {
                json::JsonValue::Null => "null",
                json::JsonValue::Bool(b) => if b { "bool:true" } else { "bool:false" },
                json::JsonValue::Int(n) => f"int:{n}",
                json::JsonValue::Number(s) => f"num:{s}",
                json::JsonValue::Str(s) => f"str:{s}",
                json::JsonValue::Array(items) => f"arr:{items.len()}",
                json::JsonValue::Object(fields) => f"obj:{fields.len()}",
            }
        }

        fn main() {
            let doc = "{\"flag\":true,\"off\":false,\"none\":null,\"zero\":0,\"neg\":-42,\"min_i64\":-9223372036854775808,\"flt\":1.5,\"exp\":1e10,\"neg_zero\":-0,\"big\":999999999999999999999999,\"text\":\"A\\n\\t\\\"\\\\\\/\\u0042\\uD83D\\uDE00\",\"arr\":[10,{\"k\":\"v\"},null]}";
            let root = json::parse(doc);
            if let Some(v) = root {
                io::println(f"root={describe_scalar(&v)}:len={json::dom_len(&v)}");
                io::println(f"flag={json::dom_get_bool(&v, "flag") ?? false}:off={json::dom_get_bool(&v, "off") ?? true}");
                io::println(f"null={json::dom_is_null_at(&v, "none")}:arr_null={json::dom_is_null_at(&v, "arr.2")}:not_null={json::dom_is_null(&v)}");
                io::println(f"neg={json::dom_get_i64(&v, "neg") ?? 0}:min={json::dom_get_i64(&v, "min_i64") ?? 0}");
                io::println(f"flt={json::dom_get_num_str(&v, "flt") ?? ""}:big={json::dom_get_num_str(&v, "big") ?? ""}:exp={json::dom_get_num_str(&v, "exp") ?? ""}");
                io::println(f"str={json::dom_get_str(&v, "arr.1.k") ?? ""}:arr_len={json::dom_array_len(&v, "arr")}:arr0={json::dom_get_i64(&v, "arr.0") ?? 0}");
                io::println(f"has={json::dom_has_path(&v, "arr.1.k")}:miss={json::dom_has_path(&v, "arr.9")}");

                let dec = json::dom_get_str(&v, "text") ?? "";
                io::println(f"dec_len={text::byte_len(dec)}:b0={text::byte_at(dec, 0)}");

                let ser = json::dom_stringify(&v);
                if let Some(rt) = json::parse(ser) {
                    io::println(f"rt={json::dom_get_str(&rt, "arr.1.k") ?? ""}:{json::dom_get_i64(&rt, "neg") ?? 0}:{json::dom_get_num_str(&rt, "big") ?? ""}");
                }
            }

            if let Some(ra) = json::parse("[10, 20, 30]") {
                io::println(f"root_arr={json::dom_array_len(&ra, "")}");
            }
            if let Some(rn) = json::parse("null") {
                io::println(f"root_null={json::dom_is_null(&rn)}");
            }
            if let Some(rb) = json::parse("false") {
                io::println(f"root_bool={json::dom_as_bool(&rb) ?? true}");
            }
            if let Some(ri) = json::parse("-9") {
                io::println(f"root_int={json::dom_as_i64(&ri) ?? 0}");
            }
            if let Some(rnum) = json::parse("3.25") {
                io::println(f"root_num={json::dom_as_num_str(&rnum) ?? ""}");
            }

            let ok_128 = json::parse("__NESTED_128__");
            let bad_129 = json::parse("__NESTED_129__");
            var bad_count: i32 = 0;
            if let None = json::parse("") { bad_count += 1; }
            if let None = json::parse("   ") { bad_count += 1; }
            if let None = json::parse("[1,") { bad_count += 1; }
            if let None = json::parse("{\"a\":1,}") { bad_count += 1; }
            if let None = json::parse("\"unterminated") { bad_count += 1; }
            if let None = json::parse("\"\\x\"") { bad_count += 1; }
            if let None = json::parse("\"\\uD800\"") { bad_count += 1; }
            if let None = json::parse("\"\\uDC00\"") { bad_count += 1; }
            if let None = json::parse("\"\\uD800\\u0041\"") { bad_count += 1; }
            if let None = json::parse("01") { bad_count += 1; }
            if let None = json::parse("-01") { bad_count += 1; }
            if let None = json::parse("1.") { bad_count += 1; }
            if let None = json::parse("1e") { bad_count += 1; }
            if let None = json::parse("true false") { bad_count += 1; }
            if let None = json::parse("\"a\nb\"") { bad_count += 1; }
            let depth_ok = match ok_128 { Some(_) => true, None => false };
            let depth_bad = match bad_129 { None => true, Some(_) => false };
            io::println(f"depth={depth_ok}:{depth_bad}:bad={bad_count}");
        }
        """.replace("__NESTED_128__", nested_128_ok).replace("__NESTED_129__", nested_129_bad)
        dom_expected = (
            "root=obj:12:len=12\n"
            "flag=true:off=false\n"
            "null=true:arr_null=true:not_null=false\n"
            "neg=-42:min=-9223372036854775808\n"
            "flt=1.5:big=999999999999999999999999:exp=1e10\n"
            "str=v:arr_len=3:arr0=10\n"
            "has=true:miss=false\n"
            "dec_len=11:b0=65\n"
            "rt=v:-42:999999999999999999999999\n"
            "root_arr=3\n"
            "root_null=true\n"
            "root_bool=false\n"
            "root_int=-9\n"
            "root_num=3.25\n"
            "depth=true:true:bad=15\n"
        )
        # dec bytes: 'A' (1) + '\n' (1) + '\t' (1) + '"' (1) + '\' (1) + '/' (1) + 'B' (1) + U+1F600 (4) = 11!

        dom_unwind = """
        module json_dom_unwind;
        import salus.json;

        fn parse_and_drop(fail: bool) {
            let doc = "{\\"items\\":[{\\"k\\":\\"alpha\\"},{\\"k\\":\\"beta\\"}],\\"ok\\":true}";
            let parsed = json::parse(doc);
            if let Some(dom) = parsed {
                let _ = json::dom_stringify(&dom);
                if fail {
                    assert(false);
                }
            }
        }

        fn main() {
            parse_and_drop(false);
            parse_and_drop(true);
        }
        """

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_two_engines(tmp, "json_dom_demo.sal", dom_code, dom_expected)
            san_ok = self.run_sanitized_native(tmp, "json_dom_demo_san.sal", dom_code)
            self.assertEqual(san_ok.returncode, 0)
            self.assertEqual(san_ok.stdout, dom_expected)

            unwind_src = self.write_case(tmp, "json_dom_unwind.sal", dom_unwind)
            for engine in ENGINES:
                with self.subTest(case="json_dom_unwind", engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(unwind_src))
                    self.assertEqual(res.returncode, 1, f"{engine}: {res.stderr}")
            san_unwind = self.run_sanitized_native(tmp, "json_dom_unwind_san.sal", dom_unwind)
            self.assertEqual(san_unwind.returncode, 1)

    def test_ast_freeze_rejects_phase2c_features_in_ast_and_default_repl(self):
        frozen_cases = [
            (
                "box_new",
                """
                module ast_box;
                fn main() {
                    io::println("must-not-print");
                    let b = Box::new(10);
                    io::println(*b);
                }
                """,
                "Box<T>",
            ),
            (
                "nested_vec",
                """
                module ast_nested_vec;
                fn main() {
                    io::println("must-not-print");
                    var vv = Vec::<Vec<i32>>::new();
                    io::println(vv.len());
                }
                """,
                "Vec<T>",
            ),
            (
                "json_dom",
                """
                module ast_json_dom;
                import salus.json;
                fn main() {
                    io::println("must-not-print");
                    let _ = json::parse("{}");
                }
                """,
                "recursive container",
            ),
            (
                "raw_ptr",
                """
                module ast_raw_ptr;
                fn main() {
                    io::println("must-not-print");
                    let x = 1;
                    let p = ptr::from_ref(&x);
                    #[safety("ast freeze check")]
                    unsafe {
                        let len: usize = 1;
                        let s = slice::from_raw_parts(p, len);
                        io::println(s[0]);
                    }
                }
                """,
                "raw pointer",
            ),
        ]
        legacy_ast_ok = """
        module legacy_ast_ok;
        import salus.json;
        fn main() {
            var xs = Vec::<i32>::new();
            xs.push(7);
            io::println(f"{xs[0]}:{json::is_valid(\"{}\")}");
        }
        """
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, code, needle in frozen_cases:
                src = self.write_case(tmp, f"{name}.sal", code)
                with self.subTest(case=name):
                    ast = self.run_salus("run", "--engine", "ast", str(src))
                    self.assertEqual(ast.returncode, 1, ast.stderr)
                    self.assertEqual(ast.stdout, "", f"{name}: AST engine printed before E_AST")
                    self.assertIn("[E_AST]", ast.stderr)
                    self.assertIn(needle, ast.stderr)

            legacy_src = self.write_case(tmp, "legacy_ast_ok.sal", legacy_ast_ok)
            legacy_res = self.run_salus("run", "--engine", "ast", str(legacy_src))
            self.assertEqual((legacy_res.returncode, legacy_res.stdout, legacy_res.stderr), (0, "7:true\n", ""))

            repl_script = (
                "let kept: i32 = 77;\n"
                "Box::new(10)\n"
                "Vec::<Vec<i32>>::new()\n"
                "kept\n"
                ":quit\n"
            )
            repl_ast = subprocess.run(
                [str(SALUS), "repl", "--engine", "ast"],
                input=repl_script,
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(repl_ast.returncode, 0, repl_ast.stderr)
            self.assertIn("kept : i32\n", repl_ast.stdout)
            self.assertIn("77\n", repl_ast.stdout)
            self.assertEqual(repl_ast.stderr.count("[E_AST]"), 2, repl_ast.stderr)

            repl_mir = subprocess.run(
                [str(SALUS), "repl"],
                input=repl_script,
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(repl_mir.returncode, 0, repl_mir.stderr)
            self.assertEqual(repl_mir.stderr, "", repl_mir.stderr)
            self.assertIn("kept : i32\n", repl_mir.stdout)
            self.assertIn("<Box<i32>>\n", repl_mir.stdout)
            self.assertIn("<Vec<Vec<i32>>>\n", repl_mir.stdout)
            self.assertIn("77\n", repl_mir.stdout)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
