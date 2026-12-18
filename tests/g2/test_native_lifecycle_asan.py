#!/usr/bin/env python3
"""#43: Native LLVM backend & runtime lifecycle, destruction order, unwind, and cancellation ASan/UBSan tests."""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler" / "prototype" / "build" / "salus"


def sanitizer_env():
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    if sys.platform == "darwin":
        asan_opts += ":detect_leaks=0"
    else:
        asan_opts += ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


def run_mir_and_native_asan(code: str, name: str = "case.sal"):
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / name
        src.write_text(code, encoding="utf-8")
        mir = subprocess.run([str(SALUS), "run", "--engine", "mir", str(src)], capture_output=True, text=True)
        out_bin = Path(td) / "prog_asan"
        bld = subprocess.run(
            [str(SALUS), "build", "--sanitize-native", "-o", str(out_bin), str(src)],
            capture_output=True, text=True,
        )
        nat = None
        if bld.returncode == 0 and out_bin.exists():
            nat = subprocess.run([str(out_bin)], capture_output=True, text=True, env=sanitizer_env())
        return mir, bld, nat


class NativeLifecycleAsanTests(unittest.TestCase):
    def assert_no_sanitizer_errors(self, nat):
        self.assertGreaterEqual(nat.returncode, 0, f"killed by signal: {nat.stderr}")
        self.assertNotIn(nat.returncode, (42, 43), f"sanitizer exit code {nat.returncode}:\n{nat.stderr}")
        for marker in ("AddressSanitizer", "UndefinedBehaviorSanitizer", "LeakSanitizer", "runtime error:"):
            self.assertNotIn(marker, nat.stderr)

    def test_reverse_destruction_order_normal_and_unwind(self):
        code = """module lifecycle_order;

struct Token {
    label: str;
    ~Token() { trace::audit(self.label); }
}

fn work(fail: bool) {
    let first = Token { label: "first" };
    let second = Token { label: "second" };
    io::println("in-work");
    if fail {
        assert(false);
    }
}

fn main() {
    work(false);
    work(true);
}
"""
        mir, bld, nat = run_mir_and_native_asan(code, "lifecycle_order.sal")
        self.assertEqual(bld.returncode, 0, bld.stderr)
        self.assertIsNotNone(nat)
        self.assert_no_sanitizer_errors(nat)
        self.assertEqual(mir.returncode, 1)
        self.assertEqual(nat.returncode, 1)
        self.assertEqual(mir.stdout, nat.stdout)
        # Audit lines (destruction order: second then first, twice) must match exactly
        mir_audits = [l for l in mir.stderr.splitlines() if l.startswith("audit:")]
        nat_audits = [l for l in nat.stderr.splitlines() if l.startswith("audit:")]
        self.assertEqual(mir_audits, ["audit:second", "audit:first", "audit:second", "audit:first"])
        self.assertEqual(nat_audits, mir_audits)

    def test_async_timeout_cancellation_single_drop_asan(self):
        code = """module cancel_drop;

struct Handle {
    id: i32;
    ~Handle() { trace::audit("drop-handle"); }
}

async fn slow_worker() {
    let h = Handle { id: 1 };
    time::sleep_until(100).await;
    io::println("never-reached");
}

async fn main() {
    let completed = task::timeout_at(5, async |s| {
        s.spawn(slow_worker());
    }).await;
    io::println(completed);
}
"""
        mir, bld, nat = run_mir_and_native_asan(code, "cancel_drop.sal")
        self.assertEqual(bld.returncode, 0, bld.stderr)
        self.assertIsNotNone(nat)
        self.assert_no_sanitizer_errors(nat)
        self.assertEqual(mir.returncode, 0, mir.stderr)
        self.assertEqual(nat.returncode, 0, nat.stderr)
        self.assertEqual(nat.stdout, "false\n")
        self.assertEqual(mir.stdout, nat.stdout)
        mir_audits = [l for l in mir.stderr.splitlines() if l.startswith("audit:")]
        nat_audits = [l for l in nat.stderr.splitlines() if l.startswith("audit:")]
        self.assertEqual(mir_audits, ["audit:drop-handle"])
        self.assertEqual(nat_audits, mir_audits)

    def test_double_panic_halts_cleanly_without_ub(self):
        code = """module double_panic;

struct BadDrop {
    id: i32;
    ~BadDrop() {
        trace::audit("entering-drop");
        assert(false);
    }
}

fn main() {
    let b = BadDrop { id: 1 };
    assert(false);
}
"""
        mir, bld, nat = run_mir_and_native_asan(code, "double_panic.sal")
        self.assertEqual(bld.returncode, 0, bld.stderr)
        self.assertIsNotNone(nat)
        self.assert_no_sanitizer_errors(nat)
        self.assertEqual(mir.returncode, 1)
        self.assertEqual(nat.returncode, 1)
        self.assertIn("double panic while unwinding", mir.stderr)
        self.assertIn("double panic while unwinding", nat.stderr)
        mir_audits = [l for l in mir.stderr.splitlines() if l.startswith("audit:")]
        nat_audits = [l for l in nat.stderr.splitlines() if l.startswith("audit:")]
        self.assertEqual(mir_audits, ["audit:entering-drop"])
        self.assertEqual(nat_audits, mir_audits)


if __name__ == "__main__":
    unittest.main()
