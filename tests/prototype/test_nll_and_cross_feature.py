"""Track L6 tests: Non-Lexical Lifetimes (NLL), loop borrows, assoc-type cycle guard, and cross-feature integration."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class NllAndCrossFeatureTests(unittest.TestCase):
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

    def test_nll_local_borrow_released_after_last_use_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "nll_ok.sal",
                "module demo.nll_ok;\n"
                "struct Counter {\n"
                "    count: i32;\n"
                "    ~Counter() { trace::audit(\"drop-counter\"); }\n"
                "}\n"
                "fn main() {\n"
                "    var c = Counter { count: 10 };\n"
                "    let r = &c;\n"
                "    io::println(r.count);\n"
                "    // NLL: r is not used below, so its shared borrow ends here.\n"
                "    let mr = &mut c;\n"
                "    mr.count = mr.count + 15;\n"
                "    // NLL: mr is not used below, so its exclusive borrow ends here.\n"
                "    io::println(c.count);\n"
                "}\n",
            )
            self.assert_three_engines(src, "10\n25\n", "audit:drop-counter\n")

    def test_nll_still_rejects_live_borrow_and_alias_conflict(self):
        cases = [
            (
                "nll_shared_still_live",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r = &c;\n"
                "    c = Counter { count: 2 };\n"
                "    io::println(r.count);\n"
                "}\n",
                (":6:5: [E_BORROW]", "cannot move or change 'c' while it is borrowed"),
            ),
            (
                "nll_mut_still_live",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let mr = &mut c;\n"
                "    io::println(c.count);\n"
                "    mr.count = 3;\n"
                "}\n",
                (":6:19: [E_BORROW]", "cannot access 'c.count' while it is mutably borrowed"),
            ),
            (
                "nll_alias_extends_borrow",
                "module m;\n"
                "struct Counter { count: i32; }\n"
                "fn id(x: &Counter) -> &Counter { x }\n"
                "fn main() {\n"
                "    var c = Counter { count: 1 };\n"
                "    let r = &c;\n"
                "    let r2 = id(r);\n"
                "    c = Counter { count: 9 };\n"
                "    io::println(r2.count);\n"
                "}\n",
                (":8:5: [E_BORROW]", "cannot move or change 'c' while it is borrowed"),
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, (loc_code, msg_sub) in cases:
                with self.subTest(case=name):
                    src = self.write_case(Path(td), f"{name}.sal", code)
                    res = self.run_salus("check", str(src))
                    self.assertEqual(res.returncode, 1, f"{name} should fail: {res.stderr}")
                    self.assertIn(loc_code, res.stderr)
                    self.assertIn(msg_sub, res.stderr)
                    self.assertNotIn("a shared structure parameter can only", res.stderr)

    def test_loop_borrows_positive_and_negative(self):
        with tempfile.TemporaryDirectory() as td:
            ok_src = self.write_case(
                Path(td),
                "loop_borrow_ok.sal",
                "module demo.loop_borrow_ok;\n"
                "struct Acc { total: i32; }\n"
                "fn add_step(a: &mut Acc, step: i32) { a.total = a.total + step; }\n"
                "fn main() {\n"
                "    var acc = Acc { total: 0 };\n"
                "    var i: i32 = 1;\n"
                "    while i <= 4 {\n"
                "        let r = &acc;\n"
                "        let prev = r.total;\n"
                "        add_step(&mut acc, i);\n"
                "        if acc.total != prev + i { io::println(-1); }\n"
                "        i = i + 1;\n"
                "    }\n"
                "    io::println(acc.total);\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "10\n")

            bad_src = self.write_case(
                Path(td),
                "loop_borrow_bad.sal",
                "module demo.loop_borrow_bad;\n"
                "struct Acc { total: i32; }\n"
                "fn main() {\n"
                "    var acc = Acc { total: 0 };\n"
                "    let r = &acc;\n"
                "    var i: i32 = 0;\n"
                "    while i < 3 {\n"
                "        acc = Acc { total: i };\n"
                "        i = i + 1;\n"
                "    }\n"
                "    io::println(r.total);\n"
                "}\n",
            )
            res = self.run_salus("check", str(bad_src))
            self.assertEqual(res.returncode, 1, res.stderr)
            self.assertIn(":8:9: [E_BORROW]", res.stderr)
            self.assertIn("cannot move or change 'acc' while it is borrowed", res.stderr)

    def test_associated_type_cycle_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "assoc_cycle.sal",
                "module demo.assoc_cycle;\n"
                "concept Loop {\n"
                "    type Item;\n"
                "}\n"
                "struct S { v: i32; }\n"
                "impl Loop for S {\n"
                "    type Item = Self::Item;\n"
                "}\n"
                "fn main() {}\n",
            )
            res = self.run_salus("check", str(src))
            self.assertEqual(res.returncode, 1, res.stderr)
            self.assertIn("[E_TYPE]", res.stderr)
            self.assertIn("cyclic associated type", res.stderr)

    def test_cross_feature_integration_three_engines(self):
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(
                Path(td),
                "cross_feature.sal",
                "#![safety_class(B)]\n"
                "module demo.cross_feature;\n"
                "concept Readable {\n"
                "    type Value;\n"
                "    fn read(&self) -> Self::Value;\n"
                "}\n"
                "struct Pair<A, B> {\n"
                "    first: A;\n"
                "    second: B;\n"
                "}\n"
                "struct Sample {\n"
                "    val: i32;\n"
                "    ~Sample() { trace::audit(\"drop-sample\"); }\n"
                "}\n"
                "impl Readable for Sample {\n"
                "    type Value = i32;\n"
                "    fn read(&self) -> Self::Value { self.val }\n"
                "}\n"
                "fn pick_higher(a: &Sample, b: &Sample) -> &Sample {\n"
                "    if a.val >= b.val { return a; }\n"
                "    b\n"
                "}\n"
                "fn read_item<T: Readable>(x: &T) -> T::Value {\n"
                "    x.read()\n"
                "}\n"
                "#[req(\"REQ-CROSS-1\")]\n"
                "export fn compute_score(x: i32) -> i32 {\n"
                "    let p = Phi::new(x);\n"
                "    let p2 = p.map(|v| v * 2);\n"
                "    p2.reveal(\"audit-score\")\n"
                "}\n"
                "fn main() {\n"
                "    var s1 = Sample { val: 15 };\n"
                "    let s2 = Sample { val: 25 };\n"
                "    let best = pick_higher(&s1, &s2);\n"
                "    let best_val = read_item(best);\n"
                "    // NLL releases best borrow of s1 before mutating s1\n"
                "    let ms1 = &mut s1;\n"
                "    ms1.val = 30;\n"
                "    let pair = Pair::<i32, i32> { first: best_val, second: s1.val };\n"
                "    var nums: Vec<i32> = Vec::<i32>::new();\n"
                "    nums.push(pair.first);\n"
                "    nums.push(pair.second);\n"
                "    nums.push(5);\n"
                "    let filtered = nums.filter(|v| v >= 20).map(|v| v + 1);\n"
                "    var total: i32 = 0;\n"
                "    for n in &filtered { total = total + n; }\n"
                "    let opt: i32? = Some(total);\n"
                "    let out = opt.map(|v| compute_score(v)) ?? 0;\n"
                "    io::println(out);\n"
                "}\n",
            )
            # filtered = [26, 31], total = 57, compute_score(57) = 114
            self.assert_three_engines(
                src,
                "114\n",
                "audit:audit-score\naudit:drop-sample\naudit:drop-sample\n",
            )

    def test_cfg_nll_branches_shadowing_closures_reborrow_and_await(self):
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            ok_src = self.write_case(
                td_path,
                "cfg_nll_ok.sal",
                "module demo.cfg_nll_ok;\n"
                "struct Boxed { v: i32; }\n"
                "fn forward_local_mut(x: &mut Boxed) {\n"
                "    let alias = &mut x;\n"
                "    alias.v = alias.v + 4;\n"
                "}\n"
                "fn check_branch(cond: bool) -> i32 {\n"
                "    var c = Boxed { v: 10 };\n"
                "    let r = &c;\n"
                "    if cond {\n"
                "        r.v\n"
                "    } else {\n"
                "        c.v = 25;\n"
                "        c.v\n"
                "    }\n"
                "}\n"
                "fn main() {\n"
                "    let b1 = check_branch(true);\n"
                "    let b2 = check_branch(false);\n"
                "    var a = Boxed { v: 1 };\n"
                "    var b = Boxed { v: 2 };\n"
                "    let s = &a;\n"
                "    {\n"
                "        let s = &b;\n"
                "        io::println(s.v);\n"
                "    }\n"
                "    a.v = 3;\n"
                "    let r1 = &mut a;\n"
                "    forward_local_mut(r1);\n"
                "    let r2 = &mut r1;\n"
                "    r2.v = r2.v + 5;\n"
                "    io::println(f\"{b1}:{b2}:{a.v}\");\n"
                "}\n",
            )
            self.assert_three_engines(ok_src, "2\n10:25:12\n")

            async_ok = self.write_case(
                td_path,
                "cfg_nll_await_ok.sal",
                "module demo.cfg_nll_await_ok;\n"
                "struct Item { v: i32; }\n"
                "async fn step() -> i32 { 7 }\n"
                "async fn work() -> i32 {\n"
                "    let x = Item { v: 5 };\n"
                "    let r = &x;\n"
                "    let first = r.v;\n"
                "    let second = step().await;\n"
                "    first + second\n"
                "}\n"
                "fn main() {}\n",
            )
            r_async = self.run_salus("check", str(async_ok))
            self.assertEqual(r_async.returncode, 0, r_async.stderr)

            bad_cases = [
                (
                    "loop_back_edge_conflict",
                    "module m;\n"
                    "struct C { v: i32; }\n"
                    "fn main() {\n"
                    "    var acc = C { v: 0 };\n"
                    "    let r = &acc;\n"
                    "    var i: i32 = 0;\n"
                    "    while i < 3 {\n"
                    "        let _x = r.v;\n"
                    "        acc.v = i;\n"
                    "        i = i + 1;\n"
                    "    }\n"
                    "}\n",
                    "[E_BORROW]",
                ),
                (
                    "closure_capture_keeps_borrow_live",
                    "module m;\n"
                    "struct C { v: i32; }\n"
                    "fn main() {\n"
                    "    var c = C { v: 1 };\n"
                    "    let r = &c;\n"
                    "    let f = || r.v;\n"
                    "    c.v = 2;\n"
                    "    io::println(f());\n"
                    "}\n",
                    "[E_BORROW]",
                ),
                (
                    "reborrow_mut_blocks_parent_write",
                    "module m;\n"
                    "struct C { v: i32; }\n"
                    "fn main() {\n"
                    "    var c = C { v: 1 };\n"
                    "    let r1 = &mut c;\n"
                    "    let r2 = &mut r1;\n"
                    "    r1.v = 2;\n"
                    "    r2.v = 3;\n"
                    "}\n",
                    "[E_BORROW]",
                ),
            ]
            for name, code, code_tag in bad_cases:
                with self.subTest(case=name):
                    f = td_path / f"{name}.sal"
                    f.write_text(code, encoding="utf-8")
                    r = self.run_salus("check", str(f))
                    self.assertEqual(r.returncode, 1, f"{name}: {r.stderr}")
                    self.assertIn(code_tag, r.stderr)


if __name__ == "__main__":
    unittest.main()
