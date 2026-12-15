"""Track S1 tests: local var struct field assign, &mut Vec indexing, and Option/Result/Vec combinators."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class LangErgonomicsAndCombinatorsTests(unittest.TestCase):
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

    def test_local_var_struct_field_and_mut_vec_index_assign(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "mut_assign.sal",
                "module demo.mut_assign;\n"
                "struct Counter {\n"
                "    count: i32;\n"
                "    label: str;\n"
                "}\n"
                "struct Bucket {\n"
                "    items: Vec<i32>;\n"
                "    fn bump(&mut self, idx: i32, delta: i32) {\n"
                "        self.items[idx] += delta;\n"
                "    }\n"
                "}\n"
                "fn set_slot(v: &mut Vec<i32>, idx: i32, val: i32) {\n"
                "    v[idx] = val;\n"
                "}\n"
                "fn main() {\n"
                "    var c = Counter { count: 10, label: \"init\" };\n"
                "    c.count = 25;\n"
                "    c.count += 5;\n"
                "    c.label = \"done\";\n"
                "    io::println(c.count);\n"
                "    io::println(c.label);\n"
                "    var v: Vec<i32> = Vec::<i32>::new();\n"
                "    v.push(1);\n"
                "    v.push(2);\n"
                "    set_slot(&mut v, 1, 99);\n"
                "    io::println(v[0]);\n"
                "    io::println(v[1]);\n"
                "    var b = Bucket { items: v };\n"
                "    b.bump(0, 41);\n"
                "    io::println(b.items[0]);\n"
                "}\n",
            )
            self.assert_three_engines(src, "30\ndone\n1\n99\n42\n")

    def test_local_struct_field_assign_rejects_immutable_and_live_borrow(self):
        with tempfile.TemporaryDirectory() as td:
            imm = self.write_case(
                Path(td),
                "imm_field.sal",
                "module demo.imm_field;\n"
                "struct Box { x: i32; }\n"
                "fn main() {\n"
                "    let b = Box { x: 1 };\n"
                "    b.x = 2;\n"
                "}\n",
            )
            res = self.run_salus("check", str(imm))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("E_TYPE", res.stderr)

            live = self.write_case(
                Path(td),
                "live_borrow_field.sal",
                "module demo.live_borrow_field;\n"
                "struct Box { x: i32; }\n"
                "fn main() {\n"
                "    var b = Box { x: 1 };\n"
                "    let r = &b;\n"
                "    b.x = 2;\n"
                "    io::println(r.x);\n"
                "}\n",
            )
            res2 = self.run_salus("check", str(live))
            self.assertNotEqual(res2.returncode, 0)
            self.assertIn("E_BORROW", res2.stderr)

    def test_option_and_result_combinators_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "opt_res_comb.sal",
                "module demo.opt_res_comb;\n"
                "struct ErrCode { code: i32; }\n"
                "struct WrappedErr { msg: str; code: i32; }\n"
                "fn half_even(x: i32) -> i32? {\n"
                "    if x % 2 == 0 { Some(x / 2) } else { None }\n"
                "}\n"
                "fn check_pos(x: i32) -> Result<i32, ErrCode> {\n"
                "    if x > 0 { Ok(x * 10) } else { Err(ErrCode { code: -1 }) }\n"
                "}\n"
                "fn main() {\n"
                "    let a: i32? = Some(8);\n"
                "    let b: i32? = None;\n"
                "    io::println(a.is_some());\n"
                "    io::println(a.is_none());\n"
                "    io::println(b.is_some());\n"
                "    io::println(b.is_none());\n"
                "    io::println(a.unwrap_or(0));\n"
                "    io::println(b.unwrap_or(77));\n"
                "    let c: i32? = Some(8);\n"
                "    let d: i32? = Some(7);\n"
                "    let e: i32? = None;\n"
                "    io::println(c.and_then(|x| half_even(x)).unwrap_or(-1));\n"
                "    io::println(d.and_then(|x| half_even(x)).unwrap_or(-2));\n"
                "    io::println(e.and_then(|x| half_even(x)).unwrap_or(-3));\n"
                "    let r1: Result<i32, ErrCode> = Ok(3);\n"
                "    let r2: Result<i32, ErrCode> = Err(ErrCode { code: 404 });\n"
                "    io::println(r1.is_ok());\n"
                "    io::println(r1.is_err());\n"
                "    io::println(r2.is_ok());\n"
                "    io::println(r2.is_err());\n"
                "    io::println(r1.unwrap_or(0));\n"
                "    io::println(r2.unwrap_or(99));\n"
                "    let r3: Result<i32, ErrCode> = Ok(4);\n"
                "    let r4: Result<i32, ErrCode> = Err(ErrCode { code: 500 });\n"
                "    io::println(r3.and_then(|x| check_pos(x)).unwrap_or(-9));\n"
                "    let r5 = r4.map_err(|err| WrappedErr { msg: \"wrapped\", code: err.code + 1 });\n"
                "    match r5 {\n"
                "        Ok(v) => io::println(v),\n"
                "        Err(w) => io::println(w.code),\n"
                "    }\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "true\nfalse\nfalse\ntrue\n8\n77\n4\n-2\n-3\n"
                "true\nfalse\nfalse\ntrue\n3\n99\n40\n501\n",
            )

    def test_vec_is_empty_pop_clear_fold_any_all_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "vec_comb.sal",
                "module demo.vec_comb;\n"
                "struct Item {\n"
                "    id: i32;\n"
                "    ~Item() { trace::audit(\"drop-item\"); }\n"
                "}\n"
                "fn main() {\n"
                "    var v: Vec<i32> = Vec::<i32>::new();\n"
                "    io::println(v.is_empty());\n"
                "    io::println(v.pop().is_none());\n"
                "    v.push(2);\n"
                "    v.push(4);\n"
                "    v.push(6);\n"
                "    io::println(v.is_empty());\n"
                "    let sum = v.fold(10, |acc, x| acc + x);\n"
                "    io::println(sum);\n"
                "    io::println(v.any(|x| x == 4));\n"
                "    io::println(v.any(|x| x == 9));\n"
                "    io::println(v.all(|x| x % 2 == 0));\n"
                "    io::println(v.all(|x| x < 5));\n"
                "    io::println(v.pop().unwrap_or(-1));\n"
                "    io::println(v.len());\n"
                "    v.clear();\n"
                "    io::println(v.is_empty());\n"
                "    var owned: Vec<Item> = Vec::<Item>::new();\n"
                "    owned.push(Item { id: 1 });\n"
                "    owned.push(Item { id: 2 });\n"
                "    owned.clear();\n"
                "    io::println(owned.len());\n"
                "}\n",
            )
            self.assert_three_engines(
                src,
                "true\ntrue\nfalse\n22\ntrue\nfalse\ntrue\nfalse\n6\n2\ntrue\n0\n",
                "audit:drop-item\naudit:drop-item\n",
            )


if __name__ == "__main__":
    unittest.main()
