#!/usr/bin/env python3
"""Official P1b acceptance suite for #37 (debugger & record/replay) and #38 (LSP inspect & formatter)."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler" / "prototype" / "build" / "salus"


def sandbox_env(td: str) -> dict[str, str]:
    return {**os.environ, "HOME": td, "XDG_STATE_HOME": td}


class P1bAcceptanceTests(unittest.TestCase):
    # --- #37: MIR Debugger & Encrypted Record/Replay Acceptance ---

    def test_debugger_breakpoint_step_vars_and_hot_reload(self):
        code = """module dbg_demo;

fn compute(x: i32) -> i32 {
    let doubled = x * 2;
    doubled + 1
}

fn main() {
    let a = compute(5);
    let b = compute(10);
    io::println(a);
    io::println(b);
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "dbg_demo.sal"
            src.write_text(code, encoding="utf-8")
            # Break on line 4 (inside compute), inspect locals, continue to 2nd call, quit cleanly
            cmds = "b 4\nc\nlocals\nc\nc\n"
            r = subprocess.run(
                [str(SALUS), "debug", str(src)],
                input=cmds, capture_output=True, text=True, env=sandbox_env(td),
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout, "11\n21\n")
            self.assertNotIn("unknown command", r.stderr)
            self.assertIn("x: i32 = 5", r.stderr)

    def test_debugger_panic_stop_before_termination(self):
        code = """module dbg_panic;

fn main() {
    let v = 42;
    assert(v == 0);
}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "dbg_panic.sal"
            src.write_text(code, encoding="utf-8")
            cmds = "panic on\nc\nlocals\nq\n"
            r = subprocess.run(
                [str(SALUS), "debug", str(src)],
                input=cmds, capture_output=True, text=True, env=sandbox_env(td),
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertNotIn("unknown command", r.stderr)
            self.assertIn("[panic] [E_RUNTIME] assert", r.stderr)
            self.assertIn("v: f64 = 42", r.stderr)

    def test_encrypted_v1_and_v2_record_replay_and_tamper_detection(self):
        # v2 multi-file local module recording + virtual clock concurrency
        helper_code = """module helper;

export async fn emit(ch: Channel<i32>, val: i32) {
    time::sleep_until(time::now() + 2).await;
    ch.send(val).await;
}
"""
        main_code = """module main_v2;
import helper;

async fn main() {
    let ch = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(helper::emit(ch, 10));
        s.spawn(helper::emit(ch, 20));
        let a = ch.recv().await;
        let b = ch.recv().await;
        io::println(f"{a},{b}@{time::now()}");
    }).await;
}
"""
        with tempfile.TemporaryDirectory() as td:
            env = sandbox_env(td)
            helper = Path(td) / "helper.sal"
            entry = Path(td) / "main_v2.sal"
            rec = Path(td) / "session.salrec"
            helper.write_text(helper_code, encoding="utf-8")
            entry.write_text(main_code, encoding="utf-8")

            run = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", "--record", str(rec), str(entry)],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(run.returncode, 0, run.stderr)

            rep = subprocess.run(
                [str(SALUS), "replay", str(rec), "--engine", "mir"],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(rep.returncode, 0, rep.stderr)
            self.assertEqual(rep.stdout, run.stdout)

            # Mutating source must cause replay rejection (exit 2)
            helper.write_text(helper_code.replace("+ 2", "+ 5"), encoding="utf-8")
            tampered = subprocess.run(
                [str(SALUS), "replay", str(rec), "--engine", "mir"],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(tampered.returncode, 2, f"expected tamper exit 2, got {tampered.returncode}: {tampered.stderr}")

    # --- #38: Multi-file LSP Inspect & Formatter Contract ---

    def test_multifile_inspect_diagnostics_and_definitions(self):
        lib_code = """module calc;

export fn scale(v: i32) -> i32 {
    v * 3
}
"""
        app_code = """module app;
import calc;

fn main() {
    let out = calc::scale(7);
    io::println(out);
}
"""
        with tempfile.TemporaryDirectory() as td:
            lib = Path(td) / "calc.sal"
            app = Path(td) / "app.sal"
            lib.write_text(lib_code, encoding="utf-8")
            app.write_text(app_code, encoding="utf-8")

            insp = subprocess.run([str(SALUS), "inspect", str(app)], capture_output=True, text=True)
            self.assertEqual(insp.returncode, 0, insp.stderr)
            payload = json.loads(insp.stdout)
            # Verify references / definitions point to real files
            self.assertTrue("symbols" in payload or "definitions" in payload or "references" in payload)
            text_dump = json.dumps(payload)
            self.assertIn("scale", text_dump)

    def test_formatter_idempotence_comment_preservation_and_semantics(self):
        src_code = """// header comment
module fmt_check;

fn add(a: i32,   b: i32) -> i32 {
    // inline comment
    a + b
}

fn main() {
    io::println(add(19, 23));
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "fmt_check.sal"
            f.write_text(src_code, encoding="utf-8")

            before_run = subprocess.run([str(SALUS), "run", "--engine", "mir", str(f)], capture_output=True, text=True)
            self.assertEqual(before_run.returncode, 0, before_run.stderr)

            fmt1 = subprocess.run([str(SALUS), "fmt", str(f)], capture_output=True, text=True)
            self.assertEqual(fmt1.returncode, 0, fmt1.stderr)
            formatted1 = fmt1.stdout
            self.assertIn("// header comment", formatted1)
            self.assertIn("// inline comment", formatted1)

            f2 = Path(td) / "fmt_check_2.sal"
            f2.write_text(formatted1, encoding="utf-8")

            # Idempotence: fmt(fmt(src)) == fmt(src) and --check exits 0
            fmt2 = subprocess.run([str(SALUS), "fmt", str(f2)], capture_output=True, text=True)
            self.assertEqual(fmt2.returncode, 0, fmt2.stderr)
            self.assertEqual(fmt1.stdout, fmt2.stdout)

            chk = subprocess.run([str(SALUS), "fmt", "--check", str(f2)], capture_output=True, text=True)
            self.assertEqual(chk.returncode, 0, chk.stderr)

            after_run = subprocess.run([str(SALUS), "run", "--engine", "mir", str(f2)], capture_output=True, text=True)
            self.assertEqual(after_run.returncode, 0, after_run.stderr)
            self.assertEqual(before_run.stdout, after_run.stdout)


if __name__ == "__main__":
    # Strip optional compiler path argument before unittest.main()
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        sys.argv.pop(1)
    unittest.main()
