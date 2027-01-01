#!/usr/bin/env python3
"""Regression tests for #18 (task supervisor) and #103 (dev:: API boundary)."""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler" / "prototype" / "build" / "salus"


def run_three_engines(code: str, name: str = "case.sal") -> dict[str, subprocess.CompletedProcess]:
    results = {}
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / name
        src.write_text(code, encoding="utf-8")
        results["check"] = subprocess.run([str(SALUS), "check", str(src)], capture_output=True, text=True)
        results["ast"] = subprocess.run([str(SALUS), "run", "--engine", "ast", str(src)], capture_output=True, text=True)
        results["mir"] = subprocess.run([str(SALUS), "run", "--engine", "mir", str(src)], capture_output=True, text=True)
        out_bin = Path(td) / "prog"
        build = subprocess.run([str(SALUS), "build", "-o", str(out_bin), str(src)], capture_output=True, text=True)
        results["build"] = build
        if build.returncode == 0 and out_bin.exists():
            results["native"] = subprocess.run([str(out_bin)], capture_output=True, text=True)
    return results


class SupervisorAndDevTests(unittest.TestCase):
    def test_supervisor_notify_before_unwind_and_single_drop(self):
        code = """module sup_order;

struct PumpGuard {
    id: i32;
    ~PumpGuard() {
        io::println(f"drop-{self.id}");
    }
}

fn on_fail(attempt: i32) {
    io::println(f"notify-{attempt}");
}

async fn failing_child() {
    let guard = PumpGuard { id: 1 };
    io::println("child-start");
    assert(false);
}

async fn main() {
    let ok = task::supervise(0, 10, failing_child(), on_fail).await;
    io::println(f"ok={ok}");
}
"""
        res = run_three_engines(code, "sup_order.sal")
        expected = "child-start\nnotify-1\ndrop-1\nok=false\n"
        self.assertEqual(res["check"].returncode, 0, res["check"].stderr)
        for eng in ("ast", "mir", "native"):
            self.assertEqual(res[eng].returncode, 0, f"{eng}: {res[eng].stderr}")
            self.assertEqual(res[eng].stdout, expected, f"{eng} output mismatch")

    def test_supervisor_restart_within_limit_and_escalation_with_virtual_clock(self):
        code = """module sup_window;

fn on_fail(attempt: i32) {
    io::println(f"fail-{attempt}@{time::now()}");
}

async fn flaky_recover(counter: AtomicI32) {
    let n = counter.load() + 1;
    counter.store(n);
    io::println(f"try-{n}@{time::now()}");
    if n < 3 {
        assert(false);
    }
    io::println("recovered");
}

async fn always_fail(counter: AtomicI32) {
    let n = counter.load() + 1;
    counter.store(n);
    time::sleep_until(time::now() + 2).await;
    assert(false);
}

async fn spaced_failures(counter: AtomicI32) {
    let n = counter.load() + 1;
    counter.store(n);
    time::sleep_until(time::now() + 15).await;
    if n < 3 {
        assert(false);
    }
    io::println("spaced-ok");
}

async fn main() {
    let c1 = AtomicI32::new(0);
    let r1 = task::supervise(2, 10, flaky_recover(c1), on_fail).await;
    io::println(f"r1={r1}");

    let c2 = AtomicI32::new(0);
    let r2 = task::supervise(2, 10, always_fail(c2), on_fail).await;
    io::println(f"r2={r2}");

    let c3 = AtomicI32::new(0);
    let r3 = task::supervise(1, 10, spaced_failures(c3), on_fail).await;
    io::println(f"r3={r3}");
}
"""
        res = run_three_engines(code, "sup_window.sal")
        self.assertEqual(res["check"].returncode, 0, res["check"].stderr)
        expected = (
            "try-1@0\nfail-1@0\n"
            "try-2@0\nfail-2@0\n"
            "try-3@0\nrecovered\nr1=true\n"
            "fail-1@2\nfail-2@4\nfail-3@6\nr2=false\n"
            "fail-1@21\nfail-2@36\nspaced-ok\nr3=true\n"
        )
        for eng in ("ast", "mir", "native"):
            self.assertEqual(res[eng].returncode, 0, f"{eng}: {res[eng].stderr}")
            self.assertEqual(res[eng].stdout, expected, f"{eng} mismatch")

    def test_supervisor_deterministic_record_and_replay(self):
        code = """module sup_replay;

fn on_fail(attempt: i32) {
    io::println(f"notify-{attempt}@{time::now()}");
}

async fn child(counter: AtomicI32) {
    let n = counter.load() + 1;
    counter.store(n);
    time::sleep_until(time::now() + 3).await;
    if n < 2 {
        assert(false);
    }
    io::println(f"done@{time::now()}");
}

async fn main() {
    let c = AtomicI32::new(0);
    let ok = task::supervise(2, 10, child(c), on_fail).await;
    io::println(f"ok={ok}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "sup_replay.sal"
            rec = Path(td) / "sup.salrec"
            src.write_text(code, encoding="utf-8")
            env = {**os.environ, "HOME": td, "XDG_STATE_HOME": td}
            run = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", "--record", str(rec), str(src)],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(run.returncode, 0, run.stderr)
            rep = subprocess.run(
                [str(SALUS), "replay", str(rec), "--engine", "mir"],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(rep.returncode, 0, rep.stderr)
            self.assertEqual(rep.stdout, run.stdout)
            self.assertEqual(rep.stdout, "notify-1@3\ndone@6\nok=true\n")

    def test_dev_api_rejected_in_product_module(self):
        for call in ('dev::breakpoint_if(true);', 'dev::trace("probe");'):
            code = f"""module pump.control;
fn main() {{
    {call}
}}
"""
            res = run_three_engines(code, "prod.sal")
            self.assertEqual(res["check"].returncode, 1)
            self.assertIn("[E_PROFILE]", res["check"].stderr)

    def test_dev_api_allowed_in_test_and_dev_module_with_side_effect_parity(self):
        code = """module pump.tests;

fn side_cond() -> bool {
    io::println("eval-cond");
    true
}

fn side_msg() -> str {
    io::println("eval-msg");
    "trace-msg"
}

fn main() {
    dev::breakpoint_if(side_cond());
    dev::trace(side_msg());
    io::println("after");
}
"""
        res = run_three_engines(code, "dev_ok.sal")
        expected = "eval-cond\neval-msg\nafter\n"
        self.assertEqual(res["check"].returncode, 0, res["check"].stderr)
        for eng in ("ast", "mir", "native"):
            self.assertEqual(res[eng].returncode, 0, f"{eng}: {res[eng].stderr}")
            self.assertEqual(res[eng].stdout, expected, f"{eng} side-effect mismatch")

    def test_dev_api_allowed_inside_test_attribute_in_product_module(self):
        code = """module pump.control;

#[test]
fn check_slices() {
    dev::breakpoint_if(1 < 2);
    dev::trace("slice check");
    assert(true);
}

fn main() {
    io::println("prod");
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "prod_test.sal"
            src.write_text(code, encoding="utf-8")
            r = subprocess.run([str(SALUS), "test", str(src)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr + r.stdout)

    def test_supervise_on_failure_parity_i64_u64_shift_and_bounded_loop(self):
        cases = [
            (
                "i64_overflow",
                "fn max_i64() -> i64 { let x: i64 = 9223372036854775807; x }\n"
                "fn one_i64() -> i64 { let x: i64 = 1; x }\n"
                "async fn child() { let _x = max_i64() + one_i64(); }\n",
            ),
            (
                "i64_div_zero",
                "fn ten_i64() -> i64 { let x: i64 = 10; x }\n"
                "fn zero_i64() -> i64 { let x: i64 = 0; x }\n"
                "async fn child() { let _x = ten_i64() / zero_i64(); }\n",
            ),
            (
                "u64_underflow",
                "fn zero_u64() -> u64 { let x: u64 = 0; x }\n"
                "fn one_u64() -> u64 { let x: u64 = 1; x }\n"
                "async fn child() { let _x = zero_u64() - one_u64(); }\n",
            ),
            (
                "u64_div_zero",
                "fn ten_u64() -> u64 { let x: u64 = 10; x }\n"
                "fn zero_u64() -> u64 { let x: u64 = 0; x }\n"
                "async fn child() { let _x = ten_u64() / zero_u64(); }\n",
            ),
            (
                "shift_overflow",
                "fn one_u32() -> u32 { let x: u32 = 1; x }\n"
                "fn shift_bad() -> u32 { let x: u32 = 40; x }\n"
                "async fn child() { let _x = one_u32() << shift_bad(); }\n",
            ),
            (
                "bounded_loop",
                "async fn child() {\n"
                "    #[bounded(2)]\n"
                "    while true {}\n"
                "}\n",
            ),
        ]
        for label, body in cases:
            with self.subTest(case=label):
                code = f"""module sup_{label};
fn on_fail(attempt: i32) {{
    io::println(f"notify-{{attempt}}");
}}
{body}
async fn main() {{
    let ok = task::supervise(0, 10, child(), on_fail).await;
    io::println(f"ok={{ok}}");
}}
"""
                res = run_three_engines(code, f"sup_{label}.sal")
                self.assertEqual(res["check"].returncode, 0, f"{label} check: {res['check'].stderr}")
                expected = "notify-1\nok=false\n"
                for eng in ("ast", "mir", "native"):
                    self.assertEqual(res[eng].returncode, 0, f"{label} {eng}: {res[eng].stderr}")
                    self.assertEqual(res[eng].stdout, expected, f"{label} {eng} mismatch")

    def test_test_only_attribute_and_release_stripping(self):
        # 1. Valid #[test_only] usages: fn, struct (+derive Clone, methods, ~T()), enum, type, const, struct method;
        # allowed in #[test], other #[test_only], module dev.*, and dev::* inside #[test_only].
        ok_code = """module demo_test_only_ok;

#[test_only]
const TEST_LIMIT: i32 = 42;

#[test_only]
type CountAlias = i32;

#[test_only]
enum MockStatus { Ready, Failed(i32) }

#[test_only]
#[derive(Clone)]
struct MockBuf {
    export id: i32;

    fn make(id: i32) -> MockBuf {
        MockBuf { id: id }
    }

    fn read_id(&self) -> CountAlias {
        self.id + TEST_LIMIT
    }

    ~MockBuf() {
        trace::audit("MOCK_BUF_DROP_SENTINEL");
    }
}

struct LiveThing {
    export v: i32;

    #[test_only]
    fn inspect_for_test(&self) -> i32 {
        self.v + TEST_LIMIT
    }
}

#[test_only]
fn helper_fn(x: CountAlias) -> i32 {
    dev::trace(f"TEST_ONLY_FN_SENTINEL:{x}");
    dev::breakpoint_if(x > 0);
    let b = MockBuf::make(x);
    let b2 = b.clone();
    match MockStatus::Failed(b2.read_id()) {
        MockStatus::Ready => 0,
        MockStatus::Failed(n) => n + b.id,
    }
}

#[test]
fn verify_test_only_items() {
    dev::trace("TEST_ENTRY_SENTINEL");
    let t = LiveThing { v: 5 };
    let got_h = helper_fn(3);
    let got_m = t.inspect_for_test();
    assert(got_h == 48);
    assert(got_m == 47);
}

fn main() {
    let t = LiveThing { v: 1 };
    io::println(t.v);
}
"""
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            src = tdp / "ok.sal"
            src.write_text(ok_code, encoding="utf-8")
            chk = subprocess.run([str(SALUS), "check", str(src)], capture_output=True, text=True)
            self.assertEqual(chk.returncode, 0, chk.stderr)
            tst = subprocess.run([str(SALUS), "test", "--engines=both", str(src)], capture_output=True, text=True)
            self.assertEqual(tst.returncode, 0, tst.stdout + tst.stderr)

            # REPL permits calling #[test_only] functions and referencing #[test_only] constants.
            repl = subprocess.run(
                [str(SALUS), "repl", str(src)],
                input="TEST_LIMIT\nhelper_fn(2)\n:quit\n",
                capture_output=True,
                text=True,
            )
            self.assertEqual(repl.returncode, 0, repl.stderr)
            self.assertIn("42", repl.stdout)
            self.assertIn("46", repl.stdout)

            # Non-release emit-llvm retains test/test_only literals; --release build runs cleanly and omits them.
            ir_dbg = subprocess.run([str(SALUS), "emit-llvm", str(src)], capture_output=True, text=True)
            self.assertEqual(ir_dbg.returncode, 0, ir_dbg.stderr)
            self.assertIn("MOCK_BUF_DROP_SENTINEL", ir_dbg.stdout)
            self.assertIn("TEST_ONLY_FN_SENTINEL", ir_dbg.stdout)
            self.assertIn("TEST_ENTRY_SENTINEL", ir_dbg.stdout)

            rel_bin = tdp / "rel_ok"
            bld = subprocess.run([str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            rel_bytes = rel_bin.read_bytes()
            for absent in (b"MOCK_BUF_DROP_SENTINEL", b"TEST_ONLY_FN_SENTINEL", b"TEST_ENTRY_SENTINEL"):
                self.assertNotIn(absent, rel_bytes)
            run_rel = subprocess.run([str(rel_bin)], capture_output=True, text=True)
            self.assertEqual(run_rel.returncode, 0, run_rel.stderr)
            self.assertEqual(run_rel.stdout, "1\n")

        # 2. Non-test closures in `module dev.*` are NOT marked test_only (preserved in --release), and dev module can use #[test_only].
        dev_mod_code = """module dev.helpers;

#[test_only]
fn test_only_secret() -> i32 {
    dev::trace("DEV_MOD_SECRET_SENTINEL");
    77
}

#[test]
fn dev_test() {
    let x = test_only_secret();
    assert(x == 77);
}

fn main() {
    let f = |n: i32| -> i32 { n + 10 };
    let v = f(5);
    io::println(v);
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "dev_mod.sal"
            src.write_text(dev_mod_code, encoding="utf-8")
            ir_dev = subprocess.run([str(SALUS), "emit-llvm", str(src)], capture_output=True, text=True)
            self.assertEqual(ir_dev.returncode, 0, ir_dev.stderr)
            self.assertIn("DEV_MOD_SECRET_SENTINEL", ir_dev.stdout)
            rel_bin = Path(td) / "dev_rel"
            bld = subprocess.run([str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            self.assertNotIn(b"DEV_MOD_SECRET_SENTINEL", rel_bin.read_bytes())
            run_rel = subprocess.run([str(rel_bin)], capture_output=True, text=True)
            self.assertEqual(run_rel.returncode, 0, run_rel.stderr)
            self.assertEqual(run_rel.stdout, "15\n")

        # 3. Product code using any #[test_only] item or #[test_only] on main/invalid positions must fail.
        bad_cases = [
            ("product_fn", "#[test_only] fn h() -> i32 { 1 }\nfn main() { let _ = h(); }\n", "E_PROFILE"),
            ("product_const", "#[test_only] const C: i32 = 1;\nfn main() { let _ = C; }\n", "E_PROFILE"),
            ("product_struct", "#[test_only] struct S { x: i32; }\nfn main() { let _ = S { x: 1 }; }\n", "E_PROFILE"),
            ("product_enum", "#[test_only] enum E { A }\nfn main() { let _ = E::A; }\n", "E_PROFILE"),
            ("product_alias", "#[test_only] type A = i32;\nfn main() { let _: A = 1; }\n", "E_PROFILE"),
            ("product_method", "struct S { x: i32; #[test_only] fn m(&self) -> i32 { self.x } }\nfn main() { let s = S { x: 1 }; let _ = s.m(); }\n", "E_PROFILE"),
            ("main_test_only", "#[test_only] fn main() {}\n", "E_PROFILE"),
            ("dup_attr", "#[test_only] #[test_only] fn h() {}\nfn main() {}\n", "E_SYNTAX"),
            ("combo_test", "#[test] #[test_only] fn h() {}\nfn main() {}\n", "E_SYNTAX"),
            ("combo_req", "#[test_only] #[req(\"R-1\")] fn h() {}\nfn main() {}\n", "E_SYNTAX"),
            ("on_concept", "#[test_only] concept C { fn m(&self); }\nfn main() {}\n", "E_SYNTAX"),
            ("on_impl", "struct S { x: i32; }\nconcept C { fn m(&self); }\n#[test_only] impl C for S { fn m(&self) {} }\nfn main() {}\n", "E_SYNTAX"),
            ("on_dtor", "struct S { x: i32; #[test_only] ~S() {} }\nfn main() {}\n", "E_SYNTAX"),
            ("on_field", "struct S { #[test_only] x: i32; }\nfn main() {}\n", "E_SYNTAX"),
        ]
        with tempfile.TemporaryDirectory() as td:
            for idx, (label, body, want_code) in enumerate(bad_cases):
                with self.subTest(bad=label):
                    p = Path(td) / f"bad_{idx}.sal"
                    p.write_text(f"module bad_{idx};\n{body}", encoding="utf-8")
                    res = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True)
                    self.assertNotEqual(res.returncode, 0, f"{label} unexpectedly passed")
                    self.assertIn(want_code, res.stderr, f"{label} stderr: {res.stderr}")

        # 4. Traceability & Class C exempt #[test_only] exported items.
        class_c_code = """#![safety_class(C)]
module class_c_test_only;

#[test_only]
export struct DebugSample {
    raw: f64;
}

#[test_only]
export async fn test_helper(v: f64) -> f64 {
    v
}

#[req("REQ-C-1")]
export fn safe_op() -> i32 { 1 }

#[test]
#[verifies("REQ-C-1")]
fn verify_safe_op() {
    let v = safe_op();
    assert(v == 1);
}

fn main() {
    let _ = safe_op();
}
"""
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "cls_c.sal"
            p.write_text(class_c_code, encoding="utf-8")
            chk = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True)
            self.assertEqual(chk.returncode, 0, chk.stderr)
            trc = subprocess.run([str(SALUS), "trace", str(p)], capture_output=True, text=True)
            self.assertEqual(trc.returncode, 0, trc.stdout + trc.stderr)

    def test_general_type_aliases_three_engines_and_errors(self):
        code = """module alias_demo;

type Second = Pair;
type First = Second;
type DoseMg = f64[mg];
type HrAlias = HeartRate;
type HeartRate = i32 in 30..=220;
type StatusAlias = Status;
type LpsAlias = SiteMarker;

struct SiteMarker;

struct Pair {
    export a: i32;
    export b: i32;

    fn sum(&self) -> i32 { self.a + self.b }
    fn make(a: i32, b: i32) -> Pair { Pair { a: a, b: b } }
}

enum Status { Ready(i32), Idle }

concept Scorable {
    fn score(&self) -> i32;
}

impl Scorable for First {
    fn score(&self) -> i32 { self.sum() * 2 }
}

fn main() {
    type LocalInt = i32;
    type LocalPair = First;
    let p: LocalPair = First { a: 3, b: 4 };
    let q: Second = Second::make(1, 2);
    let dose: DoseMg = 5.0[mg];
    let hr: HrAlias = HrAlias::of(75);
    let pt: Point3<LpsAlias> = Point3::<LpsAlias>::new(1.0[mm], 2.0[mm], 3.0[mm]);
    let st = StatusAlias::Ready(9);
    let code_val: LocalInt = match st {
        StatusAlias::Ready(v) => v,
        StatusAlias::Idle => 0,
    };
    io::println(f"{p.score()}|{q.sum()}|{dose}|{hr}|{code_val}|{pt}");
}
"""
        res = run_three_engines(code, "alias_demo.sal")
        self.assertEqual(res["check"].returncode, 0, res["check"].stderr)
        expected = "14|3|5 mg|75|9|Point3<alias_demo::SiteMarker>(1 mm, 2 mm, 3 mm)\n"
        for eng in ("ast", "mir", "native"):
            self.assertEqual(res[eng].returncode, 0, f"{eng}: {res[eng].stderr}")
            self.assertEqual(res[eng].stdout, expected, f"{eng} mismatch")

        # Cycle detection and export visibility check
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            cyc = tdp / "cyc.sal"
            cyc.write_text("module cyc;\ntype A = B;\ntype B = A;\nfn main() {}\n", encoding="utf-8")
            cyc_res = subprocess.run([str(SALUS), "check", str(cyc)], capture_output=True, text=True)
            self.assertNotEqual(cyc_res.returncode, 0)
            self.assertIn("E_TYPE", cyc_res.stderr)
            self.assertIn("cyclic type alias", cyc_res.stderr)

            (tdp / "priv_mod.sal").write_text(
                "module priv_mod;\nstruct Secret { x: i32; }\nexport type BadExport = Secret;\nfn helper() -> i32 { 0 }\n",
                encoding="utf-8",
            )
            priv_res = subprocess.run(
                [str(SALUS), "check", "--library", str(tdp / "priv_mod.sal")], capture_output=True, text=True
            )
            self.assertNotEqual(priv_res.returncode, 0)
            self.assertIn("E_MODULE_PRIVATE", priv_res.stderr)

            (tdp / "pub_src.sal").write_text(
                "module pub_src;\nexport struct Visible { export x: i32; }\nexport type VisAlias = Visible;\n",
                encoding="utf-8",
            )
            (tdp / "pub_use.sal").write_text(
                "module pub_use;\nimport pub_src;\nfn main() { let v: pub_src::VisAlias = pub_src::VisAlias { x: 7 }; io::println(v.x); }\n",
                encoding="utf-8",
            )
            use_res = subprocess.run([str(SALUS), "run", str(tdp / "pub_use.sal")], capture_output=True, text=True)
            self.assertEqual(use_res.returncode, 0, use_res.stderr)
            self.assertEqual(use_res.stdout, "7\n")

    def test_release_build_sync_and_async_hardening(self):
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            sync_src = tdp / "sync_rel.sal"
            sync_bin = tdp / "sync_rel"
            sync_src.write_text(
                "module rel.sync;\n"
                "fn main() {\n"
                "    io::println(\"SYNC_REL_OK\");\n"
                "}\n",
                encoding="utf-8",
            )
            bld_sync = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(sync_bin), str(sync_src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_sync.returncode, 0, bld_sync.stdout + bld_sync.stderr)
            run_sync = subprocess.run([str(sync_bin)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run_sync.returncode, 0, run_sync.stderr)
            self.assertEqual(run_sync.stdout, "SYNC_REL_OK\n")

            async_src = tdp / "async_rel.sal"
            async_bin = tdp / "async_rel"
            async_src.write_text(
                "module rel.async_app;\n"
                "async fn worker() -> i32 {\n"
                "    time::sleep_until(time::now() + 1).await;\n"
                "    21\n"
                "}\n"
                "async fn main() {\n"
                "    let v = worker().await;\n"
                "    io::println(f\"ASYNC_REL_OK:{v * 2}\");\n"
                "}\n",
                encoding="utf-8",
            )
            bld_async = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(async_bin), str(async_src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_async.returncode, 0, bld_async.stdout + bld_async.stderr)
            run_async = subprocess.run([str(async_bin)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run_async.returncode, 0, run_async.stderr)
            self.assertEqual(run_async.stdout, "ASYNC_REL_OK:42\n")

    def test_spawn_and_supervise_reject_non_arc_non_send_handles(self):
        reject_cases = [
            (
                "spawn_raw_ptr",
                "module ns_ptr;\n"
                "async fn w(_p: *const i32) {}\n"
                "async fn run_it(p: *const i32) {\n"
                "    task::scope(async |s| { s.spawn(w(p)); }).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "spawn_channel_raw_ptr",
                "module ns_ch_ptr;\n"
                "async fn w(_ch: Channel<*mut i32>) {}\n"
                "async fn run_it(ch: Channel<*mut i32>) {\n"
                "    task::scope(async |s| { s.spawn(w(ch)); }).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "supervise_raw_ptr",
                "module ns_sup_ptr;\n"
                "fn on_fail(_attempt: i32) {}\n"
                "async fn child(_p: *mut i32) {}\n"
                "async fn run_it(p: *mut i32) {\n"
                "    let _ = task::supervise(1, 10, child(p), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "supervise_channel_raw_ptr",
                "module ns_sup_ch_ptr;\n"
                "fn on_fail(_attempt: i32) {}\n"
                "async fn child(_ch: Channel<*const i32>) {}\n"
                "async fn run_it(ch: Channel<*const i32>) {\n"
                "    let _ = task::supervise(1, 10, child(ch), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "spawn_arc_struct_raw_ptr",
                "module ns_arc_struct_ptr;\n"
                "struct PtrBox { p: *mut i32; }\n"
                "async fn w(_b: Arc<PtrBox>) {}\n"
                "async fn run_it(b: Arc<PtrBox>) {\n"
                "    task::scope(async |s| { s.spawn(w(b)); }).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "supervise_channel_option_raw_ptr",
                "module ns_sup_ch_opt_ptr;\n"
                "fn on_fail(_attempt: i32) {}\n"
                "async fn child(_ch: Channel<Option<*mut i32>>) {}\n"
                "async fn run_it(ch: Channel<Option<*mut i32>>) {\n"
                "    let _ = task::supervise(1, 10, child(ch), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "supervise_array_raw_ptr",
                "module ns_sup_arr_ptr;\n"
                "fn on_fail(_attempt: i32) {}\n"
                "async fn child(_arr: [*mut i32; 2]) {}\n"
                "async fn run_it(arr: [*mut i32; 2]) {\n"
                "    let _ = task::supervise(1, 10, child(arr), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
            (
                "supervise_borrowed_str",
                "module ns_sup_ref_str;\n"
                "fn on_fail(_attempt: i32) {}\n"
                "async fn child(_s: &str) {}\n"
                "async fn run_it() {\n"
                "    let _ = task::supervise(1, 10, child(\"lit\"), on_fail).await;\n"
                "}\n"
                "fn main() {}\n",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            for label, code in reject_cases:
                with self.subTest(case=label):
                    p = tdp / f"{label}.sal"
                    p.write_text(code, encoding="utf-8")
                    res = subprocess.run([str(SALUS), "check", str(p)], capture_output=True, text=True, timeout=30)
                    self.assertNotEqual(res.returncode, 0, label)
                    self.assertIn("E_TYPE", res.stderr, f"{label}: {res.stderr}")
                    self.assertIn("non-Send", res.stderr, f"{label}: {res.stderr}")
                    if label.endswith("borrowed_str"):
                        self.assertIn("&str", res.stderr, f"{label}: {res.stderr}")

            # CL-15: outer/literal &str is permitted in same-thread task::scope s.spawn,
            # while scope-local &str escapes are rejected with E_BORROW.
            p_lit = tdp / "spawn_borrowed_str_lit_ok.sal"
            p_lit.write_text(
                "module cl15_spawn_ref_str_ok;\n"
                "async fn w(_s: &str) {}\n"
                "async fn run_it() {\n"
                "    task::scope(async |s| { s.spawn(w(\"lit\")); }).await;\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            res_lit = subprocess.run([str(SALUS), "check", str(p_lit)], capture_output=True, text=True, timeout=30)
            self.assertEqual(res_lit.returncode, 0, res_lit.stderr)

            p_loc = tdp / "spawn_borrowed_str_local_reject.sal"
            p_loc.write_text(
                "module cl15_spawn_ref_str_local_reject;\n"
                "async fn w(_s: &str) {}\n"
                "async fn run_it() {\n"
                "    task::scope(async |s| {\n"
                "        let local = String::from(\"lit\");\n"
                "        s.spawn(w(&local));\n"
                "    }).await;\n"
                "}\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            res_loc = subprocess.run([str(SALUS), "check", str(p_loc)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(res_loc.returncode, 0, res_loc.stderr)
            self.assertIn("[E_BORROW]", res_loc.stderr, res_loc.stderr)

            # Cooperative captures (str + AtomicI32) on s.spawn and local &Cell<i32> succeed across all 3 engines.
            ok_code = """module coop_local_cell_and_atomic_spawn;
fn bump_local(cell: &Cell<i32>) -> i32 {
    cell.set(cell.get() + 2);
    cell.get()
}
async fn read_coop(label: str, ctr: AtomicI32) {
    ctr.store(ctr.load() + 1);
    io::println(f"{label}:{ctr.load()}");
}
async fn main() {
    let cell = Cell::new(40);
    let ctr = AtomicI32::new(9);
    let total = bump_local(&cell);
    task::scope(async |s| {
        s.spawn(read_coop("ok", ctr));
    }).await;
    io::println(f"cell={total},ctr={ctr.load()}");
}
"""
            ok_res = run_three_engines(ok_code, "coop_local_cell_and_atomic_spawn.sal")
            self.assertEqual(ok_res["check"].returncode, 0, ok_res["check"].stderr)
            for eng in ("ast", "mir", "native"):
                self.assertEqual(ok_res[eng].returncode, 0, f"{eng}: {ok_res[eng].stderr}")
                self.assertEqual(ok_res[eng].stdout, "ok:10\ncell=42,ctr=10\n", f"{eng} mismatch")


if __name__ == "__main__":
    unittest.main()
