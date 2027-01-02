"""Track L6 tests: Non-Lexical Lifetimes (NLL), loop borrows, assoc-type cycle guard, and cross-feature integration."""
import os
import re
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

    # A pattern over a reference binds views into the scrutinee, so each binding follows the rules of a `let` reference.
    PATTERN_PRELUDE = (
        "module m;\n"
        "enum Slot { Items(Vec<i32>), Pair(Vec<i32>, i32), Number(i32), }\n"
        "enum Outer { In(Slot), No, }\n"
        "enum Name { Text(String), Empty, }\n"
        "struct Holder { slot: Slot; tag: i32; fn view(&self) -> &Slot { &self.slot } }\n"
        "fn mk(a: i32) -> Vec<i32> { var v: Vec<i32> = Vec::<i32>::new(); v.push(a); v.push(a + 1); v }\n"
        "fn view(e: &Slot) -> &Slot { e }\n"
        "fn change(e: &mut Slot) -> bool { *e = Slot::Number(1); true }\n"
    )

    def check_pattern_case(self, tmp: Path, name: str, body: str, items: str = "", prefix: str = ""):
        code = self.PATTERN_PRELUDE + items + prefix + "fn main() {\n    var e: Slot = Slot::Items(mk(41));\n" + body + "\n}\n"
        return self.run_salus("check", str(self.write_case(tmp, f"{name}.sal", code)))

    def test_pattern_binding_keeps_borrowed_scrutinee_owner_locked(self):
        changed = "while it is borrowed"
        cases = [
            ("alternatives", "match &e { Slot::Items(v) | Slot::Pair(v, _) => { e = Slot::Number(1); io::println(v[1]); }"
                             " Slot::Number(n) => io::println(n), }", changed),
            ("whole_binding", "match &e { x => { e = Slot::Number(1); if let Slot::Number(n) = x { io::println(n); } } }",
             changed),
            ("reference_scrutinee", "let r: &Slot = &e; if let Slot::Items(v) = r { e = Slot::Number(1); io::println(v[1]); }",
             changed),
            ("exclusive_reference", "let r: &mut Slot = &mut e; if let Slot::Items(v) = r { *r = Slot::Number(1);"
                                    " io::println(v[1]); }", changed),
            ("call_scrutinee", "if let Slot::Items(v) = view(&e) { e = Slot::Number(1); io::println(v[1]); }", changed),
            ("method_scrutinee", "var h = Holder { slot: e, tag: 1 }; if let Slot::Items(v) = h.view()"
                                 " { h.slot = Slot::Number(1); io::println(v[1]); }", changed),
            ("nested_match", "var o: Outer = Outer::In(e); match &o { Outer::In(s) => match s { Slot::Items(v) =>"
                             " { o = Outer::No; io::println(v[1]); } _ => { } }, Outer::No => { } }", changed),
            ("derived_reference", "if let Slot::Items(v) = &e { let w: &Vec<i32> = v; e = Slot::Number(1);"
                                  " io::println(w[1]); }", changed),
            ("guard_then_body", "match &e { Slot::Items(v) if change(&mut e) => io::println(v[1]), _ => io::println(0), }",
             "cannot borrow 'e' while it is already borrowed"),
            ("exclusive_scrutinee", "if let Slot::Items(v) = &mut e { if let Slot::Number(n) = &e { io::println(n); }"
                                    " io::println(v[1]); }", "cannot access 'e' while it is mutably borrowed"),
            ("tuple_slot", "var t: (Vec<i32>, i32) = (mk(1), 2); match &t { (v, n) => { t.0 = mk(3); io::println(v[1]); } }",
             "cannot move or change 't.0' while it is borrowed"),
            ("let_else_string", "var t: Name = Name::Text(String::from(\"a\")); let Name::Text(s) = &t else { return; };"
                                " t = Name::Empty; io::println(s);", changed),
            ("var_binding", "var t: (Vec<i32>, i32) = (mk(1), 2); var (v, n) = &t; io::println(v[1]);",
             "a local reference binding must be declared with `let`"),
            ("copied_scalar_escape", "let zero: i32 = 0; let r: &i32 = match &e { Slot::Number(n) => &n, _ => &zero, };"
                                     " io::println(*r);", "cannot return reference borrowing local value 'n' from match arm"),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, body, message in cases:
                with self.subTest(case=name):
                    r = self.check_pattern_case(Path(td), name, body)
                    self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                    self.assertIn("[E_BORROW]", r.stderr)
                    self.assertIn(message, r.stderr)

    def test_pattern_binding_keeps_owner_locked_in_calls_containers_and_moves(self):
        changed = "cannot move or change '{}' while it is borrowed"
        aliased = "cannot borrow 'e' while it is already borrowed"
        take = "fn take(e: Slot) -> i32 { match e { Slot::Items(v) => v[0], _ => 0, } }\n"
        swap = "fn swap_out(e: &mut Slot, v: &Vec<i32>) -> i32 { *e = Slot::Number(1); v[1] }\n"
        cell = ("struct Cell { slot: Slot; fn reset(&mut self) { self.slot = Slot::Number(9); } }\n"
                "struct Poked { slot: Slot; fn poke(&mut self) -> i32 { match &self.slot {"
                " Slot::Items(v) => { %s v[1] } _ => 0, } } }\n")
        rec = "struct Rec { values: Vec<i32>; }\nenum Entry { Filled(Rec), Vacant, }\n"
        cases = [
            ("mutating_call", "", "match &e { Slot::Items(v) => { change(&mut e); io::println(v[1]); } _ => { } }", aliased),
            ("owner_and_binding_in_one_call", swap,
             "match &e { Slot::Items(v) => io::println(swap_out(&mut e, v)), _ => { } }", aliased),
            ("owner_moved_into_call", take,
             "match &e { Slot::Items(v) => { io::println(take(e)); io::println(v[1]); } _ => { } }", changed.format("e")),
            ("owner_moved_on_one_branch", take,
             "var total = 0; match &e { Slot::Items(v) => { if v[0] > 40 { total = take(e); }"
             " io::println(v[1] + total); } _ => { } }", changed.format("e")),
            ("mutating_method", cell % "",
             "var h = Cell { slot: e }; match &h.slot { Slot::Items(v) => { h.reset(); io::println(v[1]); } _ => { } }",
             changed.format("h")),
            ("self_field", cell % "self.slot = Slot::Number(1);",
             "var h = Poked { slot: e }; io::println(h.poke());", changed.format("self.slot")),
            ("box_deref", "", "var b: Box<Slot> = Box::new(e); match &*b { Slot::Items(v) =>"
                              " { b = Box::new(Slot::Number(1)); io::println(v[1]); } _ => { } }", changed.format("b")),
            ("else_if_let", "", "let skip: bool = false; if skip { io::println(0); } else if let Slot::Items(v) = &e"
                                " { e = Slot::Number(1); io::println(v[1]); }", changed.format("e")),
            ("vec_element_assigned", "", "var all: Vec<Slot> = Vec::<Slot>::new(); all.push(e); match &all[0] {"
             " Slot::Items(v) => { all[0] = Slot::Number(1); io::println(v[1]); } _ => { } }", changed.format("all")),
            ("vec_grows", "", "var all: Vec<Slot> = Vec::<Slot>::new(); all.push(e); match &all[0] {"
             " Slot::Items(v) => { all.push(Slot::Number(1)); io::println(v[1]); } _ => { } }", changed.format("all")),
            ("array_element_assigned", "", "var arr: [Slot; 2] = [e, Slot::Number(2)]; match &arr[0] {"
             " Slot::Items(v) => { arr[0] = Slot::Number(1); io::println(v[1]); } _ => { } }", changed.format("arr")),
            ("let_else_exclusive", "", "let Slot::Items(v) = &mut e else { return; }; e = Slot::Number(1); io::println(v[1]);",
             "cannot access 'e' while it is mutably borrowed"),
            ("struct_payload_field", rec, "var r: Entry = Entry::Filled(Rec { values: mk(41) }); match &r {"
             " Entry::Filled(x) => { r = Entry::Vacant; io::println(x.values[1]); } Entry::Vacant => { } }",
             changed.format("r")),
            ("derived_slice", rec, "var o: Option<Rec> = Some(Rec { values: mk(41) }); if let Some(x) = &o {"
             " let vals: &[i32] = &x.values[..]; o = None; io::println(vals[0]); }", changed.format("o")),
            ("owner_moved_by_let", "", "var o: Option<Vec<i32>> = Some(mk(41)); if let Some(v) = &o { let taken = o;"
             " io::println(v[1]); if let Some(w) = &taken { io::println(w[0]); } }", changed.format("o")),
            ("string_view", "", "var t: Name = Name::Text(String::from(\"a\")); match &t { Name::Text(s) =>"
             " { t = Name::Empty; io::println(s); } Name::Empty => { } }", changed.format("t")),
            ("string_view_rebound_by_match", "", "var t: Name = Name::Text(String::from(\"a\")); if let Name::Text(s) = &t"
             " { match s { other => { t = Name::Empty; io::println(other); } } }", changed.format("t")),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, items, body, message in cases:
                with self.subTest(case=name):
                    r = self.check_pattern_case(Path(td), name, body, items)
                    self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                    self.assertIn("[E_BORROW]", r.stderr)
                    self.assertIn(message, r.stderr)

    def test_borrow_read_after_for_loop_that_only_continues(self):
        # The last `continue` of a fixed-length `for` leaves the loop, so a later read keeps the borrow live inside it.
        changed = "cannot move or change '{}' while it is borrowed"
        suspended = "a borrowed reference cannot live across a suspension"
        feed = ("struct Feed { start: i32; async fn next(&self) -> Option<i32> {"
                " let now = time::now(); time::sleep_until(now + 1).await; if now == self.start { Some(1) } else { None } } }\n")
        view = "let Slot::Items(v) = &e else { return; }; "
        cases = [
            ("let_else", "", view + "for i in 0..1 { e = Slot::Number(i); continue; } io::println(v[1]);", changed.format("e")),
            ("tuple_let", "", "var t: (Vec<i32>, i32) = (mk(1), 2); let (v, n) = &t;"
                              " for i in 0..1 { t.0 = mk(3); continue; } io::println(v[1]);", changed.format("t.0")),
            ("match", "", "match &e { Slot::Items(v) => { for i in 0..1 { e = Slot::Number(i); continue; }"
                          " io::println(v[1]); } _ => { } }", changed.format("e")),
            ("plain_let", "struct Values { values: Vec<i32>; }\n",
             "var h = Values { values: mk(41) }; let v = &h.values;"
             " for i in 0..1 { h = Values { values: mk(i) }; continue; } io::println(v[1]);", changed.format("h")),
            ("array_loop", "", view + "let xs: [i32; 2] = [1, 2]; for x in xs { e = Slot::Number(x); continue; }"
                               " io::println(v[1]);", changed.format("e")),
            ("every_branch_continues", "", view + "for i in 0..2 { if i == 0 { e = Slot::Number(i); continue; }"
                                           " else { continue; } } io::println(v[1]);", changed.format("e")),
            ("nested_loops", "", view + "for i in 0..1 { for j in 0..1 { e = Slot::Number(j); continue; } continue; }"
                                 " io::println(v[1]);", changed.format("e")),
            ("async_loop", feed, view + "for await x in (Feed { start: time::now() }) { e = Slot::Number(x); continue; }"
                                 " io::println(v[1]);", suspended),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, items, body, message in cases:
                with self.subTest(case=name):
                    r = self.check_pattern_case(Path(td), name, body, items, "async " if name == "async_loop" else "")
                    self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                    self.assertIn("[E_BORROW]", r.stderr)
                    self.assertIn(message, r.stderr)

            code = self.PATTERN_PRELUDE + (
                "fn main() {\n"
                "    var e: Slot = Slot::Items(mk(41));\n"
                "    let Slot::Items(v) = &e else { return; };\n"
                "    var sum: i32 = 0;\n"
                "    for i in 0..3 { sum = sum + i; continue; }\n"
                "    io::println(v[1]);\n"
                "    for i in 0..2 { e = Slot::Number(i); continue; }\n"
                "    if let Slot::Number(n) = &e { io::println(n + sum); }\n"
                "    var f: Slot = Slot::Items(mk(5));\n"
                "    for i in 0..2 {\n"
                "        match &f { Slot::Items(w) => { io::println(w[1]); f = Slot::Number(9); }"
                " Slot::Number(n) => io::println(n), _ => { } }\n"
                "        continue;\n"
                "    }\n"
                "}\n"
            )
            self.assert_three_engines(self.write_case(Path(td), "loop_ok.sal", code), "42\n4\n6\n9\n")

    def test_break_and_continue_in_a_while_condition(self):
        # A `break` or `continue` in the condition belongs to that `while`, for borrows and for moves.
        changed = "cannot move or change '{}' while it is borrowed"
        view = "let Slot::Items(v) = &e else { return; }; "
        eat = "fn eat(v: Vec<i32>) -> i32 { v[0] }\n"
        cases = [
            ("break_binding", "", "if let Slot::Items(v) = &e { while { if 1 < 2 { e = Slot::Number(1); break; } false } { }"
                                  " io::println(v[1]); }", "E_BORROW", changed.format("e")),
            ("break_plain_let", "struct Values { values: Vec<i32>; }\n",
             "var h = Values { values: mk(41) }; let v = &h.values;"
             " while { if 1 < 2 { h = Values { values: mk(1) }; break; } false } { } io::println(v[1]);",
             "E_BORROW", changed.format("h")),
            ("continue", "", view + "var k = 0; while { k = k + 1; if k == 1 { e = Slot::Number(1); continue; } false } { }"
                             " io::println(v[1]);", "E_BORROW", changed.format("e")),
            ("nested", "", view + "for i in 0..1 { while { if 1 < 2 { e = Slot::Number(1); break; } false } { }"
                           " io::println(v[1]); }", "E_BORROW", changed.format("e")),
            ("always_breaks", "", view + "while { e = Slot::Number(1); break; } { } io::println(v[1]);",
             "E_BORROW", changed.format("e")),
            ("while_let", "", view + "while let 1 = { if 1 < 2 { e = Slot::Number(1); break; } 2 } { } io::println(v[1]);",
             "E_BORROW", changed.format("e")),
            ("moved_then_break", eat, "var i = 0; let v = mk(41); while { if i == 1 { eat(v); break; } i = i + 1; i < 5 } { }"
                                      " io::println(v[1]);", "E_MOVE", "use of moved value 'v'"),
            ("while_let_moved", eat, "var i = 0; let v = mk(41); while let true = { if i == 1 { eat(v); break; }"
                                     " i = i + 1; i < 5 } { } io::println(v[1]);", "E_MOVE", "use of moved value 'v'"),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, items, body, code, message in cases:
                with self.subTest(case=name):
                    r = self.check_pattern_case(Path(td), name, body, items)
                    self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                    self.assertIn(f"[{code}] {message}", r.stderr)

            code = self.PATTERN_PRELUDE + eat + (
                "fn main() {\n"
                "    var e: Slot = Slot::Items(mk(41));\n"
                "    let Slot::Items(v) = &e else { return; };\n"
                "    io::println(v[1]);\n"
                "    while { if 1 < 2 { e = Slot::Number(7); break; } false } { }\n"
                "    if let Slot::Number(n) = &e { io::println(n); }\n"
                "    var i: i32 = 0;\n"
                "    let w = mk(5);\n"
                "    while { if i == 2 { break; } i = i + 1; i < 5 } { }\n"
                "    io::println(w[1]);\n"
                "    io::println(i);\n"
                "    let moved = mk(8);\n"
                "    while { if i == 2 { io::println(eat(moved)); break; } false } { }\n"
                "}\n"
            )
            self.assert_three_engines(self.write_case(Path(td), "condition_ok.sal", code), "42\n7\n6\n2\n8\n")

    def test_owner_changes_outside_pattern_binding_use_three_engines(self):
        code = self.PATTERN_PRELUDE + (
            "fn main() {\n"
            "    var a: Slot = Slot::Number(3);\n"
            "    match &a { Slot::Items(v) => io::println(v[1]), Slot::Number(_) => { a = Slot::Items(mk(5)); } _ => { } }\n"
            "    if let Slot::Items(v) = &a { io::println(v[0]); }\n"
            "    var b: Slot = Slot::Number(3);\n"
            "    if let Slot::Items(v) = &b { io::println(v[1]); } else { b = Slot::Items(mk(5)); }\n"
            "    if let Slot::Items(v) = &b { io::println(v[1]); }\n"
            "    var c: Slot = Slot::Items(mk(41));\n"
            "    var turns: i32 = 0;\n"
            "    while turns < 3 {\n"
            "        turns = turns + 1;\n"
            "        match &c {\n"
            "            Slot::Items(v) => { io::println(v[1]); c = Slot::Number(turns); continue; }\n"
            "            Slot::Number(n) => io::println(n),\n"
            "            _ => { }\n"
            "        }\n"
            "    }\n"
            "    var all: Vec<Slot> = Vec::<Slot>::new();\n"
            "    all.push(Slot::Items(mk(41)));\n"
            "    match &all[0] { Slot::Items(v) => { io::println(v[1]); all[0] = Slot::Number(1); } _ => { } }\n"
            "    io::println(all.len());\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(self.write_case(Path(td), "outside_use.sal", code), "5\n6\n42\n1\n1\n42\n1\n")

    def test_pattern_binding_cannot_live_across_suspension(self):
        code = self.PATTERN_PRELUDE + (
            "async fn tick() -> i32 { 1 }\n"
            "async fn go(h: &Holder) -> i32 {\n"
            "    match &h.slot { Slot::Items(v) => { let n = tick().await; v[1] + n } _ => 0, }\n"
            "}\n"
            "async fn main() { let h = Holder { slot: Slot::Number(1), tag: 1 }; io::println(go(&h).await); }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            r = self.run_salus("check", str(self.write_case(Path(td), "await.sal", code)))
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertIn("[E_BORROW] a borrowed reference cannot live across a suspension", r.stderr)

    def test_pattern_let_over_reference_leaves_owner_intact_three_engines(self):
        code = self.PATTERN_PRELUDE + (
            "fn main() {\n"
            "    var e: Slot = Slot::Items(mk(41));\n"
            "    let Slot::Items(v) = &e else { return; };\n"
            "    io::println(v[1]);\n"
            "    var turns: i32 = 0;\n"
            "    while let Slot::Items(w) = &e {\n"
            "        io::println(w[0]);\n"
            "        turns = turns + 1;\n"
            "        if turns == 2 { e = Slot::Number(7); }\n"
            "    }\n"
            "    if let Slot::Number(n) = &e { io::println(n); }\n"
            "    let name: Name = Name::Text(String::from(\"kim\"));\n"
            "    let Name::Text(s) = &name else { return; };\n"
            "    let again = { s };\n"
            "    io::println(again);\n"
            "    if let Name::Text(u) = &name { io::println(u); }\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(self.write_case(Path(td), "pattern_let.sal", code), "42\n41\n41\n7\nkim\nkim\n")

    def test_pattern_binding_to_array_payload_refers_to_the_owner_three_engines(self):
        # An array payload is stored inline, so the binding must be the address of the owner's field, not of a copy.
        payloads = {
            "boxed_array": ("[Vec<i32>; 1]", "[mk({0})]", "x[0][1]"),
            "nested_array": ("[[Vec<i32>; 1]; 2]", "[[mk({0} + 5)], [mk({0})]]", "x[1][0][1]"),
            "string_array": ("[String; 2]", "[String::from(\"a\"), String::from(\"v{1}\")]", "x[1]"),
            "array_of_tuples": ("[(Vec<i32>, i32); 1]", "[(mk({0}), 4)]", "x[0].0[1]"),
            "array_in_option": ("Option<[Vec<i32>; 1]>", "Some([mk({0})])", "(if let Some(v) = x { v[0][1] } else { 0 })"),
        }
        code = (
            "module m;\n"
            "enum One { A(T), }\n"
            "enum Many { A(T), B(i32, T), C((i32, T)), D(One), N, }\n"
            "fn mk(a: i32) -> Vec<i32> { var v: Vec<i32> = Vec::<i32>::new(); v.push(a); v.push(a + 1); v }\n"
            "fn id(x: &T) -> &T { x }\n"
            "fn seen(x: &T) -> bool { true }\n"
            "fn by_let(h: &One) -> &T { let One::A(a) = &*h; id(a) }\n"
            "fn by_tuple(t: &((i32, T), i32)) -> &T { let ((_, a), _) = &*t; id(a) }\n"
            "fn by_else(h: &Many, d: &T) -> &T { let Many::A(a) = &*h else { return d; }; id(a) }\n"
            "fn by_if(h: &Many, d: &T) -> &T { if let Many::A(a) = h { return id(a); } d }\n"
            "fn by_while(h: &Many, d: &T) -> &T { while let Many::A(a) = &*h { return id(a); } d }\n"
            "fn by_match(h: &Many, d: &T) -> &T {\n"
            "    match h {\n"
            "        Many::C((_, a)) => id(a),\n"
            "        Many::D(One::A(a)) if seen(a) => id(a),\n"
            "        Many::A(a) | Many::B(_, a) => id(a),\n"
            "        _ => id(d),\n"
            "    }\n"
            "}\n"
            "fn churn(x: i32) -> i32 { let a: [i32; 4] = [x, x, x, x]; let v = mk(900); a[3] + v[0] }\n"
            "fn show(x: &T) { io::println(SHOW); }\n"
            "fn main() {\n"
            "    let d: T = NEW9;\n"
            "    let one = One::A(NEW1); let both = ((0, NEW2), 0); let a = Many::A(NEW3);\n"
            "    let b = Many::B(0, NEW4); let c = Many::C((0, NEW5)); let e = Many::D(One::A(NEW6)); let n = Many::N;\n"
            "    let r1 = by_let(&one); let r2 = by_tuple(&both); let r3 = by_else(&a, &d); let r4 = by_if(&a, &d);\n"
            "    let r5 = by_while(&a, &d); let r6 = by_match(&b, &d); let r7 = by_match(&c, &d);\n"
            "    let r8 = by_match(&e, &d); let r9 = by_match(&n, &d);\n"
            "    io::println(churn(1));\n"
            "    show(r1); show(r2); show(r3); show(r4); show(r5); show(r6); show(r7); show(r8); show(r9);\n"
            "}\n"
        )
        order = (1, 2, 3, 3, 3, 4, 5, 6, 9)
        with tempfile.TemporaryDirectory() as td:
            for name, (payload, build, shown) in payloads.items():
                text = code.replace("SHOW", shown)
                for n in range(1, 10):
                    text = text.replace(f"NEW{n}", build.format(n * 10, n * 10 + 1))
                text = re.sub(r"\bT\b", lambda _: payload, text)
                prefix = "v" if name == "string_array" else ""
                expected = "901\n" + "".join(f"{prefix}{n * 10 + 1}\n" for n in order)
                with self.subTest(payload=name):
                    self.assert_three_engines(self.write_case(Path(td), f"{name}.sal", text), expected)

    def test_pattern_binding_to_cell_slot_refers_to_the_owner_three_engines(self):
        code = (
            "module m;\n"
            "enum E { A(Cell<i32>), B(i32, Cell<i32>), C((Cell<i32>, i32)), N, }\n"
            "fn bump(c: &Cell<i32>) -> i32 { c.set(c.get() + 1); c.get() }\n"
            "fn step(e: &E) -> i32 {\n"
            "    match e {\n"
            "        E::A(c) if bump(c) > 100 => 0,\n"
            "        E::A(c) | E::B(_, c) => bump(c),\n"
            "        E::C((c, n)) => bump(c) + n,\n"
            "        E::N => -1,\n"
            "    }\n"
            "}\n"
            "fn main() {\n"
            "    let t = ((Cell::new(7), 1), Cell::new(\"a\"));\n"
            "    let ((c, n), s) = &t;\n"
            "    c.set(c.get() + n); s.set(\"b\");\n"
            "    let ((d, _), u) = &t;\n"
            "    io::println(d.get()); io::println(u.get());\n"
            "    let a = E::A(Cell::new(10)); let b = E::B(0, Cell::new(20)); let p = E::C((Cell::new(30), 5));\n"
            "    io::println(step(&a)); io::println(step(&a));\n"
            "    io::println(step(&b)); io::println(step(&b));\n"
            "    io::println(step(&p)); io::println(step(&p));\n"
            "}\n"
        )
        # The guard of `E::A` adds one more step to each call.
        with tempfile.TemporaryDirectory() as td:
            self.assert_three_engines(self.write_case(Path(td), "cell_slot.sal", code), "8\nb\n12\n14\n21\n22\n36\n37\n")

    def test_cell_slot_binding_leaves_class_c_values_off_the_heap(self):
        # A tuple, Option or Result with a Cell slot has the same MIR shape as one with a plain slot.
        # A forced heap layout for that shape would be E_PROFILE in the Class C module.
        rebind = "{0}; if let {1} = &o {{ c.set(c.get() + 1); }} if let {1} = &o {{ io::println(c.get()); }}"
        cases = {
            "tuple": (rebind.format("let o = (Cell::new(7), 1)", "(c, _)"),
                      "let t = (a, 1); let (x, y) = &t; x + y"),
            "option": (rebind.format("let o: Option<Cell<i32>> = Some(Cell::new(7))", "Some(c)"),
                       "let p: Option<i32> = Some(a); match p { Some(v) => v + 1, None => 0, }"),
            "result": (rebind.format("let o: Result<Cell<i32>, high::Bad> = Ok(Cell::new(7))", "Ok(c)"),
                       "let p: Result<i32, Bad> = Ok(a); match p { Ok(v) => v + 1, Err(e) => e.code, }"),
            "cell_in_class_c": ("io::println(high::hold(Cell::new(7)));", "a + 1"),
        }
        with tempfile.TemporaryDirectory() as td:
            for name, (body, plain) in cases.items():
                with self.subTest(case=name):
                    (Path(td) / name).mkdir()
                    self.write_case(Path(td) / name, "high.sal", (
                        "#![safety_class(C)]\nmodule high;\n"
                        "export struct Bad { code: i32; }\n"
                        "#[req(\"REQ-1\")]\n"
                        f"export fn plain(a: i32) -> i32 {{ {plain} }}\n"
                        "#[req(\"REQ-2\")]\n"
                        "export fn hold(c: Cell<i32>) -> i32 { let t = (c, 7); let (d, n) = &t; n + 1 }\n"
                    ))
                    main = self.write_case(Path(td) / name, "main.sal", (
                        f"module main;\nimport high;\nfn main() {{ {body} io::println(high::plain(5)); }}\n"
                    ))
                    self.assert_three_engines(main, "8\n6\n")
                    binary = Path(td) / name / "release"
                    built = self.run_salus("build", "--release", "-o", str(binary), str(main))
                    self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
                    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
                    self.assertEqual((ran.returncode, ran.stdout), (0, "8\n6\n"))

    def test_or_pattern_borrow_does_not_depend_on_the_order_of_alternatives(self):
        items = (
            "enum Msg { Fixed(str), Built(String), Pair((i32, String)), }\n"
            "async fn tick() -> i32 { 1 }\n"
        )
        changed = "cannot move or change 'm' while it is borrowed"
        heads = {
            "match": "match &m {{ {0} => {{ {1} }} _ => {{ }} }}",
            "if_let": "if let {0} = &m {{ {1} }}",
            "let_else": "let {0} = &m else {{ return; }}; {1}",
            "while_let": "while let {0} = &m {{ {1} break; }}",
        }
        uses = {
            "owner_replaced": ("m = Msg::Fixed(\"x\"); io::println(s);", changed),
            "suspended": ("let n = tick().await; io::println(s);", "a borrowed reference cannot live across a suspension"),
        }
        pairs = (("Msg::Fixed(s)", "Msg::Built(s)"), ("Msg::Fixed(s)", "Msg::Pair((_, s))"))
        start = "var m: Msg = Msg::Built(String::from(\"a\")); "
        with tempfile.TemporaryDirectory() as td:
            for form, head in heads.items():
                for use, (body, message) in uses.items():
                    for pair in pairs:
                        for order in (pair, pair[::-1]):
                            with self.subTest(form=form, use=use, order=order):
                                text = start + head.format(" | ".join(order), body)
                                r = self.check_pattern_case(Path(td), "order", text, items, "async ")
                                self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                                self.assertIn(f"[E_BORROW] {message}", r.stderr)
            for order in (pairs[0], pairs[0][::-1]):
                with self.subTest(form="var", order=order):
                    r = self.check_pattern_case(Path(td), "var", start + f"var {' | '.join(order)} = &m else {{ return; }};"
                                                " io::println(s);", items)
                    self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                    self.assertIn("[E_BORROW] a local reference binding must be declared with `let`", r.stderr)

    def test_rebound_string_view_keeps_the_original_owner_borrowed(self):
        items = "async fn tick() -> i32 { 1 }\nfn same(s: &str) -> &str { s }\n"
        rebind = {
            "plain_let": "let c = s; {0}",
            "let_else": "let c = s else {{ return; }}; {0}",
            "alternatives": "let c | c = s; {0}",
            "if_let": "if let c = s {{ {0} }}",
            "while_let": "while let c = s {{ {0} break; }}",
            "match": "match s {{ \"q\" => {{ }} c => {{ {0} }} }}",
            "chain": "let a = s else {{ return; }}; let b | b = a; if let c = b {{ {0} }}",
            "call": "let c = same(s) else {{ return; }}; {0}",
            "branch": "let c = (if 1 < 2 {{ s }} else {{ s }}) else {{ return; }}; {0}",
        }
        uses = {
            "owner_replaced": ("t = Name::Empty; io::println(c);", "cannot move or change 't' while it is borrowed"),
            "suspended": ("let n = tick().await; io::println(c);", "a borrowed reference cannot live across a suspension"),
            "last_use": ("io::println(c); t = Name::Empty; let n = tick().await;", None),
        }
        start = "var t: Name = Name::Text(String::from(\"a\")); let Name::Text(s) = &t else { return; }; "
        with tempfile.TemporaryDirectory() as td:
            for form, pattern in rebind.items():
                for use, (body, message) in uses.items():
                    with self.subTest(form=form, use=use):
                        r = self.check_pattern_case(Path(td), "rebind", start + pattern.format(body), items, "async ")
                        if message is None:
                            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                            continue
                        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                        self.assertIn(f"[E_BORROW] {message}", r.stderr)

    def test_tuple_pattern_through_exclusive_reference_borrows_one_slot(self):
        heads = {
            "match": "match r {{ ((v, _), _) => {{ {0} io::println(v[1]); }} }}",
            "let": "let ((v, _), _) = &*r; {0} io::println(v[1]);",
            "plain_let": "let v = &r.0.0; {0} io::println(v[1]);",
        }
        changes = (("r.1 = 5;", None), ("r.0.1 = 5;", None), ("r.0.0 = mk(5);", "r.0.0"), ("r.0 = (mk(5), 1);", "r.0"),
                   ("*r = ((mk(5), 1), 1);", "r"))
        start = "var t: ((Vec<i32>, i32), i32) = ((mk(1), 2), 3); let r = &mut t; "
        with tempfile.TemporaryDirectory() as td:
            for form, head in heads.items():
                for change, place in changes:
                    with self.subTest(form=form, change=change):
                        r = self.check_pattern_case(Path(td), "slot", start + head.format(change))
                        if place is None:
                            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                            continue
                        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
                        self.assertIn(f"[E_BORROW] cannot move or change '{place}' while it is borrowed", r.stderr)

    def test_prompt_rejects_reference_bindings_from_patterns(self):
        cells = "let t = (Vec::<i32>::new(), 2)\nlet (a, b) = &t\nt.0.len()\n"
        for engine in ("ast", "mir"):
            with self.subTest(engine=engine):
                r = subprocess.run([str(SALUS), "repl", "--engine", engine], input=cells, capture_output=True,
                                   text=True, timeout=60)
                self.assertIn("[E_BORROW]", r.stdout + r.stderr)
                self.assertNotIn("unexpected type", r.stdout + r.stderr)
                self.assertIn("\n0\n", r.stdout + "\n")


if __name__ == "__main__":
    unittest.main()
