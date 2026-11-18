"""Run emitted host machine code and the MIR VM against independent expectations."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review/g2-coverage"))
import measure

SALUS = ROOT / "compiler/prototype/build/salus"
TRACE = ["--trace-mir", "--trace-result"]
SANITIZE_NATIVE = False


class DualEngines(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="salus engines ")
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.src = self.dir / 'source "검증".sal'
        self.bin = self.dir / "native executable"

    def run_command(self, *args, **kwargs):
        return subprocess.run(args, cwd=self.dir, capture_output=True, text=True, timeout=60, **kwargs)

    def build(self, *flags):
        built = self.run_command(SALUS, "build", *flags, "-o", self.bin, self.src)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))

    def compare(self, source, stdout, result, panic=None):
        self.src.write_text(source, encoding="utf-8")
        ast = self.run_command(SALUS, "run", "--trace-result", self.src)
        expected = (0, stdout, "result " + result + "\n") if panic is None else (1, stdout, panic + "\n")
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr), expected)
        self.build(*TRACE)
        vm = self.run_command(SALUS, "run", "--engine", "mir", *TRACE, self.src)
        native = self.run_command(self.bin)
        self.assertEqual((vm.returncode, vm.stdout, vm.stderr), (native.returncode, native.stdout, native.stderr))
        other = "".join(s for s in vm.stderr.splitlines(keepends=True) if not s.startswith("hit "))
        self.assertEqual((vm.returncode, vm.stdout, other), expected)
        return vm.stderr

    def test_registered_measurement_executes_nine_sources_and_identifies_the_remaining_cases(self):
        proc = self.run_command(sys.executable, "-IB", ROOT / "review/g2-coverage/measure.py", "--salus", SALUS)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        report = json.loads(proc.stdout)
        self.assertEqual((report["status"], report["planned"], report["measured"]), ("scalar-match", 16, 9))
        rows = {r["id"]: r for r in report["runs"]}
        self.assertEqual(set(rows), measure.CASES)
        plan_hash, _, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        self.assertEqual(report["plan_sha256"], plan_hash)
        self.assertEqual(set(report["unmeasured"]), cases.keys() - rows.keys())
        for name, r in rows.items():
            self.assertEqual(r["failures"], [])
            self.assertEqual(r["source_sha256"], hashlib.sha256(measure.source_for(cases[name]).encode()).hexdigest())
            self.assertRegex(r["native_sha256"], "^[0-9a-f]{64}$")
            self.assertEqual(r["engines"]["mir"], r["engines"]["native"])
        trace = rows["div-zero"]["engines"]["mir"]["timeline"]
        self.assertEqual(trace[:2], ["stdout:first", "stdout:second"])
        self.assertEqual(trace[-3:], ["hit mir.arithmetic 4:18", "hit panic.integer-div-zero 4:18",
                                     "div-zero.sal:4:18: [E_RUNTIME] i32 division by zero"])
        bounds = rows["out-of-bounds"]["engines"]["mir"]
        self.assertEqual(bounds["outcome"], {"panic": {"code": "bounds", "site": "read-index"}})
        self.assertEqual(bounds["timeline"][-3:], ["stdout:before", "hit panic.index 5:11",
                         "out-of-bounds.sal:5:11: [E_RUNTIME] array index out of bounds"])

    def test_array_units_conversions_and_protected_elements(self):
        self.compare((ROOT / "examples/arrays.sal").read_text(), "5 mg\n9 mg\n", "unit")
        self.compare('''module quantities;
fn ratio(a: [f64[1]; 1]) -> [f64[1]; 1] { a }
fn main() {
    let n: i32 = 250;
    let doses = [n as f64[mg], 750[mg]];
    io::println(doses[0] as f64[g]);
    io::println((doses[0] + doses[1]) as f64[g]);
    io::println(ratio([0.25[1]])[0] as f64[%]);
    let protected = [[Phi::new("PRIVATE-SENTINEL")]; 2];
    let value: Phi<str> = protected.clone()[1][0];
    let empty: [PatientId; 0] = [];
    io::println(protected.len() + empty.len());
}''', "0.25 g\n1 g\n25 %\n2\n", "unit")
        line = '    io::println([1e308[kg]][0] as f64[mg]);'
        source = 'module overflow; fn main() {\n' + line + '\n}'
        self.compare(source, "", None, f"{self.src}:2:{line.index('as ') + 1}: [E_RUNTIME] "
                     "numeric overflow: the unit conversion result is not a finite f64")

    def test_arrays_preserve_order_and_evaluate_compact_repeat_initializers_once(self):
        self.compare(r'''module order;
fn item(n: i32) -> i32 { io::println(n); n }
fn values() -> [i32; 2] { [item(4), item(8)] }
fn skip() -> i32 {
    let a: [i32; 2] = [if true { return 3; } else { return 4; }, item(99)];
}
fn main() -> i32 {
    io::println(values()[item(1)]);
    io::println(values().len());
    io::println([item(0); 0].len());
    let many = [item(7); 2147483647];
    io::println(many.len());
    io::println(many.clone()[2147483646]);
    io::println([["가\0b", "hi"]][0][0]);
    io::println([false, true][1]);
    skip()
}''', "4\n8\n1\n8\n4\n8\n2\n0\n0\n7\n2147483647\n7\n가\0b\ntrue\n", "i32:3")

    def test_array_bounds_stop_at_the_bracket_for_signed_and_empty_indices(self):
        for values, index in (("[3, 7]", "-1"), ("[3; 2]", "-2147483648"),
                              ("[3; 0]", "0"), ("[3; 2147483647]", "2147483647")):
            with self.subTest(values=values, index=index):
                source = ('module bounds; fn main() {\n'
                          f'    let values = {values}; io::println("before");\n'
                          f'    values[{index}]; io::println("after");\n}}')
                trace = self.compare(source, "before\n", None,
                                     f"{self.src}:3:11: [E_RUNTIME] array index out of bounds")
                self.assertIn("hit panic.index 3:11\n", trace)

    def test_returned_nested_arrays_outlive_their_frame_and_release_every_allocation(self):
        source = '''module lifetime;
fn row(n: i32) -> [i32; 2] post(r: r.len() == 2) {
    if n == 0 { return [11, 12]; }
    let nested = [row(n - 1); 2147483647];
    if n > 1 { nested[2147483646] } else { [nested[0], [4, 5]][0] }
}
fn main() {
    let both = [row(24), row(1)];
    let copy = both.clone();
    assert(copy[0][1] == 12);
    assert(both[1][0] == 11);
}'''
        self.compare(source, "", "unit")
        ir = self.run_command(SALUS, "emit-llvm", self.src)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        self.assertEqual(ir.stdout.count("define i32 @main()"), 1)
        module = ir.stdout.replace("define i32 @main()", "define i32 @salus_program()")
        ll = self.dir / "lifetime.ll"
        proto = ROOT / "compiler/prototype"
        runtime = [SALUS.parent / "libsalus_rt.a"]
        flags = []
        if SANITIZE_NATIVE:
            # Clang sets this attribute for C++ inputs. Raw LLVM definitions
            # need it explicitly for ASan to instrument their cell loads/stores.
            module = re.sub(r"^(define [^\n]+) \{$", r"\1 sanitize_address {", module, flags=re.MULTILINE)
            flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            runtime = [proto / name for name in ("native_arrays.cpp", "native_runtime.cpp", "scalar_io.cpp")]
        ll.write_text(module)
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-O1",
                                 "-Wno-override-module", *flags, ll, ROOT / "tests/g2/array_lifetime.cpp",
                                 *runtime, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)
        result = self.run_command(self.bin)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""))

    def test_return_inside_an_argument_skips_its_siblings_and_runs_postconditions(self):
        self.compare('''module flow;
fn later() -> i32 { io::println("unexpected"); 100 }
fn add(a: i32, b: i32) -> i32 { a + b }
fn choose(n: i32) -> i32 pre(n > 0) post(r: r == n) {
    let a = 22;
    let b = if n == 1 {
        add({ return n; }, later())
    } else { { let a = n; a } };
    b
}
fn main() -> i32 { io::println(choose(1)); choose(3) }
''', "1\n", "i32:3")
        src = "module exitcheck; fn f() -> i32 post(r: r > 1) { return 0; } fn main() -> i32 { f() }"
        col = src.index("post(") + 1
        trace = self.compare(src, "", None, f"{self.src}:1:{col}: [E_RUNTIME] postcondition failed in `f`")
        self.assertIn(f"hit panic.post 1:{col}\n", trace)

    def test_numeric_comparisons_checked_boundaries_and_recursion(self):
        source = '''module numbers;
fn count(n: i32) -> i32 { if n == 0 { 0 } else { 1 + count(n - 1) } }
fn main() -> i32 {
    let n: i32 = -2147483648;
    io::println((n as f64) / 2.0);
    io::println(-0.0);
    io::println(1.25 * 2.0);
    io::println(1.25 <= 2.0);
    io::println(!false == true);
    io::println(count(254));
    n / 2
}'''
        self.compare(source, "-1073741824\n0\n2.5\ntrue\ntrue\n254\n", "i32:-1073741824")
        src = source.replace("count(254)", "count(255)")
        line = src.splitlines()[1]
        self.compare(src, "-1073741824\n0\n2.5\ntrue\ntrue\n", None,
                     f"{self.src}:2:{line.rindex('count(')+1}: [E_RUNTIME] recursion limit of 256 nested calls exceeded in `count`")
        for expr, operator, message in (
                ("n / -1", "/", "i32 overflow in `/`"), ("-n", "-", "i32 overflow in `-`"),
                ("n - 1", "-", "i32 overflow in `-`"), ("n * 2", "*", "i32 overflow in `*`"),
                ("1e308 * 2.0", "*", "numeric overflow: the result of `*` is not a finite f64"),
                ("1.0 / -0.0", "/", "division by zero"),
                ("1e999", "1e999", "numeric overflow: the numeric literal is not a finite f64")):
            with self.subTest(expr=expr):
                src = 'module edge; fn main() { let n: i32 = -2147483648;\nio::println(' + expr + '); }'
                col = src.splitlines()[1].index(operator) + 1
                self.compare(src, "", None, f"{self.src}:2:{col}: [E_RUNTIME] {message}")

    def test_byte_strings_and_audit_keep_embedded_nul_and_unicode(self):
        self.src.write_text(r'''module bytes;
fn copy(x: str) -> str { x.clone() }
fn main() {
    let a = copy("가\0b");
    io::println(a); io::println(a == "가\0b"); io::println(a != "가\0c");
    trace::audit("q\n\0\\");
    io::println("");
}''', encoding="utf-8")
        expected = "가\0b\ntrue\ntrue\naudit:q\\u000a\\u0000\\\\\n\n"
        self.build()
        for args in ([SALUS, "run", "--engine", "mir", self.src], [self.bin]):
            run = subprocess.run(args, cwd=self.dir, text=True, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=20)
            self.assertEqual((run.returncode, run.stdout), (0, expected))

    def test_plain_native_executable_runs_after_removing_source_and_has_no_observation_symbols(self):
        shutil.copyfile(ROOT / "examples/contracts.sal", self.src)
        def emit(*flags):
            r = self.run_command(SALUS, "emit-llvm", *flags, self.src)
            self.assertEqual((r.returncode, r.stderr), (0, ""))
            return r.stdout
        plain, hits, result = emit(), emit("--trace-mir"), emit("--trace-result")
        self.assertRegex(plain, r"\b(sub nsw i64|icmp sge i32)\b")
        self.assertNotIn("salus_hit", plain + result)
        self.assertNotIn("salus_result_", plain + hits)
        self.assertIn("@salus_hit", hits)
        self.assertIn("@salus_result_unit", result)
        self.assertEqual(plain, emit())
        self.build()
        self.src.unlink()
        r = self.run_command(self.bin)
        self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "4\n", ""))
        nm = self.run_command("nm", self.bin)
        self.assertEqual(nm.returncode, 0, nm.stderr)
        self.assertNotRegex(nm.stdout, r"\b_?salus_(?:hit|result_)")

    def test_failed_build_preserves_existing_output_and_frontend_errors_take_precedence(self):
        self.bin.write_bytes(b"old artifact")
        for body, code in [('struct Box { v: i32; } fn main() { let b = Box { v: 1 }; }', "E_MIR"),
                           ('async fn main() { io::println("not run"); }', "E_MIR"),
                           ('fn main() { io::println(f"v={1}"); }', "E_MIR"),
                           ('fn main() { let a: [f64[s]; 1] = [1[mg]]; }', "E_UNIT"),
                           ('fn main() { let a = [[Phi::new("PRIVATE-SENTINEL")]]; log::info(a[0][0]); }', "E_PHI"),
                           ('fn main() { let a = [1, 2]; let x = a[true]; }', "E_TYPE"),
                           ('async fn main() {} fn bad() { let n: i32 = true; }', "E_TYPE")]:
            self.src.write_text("module backend; " + body, encoding="utf-8")
            for args in (["run", "--engine", "mir"], ["emit-llvm"], ["build", "-o", self.bin]):
                run = self.run_command(SALUS, *args, self.src)
                self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                self.assertIn(f"[{code}]", run.stderr)
                self.assertNotIn("internal error", run.stderr)
                self.assertNotIn("PRIVATE-SENTINEL", run.stderr)
        self.src.write_text("module ok; fn main() {}", encoding="utf-8")
        env = dict(os.environ, SALUS_CLANGXX=str(self.dir / "missing clang++"))
        bad = self.run_command(SALUS, "build", "-o", self.bin, self.src, env=env)
        self.assertEqual((bad.returncode, self.bin.read_bytes()), (2, b"old artifact"))
        collision = self.run_command(SALUS, "build", "-o", self.src, self.src)
        self.assertEqual((collision.returncode, self.src.read_text()), (2, "module ok; fn main() {}"))
        self.assertEqual(list(self.dir.glob(".salus-build-*")), [])
        for options in (["run", "--trace-mir"], ["run", "--engine", "mir", "--trace-tasks"],
                        ["run", "--engine", "mir", "--schedule", "load-first"], ["emit-llvm", "-o", self.bin],
                        ["run", "--engine", "unknown"], ["build"]):
            self.assertEqual(self.run_command(SALUS, *options, self.src).returncode, 2)

    def mutate_native_ir(self, before, after):
        clang = shutil.which(os.environ.get("SALUS_CLANGXX") or "clang++")
        self.assertIsNotNone(clang)
        wrapper = self.dir / "mutate native IR"
        wrapper.write_text(f'''#!{sys.executable}
import os, sys
from pathlib import Path
ll = next(Path(a) for a in sys.argv[1:] if a.endswith(".ll"))
ir = ll.read_text()
assert {before!r} in ir
ll.write_text(ir.replace({before!r}, {after!r}))
os.execv({clang!r}, [{clang!r}, *sys.argv[1:]])
''', encoding="utf-8")
        wrapper.chmod(0o700)
        return patch.dict(os.environ, SALUS_CLANGXX=str(wrapper))

    def test_shifted_native_bounds_diagnostic_is_caught_at_the_registered_source_site(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["out-of-bounds"]
        with self.mutate_native_ir("i32 5, i32 11", "i32 5, i32 12"):
            wrong = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
        mir, native = wrong["engines"]["mir"], wrong["engines"]["native"]
        self.assertEqual(mir["effects"], native["effects"])
        self.assertEqual(mir["outcome"], {"panic": {"code": "bounds", "site": "read-index"}})
        self.assertIsNone(native["outcome"])
        self.assertTrue(any("native: unexpected panic site or diagnostic" in m for m in wrong["failures"]))

    def test_independently_wrong_native_branch_and_agreeing_wrong_backends_are_caught(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["branch-true"]
        source = measure.source_for(case)
        with self.mutate_native_ir("icmp sgt i32", "icmp sle i32"):
            wrong = measure.measure_case(case, source, SALUS, self.dir, points)
        self.assertEqual(wrong["engines"]["mir"]["outcome"], {"return": "i32:1"})
        self.assertEqual(wrong["engines"]["native"]["outcome"], {"return": "i32:-1"})
        self.assertIn("MIR and native execution records differ", wrong["failures"])
        both = measure.measure_case(case, source.replace("n > 0", "n <= 0"), SALUS, self.dir, points)
        self.assertEqual(both["engines"]["mir"], both["engines"]["native"])
        self.assertTrue(any("mir effects" in f for f in both["failures"]))
        self.assertTrue(any("native outcome" in f for f in both["failures"]))


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        SALUS = Path(sys.argv.pop(1)).resolve()
    if "--sanitize-native" in sys.argv:
        sys.argv.remove("--sanitize-native")
        SANITIZE_NATIVE = True
    unittest.main()
