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


if __name__ == "__main__":
    unittest.main()
