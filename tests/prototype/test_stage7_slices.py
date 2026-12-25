#!/usr/bin/env python3
"""Stage 7B tests for zero-copy &[T] and &mut [T] slices across all 3 engines, ASan/UBSan, Class C, fmt, and LSP."""
import json
import os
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
ENGINES = ("ast", "mir", "native")


def sanitizer_env():
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


def _lsp_frame(msg: dict) -> bytes:
    body = json.dumps(msg).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def _read_lsp_messages(raw: bytes) -> list[dict]:
    msgs = []
    pos = 0
    while pos < len(raw):
        sep = raw.find(b"\r\n\r\n", pos)
        if sep < 0:
            break
        headers = raw[pos:sep].decode("ascii", errors="replace")
        length = None
        for line in headers.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        if length is None:
            break
        start = sep + 4
        end = start + length
        msgs.append(json.loads(raw[start:end].decode("utf-8")))
        pos = end
    return msgs


class Stage7SlicesTests(unittest.TestCase):
    def run_salus(self, *args, cwd=None, input_bytes=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd,
            input=input_bytes,
            capture_output=True,
            text=input_bytes is None,
            timeout=60,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return path

    def assert_three_engines(self, tmp: Path, name: str, code: str, expected_out: str, expected_audits=None):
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

    def test_slice_ranges_coercions_methods_and_subslices_three_engines(self):
        code = """
        module slice_basics;

        fn sum(s: &[i32]) -> i32 {
            var acc: i32 = 0;
            for x in s { acc += x; }
            acc
        }

        fn opt_or(o: Option<i32>) -> i32 {
            match o { Some(v) => v, None => -1 }
        }

        fn main() {
            var a: [i32; 5] = [1, 2, 4, 8, 16];
            var v = Vec::<i32>::new();
            v.push(10); v.push(20); v.push(30); v.push(40);

            let s_mid = &a[1..4];
            let s_inc = &a[1..=3];
            let s_from = &a[3..];
            let s_to = &a[..2];
            let s_to_inc = &a[..=2];
            let s_all: &[i32] = &a;
            let s_sub = &s_mid[1..3];
            let v_all: &[i32] = &v;
            let v_sub = &v[1..=2];

            io::println(f"{sum(s_mid)}:{sum(s_inc)}:{sum(s_from)}:{sum(s_to)}:{sum(s_to_inc)}:{sum(s_all)}:{sum(s_sub)}");
            io::println(f"{v_all.len()}:{v_sub.len()}:{opt_or(v_sub.first())}:{opt_or(v_sub.last())}:{opt_or(v_sub.get(1))}:{opt_or(v_sub.get(9))}");

            let empty_a: [i32; 0] = [];
            let empty_v = Vec::<i32>::new();
            let es1 = &empty_a[..];
            let es2 = &empty_v[..];
            let es3 = &a[3..3];
            let es4 = &es1[0..0];
            io::println(f"{es1.is_empty()}:{es2.is_empty()}:{es3.is_empty()}:{es4.len()}:{opt_or(es1.first())}:{opt_or(es3.last())}");

            let ma = &mut a[1..3];
            ma[0] = 200;
            let sa: &[i32] = ma;
            let sa0 = sa[0];
            io::println(f"{sa0}:{a[1]}:{a[2]}");

            let mv: &mut [i32] = &mut v;
            mv[3] = 400;
            io::println(f"{v[3]}");
        }
        """
        expected = (
            "14:14:24:3:7:31:12\n"
            "4:2:20:30:30:-1\n"
            "true:true:true:0:-1:-1\n"
            "200:200:4\n"
            "400\n"
        )
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(Path(td), "basics.sal", code, expected)

    def test_slice_loops_and_owned_single_drop_three_engines(self):
        code = """
        module slice_owned_loops;

        struct Pair {
            a: i32;
            b: i32;
        }

        struct Token {
            label: str;
            ~Token() { trace::audit(self.label); }
        }

        fn sum_pairs(ps: &[Pair]) -> i32 {
            var acc: i32 = 0;
            for p in ps { acc += p.a + p.b; }
            acc
        }

        fn inspect_tokens(ts: &[Token]) {
            for tok in ts {
                io::println(tok.label);
            }
            io::println("after-loop");
        }

        fn run_owned() {
            let pairs: [Pair; 2] = [Pair { a: 1, b: 2 }, Pair { a: 3, b: 4 }];
            io::println(sum_pairs(&pairs));

            var vec = Vec::<Token>::new();
            vec.push(Token { label: "v1" });
            vec.push(Token { label: "v2" });
            inspect_tokens(&vec);

            let arr: [Token; 2] = [Token { label: "a1" }, Token { label: "a2" }];
            inspect_tokens(&arr[..]);
            io::println("leaving-scope");
        }

        fn main() {
            run_owned();
            io::println("done");
        }
        """
        expected_out = "10\nv1\nv2\nafter-loop\na1\na2\nafter-loop\nleaving-scope\ndone\n"
        # Destroyed in reverse declaration order (`arr`, then `vec`) on run_owned exit:
        expected_audits = ["audit:a2", "audit:a1", "audit:v2", "audit:v1"]
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(Path(td), "owned_loops.sal", code, expected_out, expected_audits)

    def test_slice_mutation_places_cow_and_retain_three_engines(self):
        code = """
        module slice_mutations;

        struct Item {
            x: i32;
            y: i32;
        }

        struct Wrap {
            arr: [i32; 4];
        }

        struct BoxWrap {
            arr: [i32; 4];
            tag: String;
        }

        struct Tracked {
            id: i32;
            tag: str;
            ~Tracked() { trace::audit(self.tag); }
        }

        struct Row {
            vals: [i32; 2];
        }

        fn bump_first(m: &mut [i32], delta: i32) {
            if !m.is_empty() { m[0] += delta; }
        }

        fn main() {
            var a: [i32; 4] = [1, 2, 3, 4];
            let a_copy = a;
            let m = &mut a[1..3];
            m[0] = 20;
            m[1] += 30;
            io::println(f"{a_copy[1]}:{a_copy[2]}:{a[1]}:{a[2]}");

            var items: [Item; 2] = [Item { x: 1, y: 2 }, Item { x: 3, y: 4 }];
            let mi = &mut items[..];
            mi[1].x = 99;
            io::println(f"{items[0].x}:{items[1].x}");

            var mat: [[i32; 2]; 2] = [[1, 2], [3, 4]];
            let mm: &mut [[i32; 2]] = &mut mat[..];
            mm[1][0] = 77;
            io::println(f"{mat[0][0]}:{mat[1][0]}:{mat[1][1]}");

            var w = Wrap { arr: [5, 6, 7, 8] };
            bump_first(&mut w.arr[1..], 100);
            io::println(f"{w.arr[0]}:{w.arr[1]}:{w.arr[2]}");

            var bw = BoxWrap { arr: [1, 2, 3, 4], tag: String::from("ok") };
            bump_first(&mut bw.arr[2..], 50);
            io::println(f"{bw.tag}:{bw.arr[2]}");

            var mat2: [[i32; 200]; 2] = [[5; 200]; 2];
            bump_first(&mut mat2[1][10..], 4);
            io::println(f"{mat2[0][10]}:{mat2[1][10]}:{mat2[1][11]}");

            var vec_arr = Vec::<Row>::new();
            vec_arr.push(Row { vals: [11, 12] });
            vec_arr.push(Row { vals: [21, 22] });
            bump_first(&mut vec_arr[1].vals[..], 9);
            io::println(f"{vec_arr[0].vals[0]}:{vec_arr[1].vals[0]}");

            var big: [i32; 200] = [7; 200];
            let big_copy = big;
            let s_big = &big[10..20];
            let sub_big = &s_big[2..5];
            io::println(f"{sub_big.len()}:{sub_big[0]}");
            let m_big = &mut big[10..15];
            m_big[2] = 42;
            io::println(f"{big_copy[12]}:{big[11]}:{big[12]}:{big[13]}");

            var nums = Vec::<i32>::new();
            nums.push(-1); nums.push(5); nums.push(-2); nums.push(9);
            nums.retain(|x| x > 0);
            let rs = &nums[..];
            io::println(f"{rs.len()}:{rs[0]}:{rs[1]}");

            var tvec = Vec::<Tracked>::new();
            tvec.push(Tracked { id: 1, tag: "t1" });
            tvec.push(Tracked { id: 2, tag: "t2" });
            let mt = &mut tvec[..];
            mt[0].id = 88;
            mt[1] = Tracked { id: 3, tag: "t3" };
            io::println(f"{tvec[0].id}:{tvec[1].id}");
        }
        """
        expected_out = (
            "2:3:20:33\n"
            "1:99\n"
            "1:77:4\n"
            "5:106:7\n"
            "ok:53\n"
            "5:9:5\n"
            "11:30\n"
            "3:7\n"
            "7:7:42:7\n"
            "2:5:9\n"
            "88:3\n"
        )
        # Replacing tvec[1] drops t2 immediately; scope exit drops tvec in reverse order (t3, t1):
        expected_audits = ["audit:t2", "audit:t3", "audit:t1"]
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(Path(td), "mutations.sal", code, expected_out, expected_audits)

    def test_slice_returns_generics_ucum_phi_narrow_and_strings_three_engines(self):
        code = """
        module slice_types;

        struct Wrap {
            arr: [i32; 4];
        }

        fn field_slice(w: &Wrap) -> &[i32] {
            &w.arr[1..]
        }

        fn pick(s: &[i32], drop_head: bool) -> &[i32] {
            if drop_head && !s.is_empty() {
                let sub = &s[1..];
                sub
            } else {
                s
            }
        }

        fn join_mut(m: &mut [i32], s: &[i32], take_m: bool) -> &[i32] {
            match take_m {
                true => m,
                false => s,
            }
        }

        fn slice_len_gen<T>(s: &[T]) -> i32 { s.len() }

        fn total_dose(d: &[f64[mg]]) -> f64[mg] {
            var acc = 0.0[mg];
            for x in d { acc += x; }
            acc
        }

        fn count_phi(p: &[Phi<i32>]) -> i32 { p.len() }

        fn main() {
            let w = Wrap { arr: [10, 20, 30, 40] };
            let fw = field_slice(&w);
            io::println(f"{fw.len()}:{fw[0]}:{fw[2]}");

            var a: [i32; 3] = [10, 20, 30];
            let b: [i32; 2] = [1, 2];
            let t = pick(&a, true);
            let t0 = t[0];
            let tlen = t.len();
            let u = join_mut(&mut a[..1], &b, true);
            let u0 = u[0];
            io::println(f"{t0}:{tlen}:{u0}:{slice_len_gen(&a)}");

            let d: [f64[mg]; 2] = [1.5[mg], 2.5[mg]];
            let p: [Phi<i32>; 2] = [Phi::new(1), Phi::new(2)];
            io::println(f"{total_dose(&d)}:{count_phi(&p)}");

            let bu: [u8; 3] = [1, 2, 250];
            let bi8: [i8; 2] = [-12, 5];
            let bi16: [i16; 2] = [-300, 300];
            let bc: [char; 3] = ['A', '한', '\\u{1F3E5}'];
            let bus: [usize; 2] = [10, 20];
            let su = &bu[1..];
            let si8 = &bi8[..];
            let si16 = &bi16[..];
            let sc = &bc[1..];
            let sus = &bus[..];
            io::println(f"{su[0]}:{su[1]}:{si8[0]}:{si16[1]}:{sc[0]}:{sc[1]}:{sus[1]}");

            var strs: [String; 2] = [String::from(f"one-{1}"), String::from(f"two-{2}")];
            let ms = &mut strs[..];
            ms[1] = String::from(f"beta-{9}");
            var out = String::from("");
            for s in &strs[..] {
                io::println(s);
            }
            io::println(out);
        }
        """
        expected = (
            "3:20:40\n"
            "20:2:10:3\n"
            "4 mg:2\n"
            "2:250:-12:300:한:🏥:20\n"
            "one-1\n"
            "beta-9\n"
            "\n"
        )
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(Path(td), "types.sal", code, expected)

    def test_slice_runtime_panics_three_engines(self):
        cases = [
            ("idx_hi", "fn main() { let a: [i32; 2] = [1, 2]; let s = &a[..]; io::println(s[2]); }", "slice index out of bounds"),
            ("idx_neg", "fn main() { let a: [i32; 2] = [1, 2]; let s = &a[..]; io::println(s[-1]); }", "slice index out of bounds"),
            ("set_oob", "fn main() { var a: [i32; 2] = [1, 2]; let s = &mut a[0..0]; s[0] = 9; }", "slice index out of bounds"),
            ("range_neg_lo", "fn main() { let a: [i32; 3] = [1, 2, 3]; let s = &a[-1..2]; io::println(s.len()); }", "slice range out of bounds"),
            ("range_oob_hi", "fn main() { let a: [i32; 3] = [1, 2, 3]; let s = &a[0..5]; io::println(s.len()); }", "slice range out of bounds"),
            ("range_inverted", "fn main() { let a: [i32; 4] = [1, 2, 3, 4]; let s = &a[3..2]; io::println(s.len()); }", "slice range out of bounds"),
            ("range_inc_len", "fn main() { let a: [i32; 3] = [1, 2, 3]; let s = &a[0..=3]; io::println(s.len()); }", "slice range out of bounds"),
            ("range_empty_inc", "fn main() { let a: [i32; 0] = []; let s = &a[0..=0]; io::println(s.len()); }", "slice range out of bounds"),
            ("range_imax_inc", "fn main() { let a: [i32; 2] = [1, 2]; let s = &a[0..=2147483647]; io::println(s.len()); }", "slice range out of bounds"),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for label, body, needle in cases:
                src = self.write_case(tmp, f"{label}.sal", f"module m;\n{body}\n")
                for engine in ENGINES:
                    with self.subTest(case=label, engine=engine):
                        res = self.run_salus("run", "--engine", engine, str(src))
                        self.assertNotEqual(res.returncode, 0, f"{label}/{engine} succeeded unexpectedly")
                        self.assertIn(needle, res.stdout + res.stderr, f"{label}/{engine}: {res.stderr}")

    def test_slice_class_c_native_no_alloc(self):
        code = """
        #![safety_class(C)]
        module class_c_slices;

        struct Frame {
            vals: [i32; 4];
        }

        fn sum_tail(f: &Frame) -> i32 {
            let tail = &f.vals[1..];
            var total: i32 = 0;
            #[bounded(8)]
            for x in tail {
                total += x;
            }
            total
        }

        fn inc_all(m: &mut [i32]) {
            #[bounded(8)]
            for i in 0..m.len() {
                m[i] += 1;
            }
        }

        fn main() {
            var f = Frame { vals: [10, 20, 30, 40] };
            inc_all(&mut f.vals[1..3]);
            io::println(sum_tail(&f));
        }
        """
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "class_c.sal", code)
            out_bin = tmp / "class_c_app"
            bld = self.run_salus("build", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            nat = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, "92\n")
            for eng in ("ast", "mir"):
                res = self.run_salus("run", "--engine", eng, str(src))
                self.assertEqual((res.returncode, res.stdout), (0, "92\n"), res.stderr)

    def test_slice_asan_ubsan_native(self):
        code = """
        module slice_asan;

        struct Wrap {
            arr: [i32; 4];
        }

        struct Token {
            label: str;
            ~Token() { trace::audit(self.label); }
        }

        fn get_tail(w: &Wrap) -> &[i32] {
            &w.arr[1..]
        }

        fn sum_tail(w: &Wrap) -> i32 {
            let s = get_tail(w);
            s[0] + s[1] + s[2]
        }

        fn unwind_work() {
            var tvec = Vec::<Token>::new();
            tvec.push(Token { label: "u1" });
            tvec.push(Token { label: "u2" });
            let m = &mut tvec[..];
            m[0] = Token { label: "u0" };
            for tok in &tvec[..] {
                io::println(tok.label);
            }
            assert(false);
        }

        fn normal_work() {
            let w = Wrap { arr: [1, 10, 20, 30] };
            io::println(sum_tail(&w));

            var sarr: [String; 2] = [String::from(f"k-{1}"), String::from(f"k-{2}")];
            let ms = &mut sarr[..];
            ms[1] = String::from(f"v-{99}");
            for s in &sarr[..] {
                io::println(s);
            }

            var big: [i32; 200] = [3; 200];
            let big_copy = big;
            let mb = &mut big[50..55];
            mb[1] = 88;
            io::println(f"{big_copy[51]}:{big[51]}");

            var nums = Vec::<i32>::new();
            nums.push(1); nums.push(2); nums.push(3); nums.push(4);
            nums.retain(|x| x % 2 == 0);
            let rs = &nums[..];
            io::println(f"{rs.len()}:{rs[0]}:{rs[1]}");
        }

        fn main() {
            normal_work();
            unwind_work();
        }
        """
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "asan_slice.sal", code)
            mir = self.run_salus("run", "--engine", "mir", str(src))
            out_bin = tmp / "asan_slice_app"
            bld = self.run_salus("build", "--sanitize-native", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            nat = subprocess.run([str(out_bin)], capture_output=True, text=True, env=sanitizer_env(), timeout=60)
            self.assert_no_sanitizer_errors(nat)
            self.assertEqual(mir.returncode, 1)
            self.assertEqual(nat.returncode, 1)
            self.assertEqual(nat.stdout, "60\nk-1\nv-99\n3:88\n2:2:4\nu0\nu2\n")
            self.assertEqual(mir.stdout, nat.stdout)
            mir_audits = [ln for ln in mir.stderr.splitlines() if ln.startswith("audit:")]
            nat_audits = [ln for ln in nat.stderr.splitlines() if ln.startswith("audit:")]
            self.assertEqual(mir_audits, ["audit:u1", "audit:u2", "audit:u0"])
            self.assertEqual(nat_audits, mir_audits)

    def test_slice_fmt_and_lsp_completions(self):
        formatted = (
            "module fmt_lsp;\n\n"
            "fn touch(a: &mut [i32], s: &[i32]) -> &[i32] {\n"
            "    let _head = &s[1..3];\n"
            "    let _open = &a[..];\n"
            "    &s[1..]\n"
            "}\n\n"
            "fn main() {\n"
            "    var a: [i32; 3] = [1, 2, 3];\n"
            "    let s: &[i32] = &a;\n"
            "    io::println(touch(&mut a, s).len());\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td).resolve()
            fmt_path = self.write_case(tmp, "fmt_slice.sal", formatted)
            fmt_res = self.run_salus("fmt", "--check", str(fmt_path))
            self.assertEqual(fmt_res.returncode, 0, fmt_res.stdout + fmt_res.stderr)

            lsp_path = tmp / "lsp_slice.sal"
            lsp_src = "module lsp_slice;\n\nfn check(s: &[i32]) {\n    s.\n}\n"
            lsp_path.write_text(lsp_src, encoding="utf-8")
            uri = lsp_path.as_uri()
            reqs = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": tmp.as_uri(), "capabilities": {}}},
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": lsp_src}},
                },
                {
                    "jsonrpc": "2.0",
                    "id": 2,
                    "method": "textDocument/completion",
                    "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 6}},
                },
                {"jsonrpc": "2.0", "id": 3, "method": "shutdown", "params": None},
                {"jsonrpc": "2.0", "method": "exit", "params": None},
            ]
            lsp_res = self.run_salus("lsp", input_bytes=b"".join(_lsp_frame(m) for m in reqs))
            self.assertEqual(lsp_res.returncode, 0, lsp_res.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m["result"] for m in _read_lsp_messages(lsp_res.stdout) if "id" in m}
            items = by_id[2]["items"] if isinstance(by_id[2], dict) else by_id[2]
            labels = {item["label"] for item in items}
            for method_name in ("len", "is_empty", "get", "first", "last"):
                self.assertIn(method_name, labels, f"missing slice completion {method_name!r} in {sorted(labels)}")

    def test_slice_compile_time_rejections(self):
        cases = [
            ("overlap_shared_mut", "fn f() { var a: [i32; 3] = [1, 2, 3]; let s = &a[..]; let _m = &mut a[..]; io::println(s.len()); }", "[E_BORROW]"),
            ("mut_slice_on_let", "fn f() { let a: [i32; 2] = [1, 2]; let _m = &mut a[..]; }", "[E_BORROW]"),
            ("write_shared_slice", "fn f(s: &[i32]) { s[0] = 9; }", "[E_BORROW]"),
            ("ret_slice_no_param", "fn f() -> &[i32] { let a: [i32; 2] = [1, 2]; &a[..] }", "[E_BORROW]"),
            ("ret_local_slice_with_param", "fn f(_p: &[i32]) -> &[i32] { let a: [i32; 2] = [1, 2]; &a[..] }", "[E_BORROW]"),
            ("ret_mut_slice", "fn f(x: &mut [i32]) -> &mut [i32] { x }", "[E_BORROW]"),
            ("async_mut_slice", "async fn f(s: &mut [i32]) {}", "[E_BORROW]"),
            ("slice_phi_element", "fn f(p: Phi<i32>) { let _ = &p[..]; }", "[E_PHI]"),
            ("struct_field_slice", "struct S { s: &[i32]; }", "[E_TYPE]"),
            ("move_non_copy_elem", "fn f(s: &[String]) { let _x = s[0]; }", "[E_MOVE]"),
            ("get_non_copy_elem", "fn f(s: &[String]) { let _x = s.get(0); }", "[E_TYPE]"),
            ("first_non_copy_elem", "fn f(s: &[String]) { let _x = s.first(); }", "[E_TYPE]"),
            ("last_non_copy_elem", "fn f(s: &[String]) { let _x = s.last(); }", "[E_TYPE]"),
            ("slice_scalar", "fn f(x: i32) { let _ = &x[..]; }", "[E_TYPE]"),
            ("spawn_slice_arg", "async fn w(s: &[i32]) {}\nasync fn f() { let a: [i32; 2] = [1, 2]; task::scope(async |sc| { sc.spawn(w(&a)); }).await; }", "[E_BORROW]"),
            ("class_c_unbounded_loop", "#![safety_class(C)]\nmodule c;\nfn scan(s: &[i32]) -> i32 { var n: i32 = 0; for x in s { n += x; } n }", "[E_PROFILE]"),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for label, body, needle in cases:
                src_text = body if "module " in body else f"module neg_{label};\n{body}\nfn main() {{}}\n"
                if "module c;" in body:
                    src_text = body + "\nfn main() {}\n"
                src = self.write_case(tmp, f"{label}.sal", src_text)
                with self.subTest(case=label):
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{label} unexpectedly passed `salus check`")
                    self.assertIn(needle, res.stdout + res.stderr, f"{label}: {res.stderr}")

    def test_slice_edge_cases_three_engines(self):
        code = """
        module slice_edge_cases;

        struct Row {
            x: i32;
        }

        struct OwnedRow {
            x: i32;
            label: String;
        }

        struct WrapArr {
            arr: [i32; 3];
        }

        struct Disjoint {
            arr: [i32; 2];
            other: i32;
        }

        fn touch_conditional_mut(m: &mut [i32], s: &[i32]) -> i32 {
            m[0] = 77;
            s[0]
        }

        fn ret_lo() -> i32 {
            var a: [i32; 2] = [10, 20];
            let s = &a[{ return 7; }..];
            s.len()
        }

        fn ret_hi() -> i32 {
            var a: [i32; 2] = [10, 20];
            let s = &a[..{ return 9; }];
            s.len()
        }

        fn ret_void() {
            var a: [i32; 2] = [10, 20];
            let s = &a[{ return; }..];
            io::println(s.len());
        }

        fn bump_unboxed(s: &mut [Row]) {
            var i: i32 = 0;
            s[{ i += 1; i - 1 }].x += 10;
            io::println(f"{i}:{s[0].x}:{s[1].x}");
        }

        fn bump_boxed(ms: &mut [OwnedRow]) {
            var j: i32 = 0;
            ms[{ j += 1; j - 1 }].x += 20;
            io::println(f"{j}:{ms[0].x}:{ms[0].label}:{ms[1].x}:{ms[1].label}");
        }

        fn bump_checked(m: &mut [i32])
            pre(m.len() > 0)
            post(m[0] > 0)
        {
            m[0] += 1;
        }

        fn main() {
            var v = Vec::<i32>::new();
            v.push(2);
            v.push(5);
            let m = &mut v[..];
            m[0] = m[1];
            m[0] += m[1];
            io::println(f"{v[0]}:{v[1]}");

            var a: [i32; 3] = [1, 2, 3];
            let b: [i32; 2] = [10, 20];
            let pick_a = touch_conditional_mut(if true { &mut a[..1] } else { &mut a[1..] }, &b[..]);
            io::println(f"{pick_a}:{a[0]}");

            ret_void();
            io::println(f"{ret_lo()}:{ret_hi()}");

            var rows: [Row; 2] = [Row { x: 1 }, Row { x: 2 }];
            bump_unboxed(&mut rows[..]);

            var orows: [OwnedRow; 2] = [
                OwnedRow { x: 1, label: String::from(f"one-{1}") },
                OwnedRow { x: 2, label: String::from(f"two-{2}") }
            ];
            bump_boxed(&mut orows[..]);

            var w = WrapArr { arr: [4, 5, 6] };
            let ws = &w.arr;
            io::println(f"{ws.len()}:{ws[0]}");
            let wm = &mut w.arr;
            wm[1] += 5;
            io::println(f"{w.arr[0]}:{w.arr[1]}:{w.arr[2]}");

            let rm = &mut a[..];
            assert(rm[0] == 77 && rm.len() == 3);
            assert({ var loc: [i32; 1] = [1]; let n = &mut loc[..]; n[0] = 2; n[0] == 2 });
            bump_checked(&mut a[..]);
            io::println(a[0]);

            var d = Disjoint { arr: [5, 6], other: 1 };
            let dr = &mut d.arr;
            let ds = &dr[..{ d.other = 9; 2 }];
            io::println(f"{ds[0]}:{ds[1]}:{d.other}");
        }
        """
        expected = (
            "10:5\n"
            "10:77\n"
            "7:9\n"
            "1:11:2\n"
            "1:21:one-1:2:two-2\n"
            "3:4\n"
            "4:10:6\n"
            "78\n"
            "5:6:9\n"
        )
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(Path(td), "edge_cases.sal", code, expected)

    def test_slice_soundness_rejections(self):
        cases = [
            # Bug A: mutating or reading underlying Vec while assigning through mutable slice target
            ("assign_rhs_vec_clear", "fn f() { var v = Vec::<i32>::new(); v.push(2); v.push(4); let m = &mut v[..]; m[0] = { v.clear(); 12 }; }", "[E_"),
            ("assign_idx_vec_clear", "fn f() { var v = Vec::<i32>::new(); v.push(2); v.push(4); let m = &mut v[..]; m[{v.clear(); 0}] = 12; }", "[E_"),
            ("assign_rhs_vec_push", "fn f() { var v = Vec::<i32>::new(); v.push(2); v.push(4); let m = &mut v[..]; m[0] = { v.push(3); 12 }; }", "[E_"),
            ("assign_rhs_vec_write", "fn f() { var v = Vec::<i32>::new(); v.push(2); v.push(4); let m = &mut v[..]; m[0] = { v[0] = 20; 12 }; }", "[E_"),
            ("assign_rhs_vec_read", "fn f() { var v = Vec::<i32>::new(); v.push(2); v.push(4); let m = &mut v[..]; m[0] = { let x = v[0]; x }; }", "[E_"),
            ("assign_field_over_idx_clear", "struct Row { x: i32; }\nfn f() { var v = Vec::<Row>::new(); v.push(Row { x: 1 }); let m = &mut v[..]; m[0].x = { v.clear(); 12 }; }", "[E_"),
            # Bug B: mutating underlying Vec inside slice method arguments
            ("method_arg_vec_clear_var", "fn f() { var v = Vec::<i32>::new(); v.push(2); let s = &v[..]; io::println(s.get({v.clear(); 0}) ?? 0); }", "[E_"),
            ("method_arg_vec_clear_temp", "fn f() { var v = Vec::<i32>::new(); v.push(2); io::println((&v[..]).get({v.clear(); 0}) ?? 0); }", "[E_"),
            # Bug C: overlapping borrows through if/block/alias arguments in calls
            ("call_if_mut_and_shared", "fn foo(m: &mut [i32], s: &[i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; var b: [i32; 2] = [3, 4]; foo(if true { &mut a[..] } else { &mut b[..] }, &a[..]); }", "[E_BORROW]"),
            ("call_block_mut_and_shared", "fn foo(m: &mut [i32], s: &[i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; foo({ &mut a[..] }, &a[..]); }", "[E_BORROW]"),
            ("call_block_alias_and_reborrow", "fn foo(m: &mut [i32], s: &[i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; let m = &mut a[..]; foo({m}, &m[..]); }", "[E_BORROW]"),
            ("call_block_alias_and_base", "fn foo(m: &mut [i32], s: &[i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; let m = &mut a[..]; foo({m}, &a[..]); }", "[E_BORROW]"),
            ("call_base_and_block_alias", "fn foo(s: &[i32], m: &mut [i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; let m = &mut a[..]; foo(&a[..], {m}); }", "[E_BORROW]"),
            ("call_if_shared_and_mut", "fn foo(s: &[i32], m: &mut [i32]) {}\nfn f() { var a: [i32; 2] = [1, 2]; var b: [i32; 2] = [3, 4]; foo(if true { &a[..] } else { &b[..] }, &mut a[..]); }", "[E_BORROW]"),
            # Bug D: slices in Result<T> and Phi<T>
            ("struct_result_slice", "struct W { xs: Result<&[i32]>; }", "[E_TYPE]"),
            ("fn_result_slice_explicit", "fn f() -> Result<&[i32]> { let a: [i32; 1] = [8]; Ok(&a[..]) }", "[E_TYPE]"),
            ("fn_result_slice_inferred", "fn f() -> Result<_> { let a: [i32; 1] = [8]; Ok(&a[..]) }", "[E_TYPE]"),
            ("phi_new_slice_inferred", "fn f() { let a: [i32; 2] = [1, 2]; let _p = Phi::new(&a[..]); }", "[E_TYPE]"),
            ("phi_new_slice_explicit", "fn f() { let a: [i32; 2] = [1, 2]; let s = &a[..]; let _p = Phi::<&[i32]>::new(s); }", "[E_TYPE]"),
            # Bug F1: mutating sliced array inside its own range bounds
            ("slice_range_hi_mutates_owner", "fn f() { var a: [i32; 2] = [10, 20]; let s = &a[..{a[0] = 22; 2}]; io::println(s[0]); }", "[E_"),
            ("mut_slice_range_lo_mutates_owner", "fn f() { var a: [i32; 2] = [10, 20]; let m = &mut a[{a[0] = 22; 0}..]; m[1] = 33; }", "[E_"),
            # Bug G1: direct printing/formatting of slice values
            ("print_slice_direct", "fn f() { let a: [i32; 2] = [1, 2]; let s = &a[..]; io::println(s); }", "[E_TYPE]"),
            ("format_slice_direct", "fn f() { let a: [i32; 2] = [1, 2]; let s = &a[..]; io::println(f\"{s}\"); }", "[E_TYPE]"),
            # Bug G2: strict element invariance (String vs str, f64[1] vs f64)
            ("slice_string_to_str_let", "fn f() { let a: [String; 1] = [String::from(\"hi\")]; let _s: &[str] = &a; }", "[E_TYPE]"),
            ("slice_string_to_str_call", "fn g(s: &[str]) {}\nfn f() { let a: [String; 1] = [String::from(\"hi\")]; g(&a); }", "[E_TYPE]"),
            ("slice_str_to_string_let", "fn f() { let a: [str; 1] = [\"hi\"]; let _s: &[String] = &a; }", "[E_TYPE]"),
            ("slice_dimless_to_bare_let", "fn f() { let a: [f64[1]; 1] = [1.0[1]]; let _s: &[f64] = &a; }", "[E_UNIT]"),
            ("slice_bare_to_dimless_call", "fn g(s: &[f64[1]]) {}\nfn f() { let a: [f64; 1] = [1.0]; g(&a); }", "[E_UNIT]"),
            # Bug I: closures returning slices and non-storable inferred generic T
            ("closure_ret_local_slice", "fn f() { let a: [i32; 2] = [1, 2]; let bad = |s: &[i32]| { let b: [i32; 1] = [11]; &b[..] }; let _o = bad(&a); }", "[E_BORROW]"),
            ("closure_ret_mut_slice", "fn f() { var a: [i32; 2] = [1, 2]; let c = |s: &mut [i32]| { s }; let _o = c(&mut a); }", "[E_BORROW]"),
            ("generic_id_shared_slice", "fn id<T>(v: T) -> T { v }\nfn f() { let a: [i32; 2] = [1, 2]; let s = &a[..]; let _p = id(s); }", "[E_TYPE]"),
            ("generic_id_mut_slice", "fn id<T>(v: T) -> T { v }\nfn f() { var a: [i32; 2] = [1, 2]; let m = &mut a[..]; let _p = id(m); }", "[E_TYPE]"),
            # Bug J: passing mutable borrow alias into call inside assert/contract
            ("assert_mut_slice_alias", "fn touch(s: &mut [i32]) -> bool { s[0] = 4; true }\nfn f() { var a: [i32; 2] = [10, 20]; let m = &mut a[..]; assert(touch(m)); }", "[E_TYPE]"),
            # Bug K: inner rebind inside assert/contract must not restore mutability
            ("assert_inner_rebind_call", "fn touch(s: &mut [i32]) -> bool { s[0] = 4; true }\nfn f() { var a: [i32; 2] = [10, 20]; let m = &mut a[..]; assert({ let n = m; touch(n) }); }", "[E_BORROW]"),
            ("assert_inner_rebind_write", "fn f() { var a: [i32; 2] = [10, 20]; let m = &mut a[..]; assert({ let n = m; n[0] = 19; true }); }", "[E_BORROW]"),
            ("assert_inner_rebind_reslice", "fn touch(s: &mut [i32]) -> bool { s[0] = 4; true }\nfn f() { var a: [i32; 2] = [10, 20]; let m = &mut a[..]; assert({ let n = m; let o = &mut n[..]; touch(o) }); }", "[E_BORROW]"),
            ("assert_inner_rebind_struct_ref", "struct C { x: i32; }\nfn f() { var c = C { x: 1 }; let r = &mut c; assert({ let n = r; n.x = 99; true }); }", "[E_BORROW]"),
            # Bug L: holding underlying borrows along the full projection chain in index()/slice ranges
            ("range_nested_field_in_slice_clear", "struct R { arr: [i32; 2]; }\nfn f() { var v = Vec::<R>::new(); v.push(R { arr: [1, 2] }); let m = &mut v[..]; let s = &m[0].arr[{v.clear(); 0}..]; io::println(s[0]); }", "[E_"),
            ("index_nested_field_in_slice_clear", "struct R { arr: [i32; 2]; }\nfn f() { var v = Vec::<R>::new(); v.push(R { arr: [1, 2] }); let m = &mut v[..]; io::println(m[0].arr[{v.clear(); 0}]); }", "[E_"),
            ("range_nested_field_in_slice_reassign", "struct R { arr: [i32; 2]; }\nfn f() { var v = Vec::<R>::new(); v.push(R { arr: [1, 2] }); let m = &mut v[..]; let s = &mut m[0].arr[{v = Vec::<R>::new(); 0}..]; s[0] = 9; }", "[E_"),
            # Bug M: field assignment protects target place & underlying borrows during RHS
            ("field_assign_replaces_owner", "struct W { x: i32; t: String; }\nfn f() { var w = W { x: 1, t: String::from(\"old\") }; w.x = { w = W { x: 2, t: String::from(\"new\") }; 9 }; }", "[E_"),
            ("field_compound_assign_replaces_owner", "struct W { x: i32; t: String; }\nfn f() { var w = W { x: 1, t: String::from(\"old\") }; w.x += { w = W { x: 2, t: String::from(\"new\") }; 9 }; }", "[E_"),
            ("field_assign_moves_owner", "struct W { x: i32; t: String; }\nfn f() { var w = W { x: 1, t: String::from(\"old\") }; w.x = { let old = w; 9 }; }", "[E_"),
            # Bug N: projected field places hold underlying local borrows from reference chains
            ("ref_field_vec_range_replaces_owner", "struct W { v: Vec<i32>; }\nfn f() { var w = W { v: Vec::<i32>::new() }; w.v.push(3); let r = &mut w; let s = &r.v[{ w = W { v: Vec::<i32>::new() }; 0 }..]; io::println(s[0]); }", "[E_"),
            ("ref_field_arr_range_replaces_owner", "struct W { arr: [i32; 2]; }\nfn f() { var w = W { arr: [1, 2] }; let r = &mut w; let s = &r.arr[{ w = W { arr: [3, 4] }; 0 }..]; io::println(s[0]); }", "[E_"),
            ("ref_field_vec_index_replaces_owner", "struct W { v: Vec<i32>; }\nfn f() { var w = W { v: Vec::<i32>::new() }; w.v.push(3); let r = &mut w; io::println(r.v[{ w = W { v: Vec::<i32>::new() }; 0 }]); }", "[E_"),
            ("ref_field_vec_assign_replaces_owner", "struct W { v: Vec<i32>; }\nfn f() { var w = W { v: Vec::<i32>::new() }; w.v.push(3); let r = &mut w; r.v[0] = { w = W { v: Vec::<i32>::new() }; 9 }; }", "[E_"),
            ("ref_field_vec_push_replaces_owner", "struct W { v: Vec<i32>; }\nfn f() { var w = W { v: Vec::<i32>::new() }; w.v.push(3); let r = &mut w; r.v.push({ w = W { v: Vec::<i32>::new() }; 9 }); }", "[E_"),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for label, body, needle in cases:
                src_text = f"module neg_{label};\n{body}\nfn main() {{}}\n"
                src = self.write_case(tmp, f"{label}.sal", src_text)
                with self.subTest(case=label):
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{label} unexpectedly passed `salus check`")
                    self.assertIn(needle, res.stdout + res.stderr, f"{label}: {res.stderr}")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
