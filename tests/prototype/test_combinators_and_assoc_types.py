"""Track L5 tests: Option/Result/Vec combinators and concept associated types."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class CombinatorsAndAssocTypesTests(unittest.TestCase):
    def run_salus(self, *args):
        return subprocess.run(
            [str(SALUS), *args],
            capture_output=True,
            text=True,
            timeout=60,
        )

    def write_case(self, tmp: Path, name: str, code: str) -> Path:
        path = tmp / name
        path.write_text(code, encoding="utf-8")
        return path

    def assert_three_engines(self, path: Path, expected_out: str, expected_err: str = ""):
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = self.run_salus("run", "--engine", engine, str(path))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)
                self.assertEqual(res.stderr, expected_err)

    def test_option_and_result_map_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "opt_res_map.sal",
                "module demo.opt_res_map;\n"
                "struct ErrCode { code: i32; }\n"
                "struct Tag {\n"
                "    v: i32;\n"
                "    ~Tag() { trace::audit(\"drop-tag\"); }\n"
                "}\n"
                "fn main() {\n"
                "    let factor: i32 = 3;\n"
                "    let a: i32? = Some(14);\n"
                "    let b: i32? = None;\n"
                "    let a2 = a.map(move |x: i32| x * factor);\n"
                "    let b2 = b.map(move |x: i32| x * factor);\n"
                "    io::println(a2 ?? 0);\n"
                "    io::println(b2 ?? -1);\n"
                "    let c: i32? = Some(14);\n"
                "    let tagged = c.map(|x| Tag { v: x + 1 });\n"
                "    match tagged {\n"
                "        Some(t) => io::println(t.v),\n"
                "        None => io::println(0),\n"
                "    }\n"
                "    let ok_v: Result<i32, ErrCode> = Ok(20);\n"
                "    let err_v: Result<i32, ErrCode> = Err(ErrCode { code: 404 });\n"
                "    let ok2 = ok_v.map(|x| x + 5);\n"
                "    let err2 = err_v.map(|x| x + 5);\n"
                "    match ok2 {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                "    match err2 {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(e) => io::println(e.code),\n"
                "    }\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "42\n-1\n15\n25\n404\n",
                "audit:drop-tag\n",
            )

    def test_vec_map_and_filter_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "vec_comb.sal",
                "module demo.vec_comb;\n"
                "fn main() {\n"
                "    var nums: Vec<i32> = Vec::<i32>::new();\n"
                "    nums.push(5);\n"
                "    nums.push(12);\n"
                "    nums.push(8);\n"
                "    nums.push(20);\n"
                "    let threshold: i32 = 10;\n"
                "    let big = nums.filter(move |x: i32| x > threshold);\n"
                "    let doubled = big.map(|x| x * 2);\n"
                "    io::println(nums.len());\n"
                "    io::println(big.len());\n"
                "    io::println(doubled.len());\n"
                "    var sum: i32 = 0;\n"
                "    for v in &doubled { sum = sum + v; }\n"
                "    io::println(sum);\n"
                "}\n",
            )
            self.assert_three_engines(src, "4\n2\n2\n64\n")

    def test_concept_associated_types_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "assoc_types.sal",
                "module demo.assoc_types;\n"
                "concept Container {\n"
                "    type Item;\n"
                "    fn first(&self) -> Self::Item;\n"
                "}\n"
                "struct IntBox { value: i32; }\n"
                "impl Container for IntBox {\n"
                "    type Item = i32;\n"
                "    fn first(&self) -> Self::Item { self.value }\n"
                "}\n"
                "struct BoolBox { flag: bool; }\n"
                "impl Container for BoolBox {\n"
                "    type Item = bool;\n"
                "    fn first(&self) -> Self::Item { self.flag }\n"
                "}\n"
                "fn extract<T: Container>(c: &T) -> T::Item {\n"
                "    c.first()\n"
                "}\n"
                "fn main() {\n"
                "    let ib = IntBox { value: 77 };\n"
                "    let bb = BoolBox { flag: true };\n"
                "    io::println(extract(&ib));\n"
                "    io::println(extract(&bb));\n"
                "}\n",
            )
            self.assert_three_engines(src, "77\ntrue\n")

    def test_concept_associated_type_errors(self):
        cases = [
            (
                "missing_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { fn first(&self) -> i32 { self.v } }\n"
                "fn main() {}\n",
                "E_TYPE",
            ),
            (
                "unknown_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; type Extra = bool; fn first(&self) -> Self::Item { self.v } }\n"
                "fn main() {}\n",
                "E_NAME",
            ),
            (
                "wrong_return_for_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; fn first(&self) -> bool { true } }\n"
                "fn main() {}\n",
                "E_TYPE",
            ),
            (
                "duplicate_assoc_type",
                "module m;\n"
                "concept Container { type Item; fn first(&self) -> Self::Item; }\n"
                "struct Boxed { v: i32; }\n"
                "impl Container for Boxed { type Item = i32; type Item = i32; fn first(&self) -> Self::Item { self.v } }\n"
                "fn main() {}\n",
                "E_NAME",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, expected in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertNotEqual(res.returncode, 0, f"{name} should fail")
                    self.assertIn(expected, res.stderr)

    def test_result_map_or_and_recursive_equality_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "result_map_or_eq.sal",
                "module demo.result_eq;\n"
                "enum RateErr { Invalid, AboveLimit }\n"
                "fn check_rate(r: f64[mL/h]) -> Result<f64[mL/h], RateErr>\n"
                "    post(out: out.map_or(true, |v| v >= 0.0[mL/h] && v <= 500.0[mL/h]))\n"
                "{\n"
                "    if !r.is_finite() || r < 0.0[mL/h] { return Err(RateErr::Invalid); }\n"
                "    if r > 500.0[mL/h] { return Err(RateErr::AboveLimit); }\n"
                "    Ok(r)\n"
                "}\n"
                "fn make_ok_str() -> Result<String, RateErr> { Ok(String::from(\"hi\")) }\n"
                "fn make_err_str() -> Result<String, RateErr> { Err(RateErr::Invalid) }\n"
                "fn make_void(ok: bool) -> Result<void, RateErr> { if ok { Ok(()) } else { Err(RateErr::Invalid) } }\n"
                "fn make_nested(tag: i32) -> Option<Result<i32, RateErr>> {\n"
                "    if tag == 0 { None } else if tag == 1 { Some(Ok(7)) } else { Some(Err(RateErr::AboveLimit)) }\n"
                "}\n"
                "fn probe_eval(label: str, v: i32) -> i32 { io::println(label); v }\n"
                "fn main() {\n"
                "    let ok_rate = check_rate(25.0[mL/h]);\n"
                "    let err_rate = check_rate(999.0[mL/h]);\n"
                "    io::println(ok_rate.map_or(probe_eval(\"eager-default\", 0), |v| -> i32 { 10 }));\n"
                "    io::println(ok_rate.is_ok());\n"
                "    io::println(err_rate.map_or(probe_eval(\"err-default\", 99), |v| -> i32 { 10 }));\n"
                "    io::println(check_rate(999.0[mL/h]) == Err(RateErr::AboveLimit));\n"
                "    io::println(Err(RateErr::AboveLimit) == check_rate(999.0[mL/h]));\n"
                "    io::println(err_rate == Err(RateErr::Invalid));\n"
                "    io::println(err_rate != Err(RateErr::Invalid));\n"
                "    io::println(RateErr::Invalid == RateErr::Invalid);\n"
                "    io::println(RateErr::Invalid != RateErr::AboveLimit);\n"
                "    io::println(make_void(true) == Ok(()));\n"
                "    io::println(make_void(true) == Ok());\n"
                "    io::println(make_void(false) != Ok());\n"
                "    io::println(make_void(false) == Err(RateErr::Invalid));\n"
                "    io::println(make_nested(1) == Some(Ok(7)));\n"
                "    io::println(Some(Ok(7)) == make_nested(1));\n"
                "    io::println(make_nested(0) == None);\n"
                "    io::println(make_nested(2) == Some(Err(RateErr::AboveLimit)));\n"
                "    let nan_ok = check_rate(5.0[mL/h]);\n"
                "    let nan_wrap: Result<f64, RateErr> = Ok(f64::NAN);\n"
                "    io::println(nan_wrap == Ok(f64::NAN));\n"
                "    io::println(nan_wrap != Ok(f64::NAN));\n"
                "    io::println(nan_ok == Ok(5.0[mL/h]));\n"
                "    let r_i32: Result<i32, RateErr> = Ok(4);\n"
                "    io::println(r_i32.map_or(99, |x| x + 3));\n"
                "    io::println(make_ok_str().map_or(String::from(\"fb\"), |s| s));\n"
                "    io::println(make_err_str().map_or(String::from(\"fb\"), |s| s));\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "eager-default\n10\ntrue\nerr-default\n99\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\n7\nhi\nfb\n",
            )

    def test_assoc_types_in_bodies_nested_blocks_generic_impl_and_cycles(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "assoc_bodies.sal",
                "module demo.assoc_bodies;\n"
                "concept Producer {\n"
                "    type Item;\n"
                "    fn produce(&self, flag: bool) -> Self::Item;\n"
                "}\n"
                "struct Box<U> { value: U; }\n"
                "impl<U> Producer for Box<U> {\n"
                "    type Item = U;\n"
                "    fn produce(&self, flag: bool) -> Self::Item {\n"
                "        var list: Vec<Self::Item> = Vec::<Self::Item>::new();\n"
                "        if flag {\n"
                "            let local_val: Self::Item = self.value.clone();\n"
                "            list.push(local_val);\n"
                "        } else {\n"
                "            var i: i32 = 0;\n"
                "            while i < 1 {\n"
                "                let step_val: Self::Item = self.value.clone();\n"
                "                list.push(step_val);\n"
                "                i = i + 1;\n"
                "            }\n"
                "        }\n"
                "        list.remove(0)\n"
                "    }\n"
                "}\n"
                "fn run_producer<T: Producer>(p: &T, flag: bool) -> T::Item {\n"
                "    var out_list: Vec<T::Item> = Vec::<T::Item>::new();\n"
                "    let v: T::Item = p.produce(flag);\n"
                "    out_list.push(v);\n"
                "    out_list.remove(0)\n"
                "}\n"
                "fn main() {\n"
                "    let b = Box::<String> { value: String::from(\"salus-assoc\") };\n"
                "    let s1 = run_producer(&b, true);\n"
                "    let s2 = run_producer(&b, false);\n"
                "    io::println(f\"{s1}:{s2}\");\n"
                "}\n",
            )
            self.assert_three_engines(src, "salus-assoc:salus-assoc\n")

            for name, body in (
                ("nested_self_cycle", "impl Bad for Node { type A = Vec<Self::A>; }"),
                ("mutual_cycle", "impl Mutual for Node { type A = Self::B; type B = Self::A; }"),
            ):
                with self.subTest(case=name):
                    concept_decl = (
                        "concept Bad { type A; }\n"
                        if name == "nested_self_cycle"
                        else "concept Mutual { type A; type B; }\n"
                    )
                    bad_src = self.write_case(
                        Path(td),
                        f"{name}.sal",
                        f"module m;\nstruct Node {{ v: i32; }}\n{concept_decl}{body}\nfn main() {{}}\n",
                    )
                    r = self.run_salus("check", str(bad_src))
                    self.assertEqual(r.returncode, 1, r.stderr)
                    self.assertIn("[E_TYPE]", r.stderr)
                    self.assertIn("cyclic associated type", r.stderr)


if __name__ == "__main__":
    unittest.main()
