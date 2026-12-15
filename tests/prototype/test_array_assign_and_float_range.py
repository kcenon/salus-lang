"""3-engine, Native REPL, and ASan/UBSan tests for [T; N] indexed assignment and f32 range T::from_str."""
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from decimal import Decimal, localcontext
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


def decimal_cases():
    """Generate (decimal text, expected f32 bits or error) without parsing the input as a host float."""
    def exact(bits):
        # The next spacing step after FLT_MAX is the overflow endpoint.
        if bits == 0x7f800000:
            return Decimal(2**128)
        return Decimal.from_float(struct.unpack(">f", struct.pack(">I", bits))[0])

    rng = random.Random(43431)
    lower = [0, 1, 2, 0x007ffffe, 0x007fffff, 0x00800000, 0x3f7fffff, 0x3f800000, 0x7f7ffffe, 0x7f7fffff]
    lower.extend(rng.randrange(0x7f800000) for _ in range(2000))
    with localcontext() as ctx:
        ctx.prec = 250
        for lo in lower:
            a, b = exact(lo), exact(lo + 1)
            mid = (a + b) / 2
            epsilon = (b - a) / Decimal(10**120)
            # Just below, at (ties to even), and just above each rounding boundary.
            for value, bits in ((a, lo), (mid - epsilon, lo), (mid, lo + lo % 2), (mid + epsilon, lo + 1)):
                for sign in ("", "-"):
                    if bits == 0x7f800000 or (bits == 0 and value != 0):
                        expected = "invalid"
                    elif (sign and bits != 0) or bits >= 0x3f800000:
                        expected = "range"
                    else:
                        expected = bits
                    yield sign + str(value), expected
    for text in ("+0", "-", "e", "0.", "1e-", " .0", "nan", "inf", "0x2", "1\x00", "1,0", "1_123", ""):
        yield text, "invalid"


class ArrayAssignAndFloatRangeTests(unittest.TestCase):
    def run_salus(self, *args, input_text=None):
        return subprocess.run(
            [str(SALUS), *args],
            input=input_text,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def write_case(self, tmp: Path, name: str, code: str) -> Path:
        path = tmp / name
        path.write_text(code, encoding="utf-8")
        return path

    def assert_three_engines(self, path: Path, expected_out: str, expected_err: str = "", rc: int = 0):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, rc, f"{engine}: rc={res.returncode}\n{res.stderr}")
                self.assertEqual(res.stdout, expected_out, f"{engine} stdout mismatch")
                self.assertEqual(res.stderr, expected_err, f"{engine} stderr mismatch")

    def has_sanitized_runtime(self) -> bool:
        return (SALUS.parent / "libsalus_rt_sanitized.a").is_file()

    def assert_native_asan(self, tmp: Path, path: Path, expected_out: str, expected_err: str = "", rc: int = 0):
        if not self.has_sanitized_runtime():
            with self.subTest(runtime="ASan/UBSan"):
                self.skipTest("run make sanitized-runtime in the selected compiler build")
            return
        exe = tmp / f"{path.stem}_asan"
        bld = self.run_salus("build", "--sanitize-native", "-o", str(exe), str(path))
        self.assertEqual(bld.returncode, 0, f"sanitize build failed:\n{bld.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, rc, f"asan rc={run.returncode}\n{run.stderr}")
        self.assertEqual(run.stdout, expected_out)
        self.assertEqual(run.stderr, expected_err)
        self.assertNotIn("AddressSanitizer", run.stderr)
        self.assertNotIn("UndefinedBehaviorSanitizer", run.stderr)

    def test_copy_repeat_compound_nested_and_struct_array_assign(self):
        code = """module demo.array_assign_copy;

struct Holder {
    arr: [i32; 3];
    mat: [[i32; 2]; 2];
}

fn mutate_holder(h: &mut Holder, idx: i32, delta: i32) {
    h.arr[idx] += delta;
    h.mat[1][0] = 77;
}

fn pick_row(i: i32) -> i32 {
    io::println(f"row:{i}");
    i
}

fn main() {
    var a: [i32; 4] = [0; 4];
    let b = a;
    a[0] = 10;
    a[1] += 20;
    a[2] = 50;
    a[2] -= 15;
    a[3] = 3;
    a[3] *= 4;
    a[3] /= 2;
    a[3] %= 4;
    io::println(f"a={a[0]},{a[1]},{a[2]},{a[3]}");
    io::println(f"b={b[0]},{b[1]},{b[2]},{b[3]}");

    var bits: [u32; 2] = [6 as u32, 3 as u32];
    bits[0] |= 1 as u32;
    bits[1] ^= 2 as u32;
    bits[0] &= 5 as u32;
    io::println(f"bits={bits[0]},{bits[1]}");

    var mat: [[i32; 3]; 2] = [[0; 3]; 2];
    let mat_alias = mat;
    mat[pick_row(1)][2] = 99;
    io::println(f"mat={mat[0][2]},{mat[1][0]},{mat[1][2]}");
    io::println(f"alias={mat_alias[1][2]}");

    var h = Holder { arr: [1, 2, 3], mat: [[0; 2]; 2] };
    mutate_holder(&mut h, 1, 40);
    let mr = &mut h;
    mr.arr[2] = 88;
    io::println(f"h={h.arr[0]},{h.arr[1]},{h.arr[2]},{h.mat[0][0]},{h.mat[1][0]}");
}
"""
        expected = (
            "a=10,20,35,2\n"
            "b=0,0,0,0\n"
            "bits=5,1\n"
            "row:1\n"
            "mat=0,0,99\n"
            "alias=0\n"
            "h=1,42,88,0,77\n"
        )
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "copy_array.sal", code)
            self.assert_three_engines(src, expected)
            self.assert_native_asan(Path(td), src, expected)

    def test_indexed_write_rejects_overlapping_mutable_borrows(self):
        defs = """module demo.overlap;
struct Row { a: [i32; 2]; }
struct Pair { left: Row; right: Row; }
fn change(r: &mut Row) -> i32 { r.a[1] = 77; 0 }
"""
        cases = {
            "rhs": "p.left.a[0] = change(&mut p.left);",
            "index": "p.left.a[change(&mut p.left)] += 1;",
            "local": "p.left.a[0] = { let x = &mut p.left; x.a[1] = 77; 0 };",
            "forwarded": "let r = &mut p.left; r.a[0] = change(r);",
            "reborrow": "let q = &mut p; let r = &mut q.left; q.left.a[0] = change(r);",
            "shared": "let q = &mut p; let r = &q.left; q.left.a[0] = r.a[1];",
        }
        with tempfile.TemporaryDirectory() as td:
            for name, body in cases.items():
                with self.subTest(name=name):
                    code = defs + "fn bad(p: &mut Pair) { " + body + " }\nfn main() {}\n"
                    src = self.write_case(Path(td), name + ".sal", code)
                    chk = self.run_salus("check", str(src))
                    self.assertEqual(chk.returncode, 1, chk.stderr)
                    self.assertIn("[E_BORROW]", chk.stderr)

    def test_disjoint_writes_and_copy_snapshots(self):
        code = """module demo.snapshots;
struct Row { a: [i32; 2]; }
struct Pair { left: Row; right: Row; }
fn change(r: &mut Row) -> i32 { r.a[1] = 77; r.a[1] }
fn read(r: &Row) -> i32 { r.a[1] }
fn update(r: &mut Row) { r.a[0] += read(r); }
fn main() {
    var p = Pair { left: Row { a: [1, 2] }, right: Row { a: [3, 4] } };
    let q = &mut p;
    let r = &mut q.right;
    q.left.a[0] = change(r);
    let first = &q.left;
    let second = &q.left;
    io::println(first.a[0] + second.a[1]);
    update(&mut p.left);
    io::println(f"{p.left.a[0]},{p.right.a[1]}");
    var a: [i32; 3] = [0; 3];
    a[0] = 1;
    a[1] = 2;
    a[2] = 3;
    for n in a {
        a[1] += 10;
        io::println(n);
    }
    let old = a;
    a[1] = 99;
    io::println(f"{a[1]},{old[1]}");
    var words = ["a"; 3];
    words[0] = "b";
    words[1] = words[0];
    words[2] = "c";
    let before = words;
    words[0] = "d";
    io::println(f"{before[0]}{words[0]}{words[1]}{words[2]}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "snapshots.sal", code)
            expected = "79\n79,77\n1\n2\n3\n99,32\nbdbc\n"
            self.assert_three_engines(src, expected)
            self.assert_native_asan(Path(td), src, expected)

    def test_text_string_vec_array_interplay_and_asan(self):
        code = """module demo.array_text_vec;

struct Row {
    vals: [i32; 3];
}

fn main() {
    var labels: [str; 3] = ["init"; 3];
    let old_labels = labels;
    labels[1] = f"tag-{12}";
    io::println(f"s={old_labels[1]}->{labels[0]},{labels[1]},{labels[2]}");

    var owned_strs: [String; 2] = [String::from("alpha"), String::from("beta")];
    owned_strs[0] = String::from("omega");
    io::println(f"os={owned_strs[0]},{owned_strs[1]}");

    var vec_of_row = Vec::<Row>::new();
    vec_of_row.push(Row { vals: [1, 2, 3] });
    vec_of_row.push(Row { vals: [4; 3] });
    vec_of_row[1].vals[2] = 99;
    io::println(f"va={vec_of_row[0].vals[2]},{vec_of_row[1].vals[0]},{vec_of_row[1].vals[2]}");

    var v0 = Vec::<i32>::new();
    v0.push(10);
    v0.push(20);
    var v1 = Vec::<i32>::new();
    v1.push(30);
    var arr_of_vec: [Vec<i32>; 2] = [v0, v1];
    arr_of_vec[0][1] = 77;
    io::println(f"av={arr_of_vec[0][0]},{arr_of_vec[0][1]},{arr_of_vec[1][0]}");
}
"""
        expected = (
            "s=init->init,tag-12,init\n"
            "os=omega,beta\n"
            "va=3,4,99\n"
            "av=10,77,30\n"
        )
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "text_vec.sal", code)
            self.assert_three_engines(src, expected)
            self.assert_native_asan(Path(td), src, expected)

    def test_owned_array_destructor_order_and_unwind_asan(self):
        normal_code = """module demo.owned_array_assign;

struct Res {
    label: str;
    ~Res() { trace::audit(self.label); }
}

fn make(label: str) -> Res { Res { label: label } }

struct Box {
    items: [Res; 2];
}

fn main() {
    var arr: [Res; 2] = [make("a"), make("b")];
    io::println("step1");
    arr[0] = make("c");
    io::println("step2");
    var mat: [[Res; 2]; 2] = [[make("m00"), make("m01")], [make("m10"), make("m11")]];
    mat[1][0] = make("m10-new");
    io::println("step3");
    var b = Box { items: [make("f0"), make("f1")] };
    b.items[1] = make("f1-new");
    io::println("end");
}
"""
        expected_out = "step1\nstep2\nstep3\nend\n"
        expected_err = (
            "audit:a\n"
            "audit:m10\n"
            "audit:f1\n"
            "audit:f1-new\n"
            "audit:f0\n"
            "audit:m11\n"
            "audit:m10-new\n"
            "audit:m01\n"
            "audit:m00\n"
            "audit:b\n"
            "audit:c\n"
        )
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "owned_normal.sal", normal_code)
            self.assert_three_engines(src, expected_out, expected_err)
            self.assert_native_asan(Path(td), src, expected_out, expected_err)

        unwind_code = """module demo.owned_array_unwind;

struct Res {
    label: str;
    ~Res() { trace::audit(self.label); }
}

fn make(label: str) -> Res { Res { label: label } }

fn main() {
    var arr: [Res; 2] = [make("first"), make("second")];
    let i: i32 = 5;
    arr[i] = make("rhs");
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "owned_unwind.sal", unwind_code)
            expected_unwind_err = (
                "audit:rhs\n"
                "audit:second\n"
                "audit:first\n"
                f"{src}:13:8: [E_RUNTIME] array index out of bounds\n"
            )
            self.assert_three_engines(src, "", expected_unwind_err, rc=1)
            self.assert_native_asan(Path(td), src, "", expected_unwind_err, rc=1)

    def test_oob_and_safety_rejections(self):
        with tempfile.TemporaryDirectory() as td:
            for name, idx_expr, line, col in (
                ("oob_neg", "-1", 4, 23),
                ("oob_hi", "3", 4, 22),
            ):
                code = (
                    "module demo.oob;\n"
                    "fn main() {\n"
                    "    var a: [i32; 3] = [1, 2, 3];\n"
                    f"    let i: i32 = {idx_expr}; a[i] = 9;\n"
                    "}\n"
                )
                src = self.write_case(Path(td), f"{name}.sal", code)
                err = f"{src}:{line}:{col}: [E_RUNTIME] array index out of bounds\n"
                self.assert_three_engines(src, "", err, rc=1)

            empty_code = (
                "module demo.oob_empty;\n"
                "fn main() {\n"
                "    var empty: [i32; 0] = [];\n"
                "    let i: i32 = 0;\n"
                "    empty[i] = 1;\n"
                "}\n"
            )
            empty_src = self.write_case(Path(td), "oob_empty.sal", empty_code)
            self.assert_three_engines(
                empty_src, "", f"{empty_src}:5:10: [E_RUNTIME] array index out of bounds\n", rc=1
            )

            nested_oob_code = (
                "module demo.oob_nested;\n"
                "fn main() {\n"
                "    var m: [[i32; 2]; 2] = [[1, 2], [3, 4]];\n"
                "    let i: i32 = 2;\n"
                "    m[i][0] = { io::println(\"never\"); 9 };\n"
                "}\n"
            )
            nested_src = self.write_case(Path(td), "oob_nested.sal", nested_oob_code)
            self.assert_three_engines(
                nested_src, "", f"{nested_src}:5:6: [E_RUNTIME] array index out of bounds\n", rc=1
            )

            reject_cases = [
                ("imm_arr", "module m; fn main() { let a = [1, 2]; a[0] = 3; }\n", "E_TYPE"),
                ("imm_struct_arr", "module m; struct S { a: [i32; 2]; } fn main() { let s = S { a: [1, 2] }; s.a[0] = 3; }\n", "E_TYPE"),
                ("shared_param", "module m; struct S { a: [i32; 2]; } fn f(s: &S) { s.a[0] = 3; } fn main() {}\n", "E_BORROW"),
                ("temp_target", "module m; fn mk() -> [i32; 2] { [1, 2] } fn main() { mk()[0] = 3; }\n", "E_TYPE"),
                (
                    "move_self_rhs",
                    "module m; struct R { v: i32; } fn take(a: [R; 1]) -> R { R { v: 1 } } "
                    "fn main() { var a = [R { v: 0 }]; a[0] = take(a); }\n",
                    "E_MOVE",
                ),
                (
                    "mutate_outer_in_idx",
                    "module m; fn main() { var m = [[1, 2], [3, 4]]; m[{ m = [[5, 6], [7, 8]]; 0 }][1] = 9; }\n",
                    "E_MOVE",
                ),
            ]
            for name, code, code_id in reject_cases:
                with self.subTest(reject=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    chk = self.run_salus("check", str(src))
                    self.assertEqual(chk.returncode, 1, f"{name} unexpectedly passed")
                    self.assertIn(code_id, chk.stderr, f"{name}: {chk.stderr}")

    def test_decimal_rounding_against_exact_midpoints(self):
        program = """module demo.midpoints;
type Fraction = f32 in 0.0..1.0;
fn main() {
    loop {
        let line = io::read_line();
        if line == "" { break; }
        let s = text::slice(line, 0, text::byte_len(line) - 1);
        match Fraction::from_str(s) {
            Ok(x) => io::println(f"ok {x}"),
            Err(ParseError::InvalidScalar) => io::println("invalid"),
            Err(ParseError::OutOfRange) => io::println("range"),
        }
    }
}
"""
        cases = list(decimal_cases())
        data = "".join(text + "\n" for text, _ in cases)
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "midpoints.sal", program)
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    run = self.run_salus("run", "--engine", engine, str(src), input_text=data)
                    self.assertEqual((run.returncode, run.stderr), (0, ""))
                    lines = run.stdout.splitlines()
                    self.assertEqual(len(lines), len(cases))
                    for (text, expected), line in zip(cases, lines):
                        if line.startswith("ok "):
                            # Only decode the short round-trip output. Salus prints both signed zeros as 0.
                            actual = struct.unpack(">I", struct.pack(">f", float(line[3:])))[0]
                        else:
                            actual = line
                        self.assertEqual(actual, expected, repr(text))

    def test_float_range_from_str_three_engines_and_asan(self):
        code = """module demo.float_range_from_str;

type Temp = f32 in 30.0..=45.0;
type UnitFrac = f32 in 0.0..1.0;

fn check_temp(s: str) -> str {
    match Temp::from_str(s) {
        Ok(t) => f"ok:{t}",
        Err(ParseError::InvalidScalar) => "invalid",
        Err(ParseError::OutOfRange) => "oob",
    }
}

fn check_frac(s: str) -> str {
    match UnitFrac::from_str(s) {
        Ok(v) => f"ok:{v}",
        Err(ParseError::InvalidScalar) => "invalid",
        Err(ParseError::OutOfRange) => "oob",
    }
}

fn main() {
    io::println(check_temp("30.0"));
    io::println(check_temp("36.5"));
    io::println(check_temp("45"));
    io::println(check_temp("3.65e1"));
    io::println(check_temp("29.99"));
    io::println(check_temp("45.01"));
    io::println(check_temp(""));
    io::println(check_temp(" 36.5"));
    io::println(check_temp("36.5 "));
    io::println(check_temp("+36.5"));
    io::println(check_temp("NaN"));
    io::println(check_temp("nan"));
    io::println(check_temp("Inf"));
    io::println(check_temp("-inf"));
    io::println(check_temp("Infinity"));
    io::println(check_temp("1e50"));
    io::println(check_temp("3.5e38"));
    io::println(check_temp("36."));
    io::println(check_temp(".5"));
    io::println(check_temp("-"));
    io::println(check_temp("1e"));
    io::println(check_temp("0x1p0"));
    io::println(check_temp("abc"));

    io::println(check_frac("0.0"));
    io::println(check_frac("-0.0"));
    io::println(check_frac("1e-2"));
    io::println(check_frac("0.999"));
    io::println(check_frac("1.0"));
    io::println(check_frac("-0.01"));
    io::println(check_frac("-1e-50"));
    io::println(check_frac("1e-500"));
    io::println(check_frac("0.000e-500"));
    io::println(check_frac("-0e+500"));
    io::println(check_frac("7e-46"));
    io::println(check_frac("8e-46"));
    io::println(check_frac("-8e-46"));
}
"""
        expected = (
            "ok:30\n"
            "ok:36.5\n"
            "ok:45\n"
            "ok:36.5\n"
            "oob\n"
            "oob\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "invalid\n"
            "ok:0\n"
            "ok:0\n"
            "ok:0.01\n"
            "ok:0.999\n"
            "oob\n"
            "oob\n"
            "invalid\ninvalid\nok:0\nok:0\ninvalid\nok:1e-45\noob\n"
        )
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "float_range.sal", code)
            self.assert_three_engines(src, expected)
            self.assert_native_asan(Path(td), src, expected)

            const_bad = self.write_case(
                Path(td),
                "const_float_range.sal",
                'module m;\ntype Temp = f32 in 30.0..=45.0;\nconst T: Temp = Temp::from_str("36.5");\nfn main() {}\n',
            )
            chk = self.run_salus("check", str(const_bad))
            self.assertEqual(chk.returncode, 1)
            self.assertIn("E_TYPE", chk.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_native_repl_array_assign_and_float_range_from_str(self):
        module_code = """module repl_phase2;

struct Box {
    arr: [i32; 3];
}

type Temp = f32 in 30.0..=45.0;

export fn sum3(a: [i32; 3]) -> i32 {
    a[0] + a[1] + a[2]
}

export fn box_test() -> i32 {
    var b = Box { arr: [1, 2, 3] };
    b.arr[1] += 20;
    b.arr[0] + b.arr[1] + b.arr[2]
}

export fn parse_temp_ok(s: str) -> bool {
    match Temp::from_str(s) {
        Ok(_) => true,
        Err(_) => false,
    }
}

export fn parse_temp_code(s: str) -> i32 {
    match Temp::from_str(s) {
        Ok(v) => if f"{v}" == "36.5" { 365 } else { 1 },
        Err(ParseError::OutOfRange) => -2,
        Err(ParseError::InvalidScalar) => -1,
    }
}
"""
        commands = (
            "var arr: [i32; 3] = [5; 3];\n"
            "let keep = arr;\n"
            "arr[1] = 10;\n"
            "arr[2] += 7;\n"
            "sum3(arr)\n"
            "sum3(keep)\n"
            "var mat: [[i32; 2]; 2] = [[1; 2]; 2];\n"
            "mat[0][1] = 9;\n"
            "mat[0][1] + mat[1][1]\n"
            "box_test()\n"
            'parse_temp_ok("36.5")\n'
            'parse_temp_ok("99.0")\n'
            'parse_temp_code("36.5")\n'
            'parse_temp_code("99.0")\n'
            'parse_temp_code("NaN")\n'
            'Temp::from_str("36.5").is_ok()\n'
        )
        expected = (
            "arr : [i32; 3]\n"
            "keep : [i32; 3]\n"
            "27\n"
            "15\n"
            "mat : [[i32; 2]; 2]\n"
            "10\n"
            "26\n"
            "true\n"
            "false\n"
            "365\n"
            "-2\n"
            "-1\n"
            "true\n"
        )
        repl_modes = [(), ("--engine", "native")]
        # `salus repl --sanitize-native` requires a Clang ASan-instrumented host binary (`test_cli.py` convention).
        if os.environ.get("SALUS_TEST_NATIVE_REPL_SANITIZE") == "1":
            repl_modes.append(("--engine", "native", "--sanitize-native"))
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "repl_phase2.sal", module_code)
            for engine_args in repl_modes:
                with self.subTest(repl=engine_args):
                    res = self.run_salus("repl", *engine_args, str(src), input_text=commands)
                    self.assertEqual(res.returncode, 0, f"{engine_args}: {res.stderr}")
                    self.assertEqual(res.stdout, expected, f"{engine_args}: {res.stderr}")
                    self.assertEqual(res.stderr, "", f"{engine_args}: {res.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
