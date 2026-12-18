"""3-engine verification for #20: parent Arc drop ordering after scoped async join vs rejected escaping borrows."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestScopedAsyncBorrow(unittest.TestCase):
    def test_p3b_arc_scoped_join_and_parent_drop_order_3_engines(self) -> None:
        src = """module clinic.scoped_arc;

struct Config {
    port: i32;
    fn get_port(&self) -> i32 { self.port }
    ~Config() { trace::audit("drop-config"); }
}

async fn worker(port: i32, ch: Channel<i32>) {
    ch.send(port).await;
    trace::audit("worker-done");
}

async fn main() -> i32 {
    let cfg = Arc::<Config>::new(Config { port: 104 });
    let ch = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(worker(cfg.get_port(), ch.clone()));
        let got = ch.recv().await;
        io::println(f"port={got}");
    }).await;
    trace::audit("after-scope");
    0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_chk = run_salus("check", str(f))
            self.assertEqual(r_chk.returncode, 0, r_chk.stderr)
            r_ast = run_salus("run", str(f))
            r_mir = run_salus("run", "--engine", "mir", str(f))
            bin_path = td / "app"
            r_bld = run_salus("build", "-o", str(bin_path), str(f))
            self.assertEqual(r_bld.returncode, 0, r_bld.stderr)
            r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)

            for label, r in (("ast", r_ast), ("mir", r_mir), ("native", r_nat)):
                with self.subTest(engine=label):
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertEqual(r.stdout.strip(), "port=104")
                    lines = r.stderr.strip().splitlines()
                    # Child finishes before after-scope, and parent Arc<Config> drops once after scope ends
                    self.assertEqual(lines, ["audit:worker-done", "audit:after-scope", "audit:drop-config"])

    def test_escaping_local_borrow_in_spawn_is_rejected(self) -> None:
        src = """module clinic.escape_borrow;

struct Config {
    port: i32;
}

async fn read_port(cfg: &Config) {
    io::println(f"{cfg.port}");
}

async fn main() {
    let cfg = Config { port: 104 };
    task::scope(async |s| {
        s.spawn(read_port(&cfg));
    }).await;
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("check", str(f))
            self.assertEqual(r.returncode, 1, r.stderr)
            self.assertIn("[E_BORROW]", r.stderr)
            self.assertIn("child task cannot capture", r.stderr)
            for engine in ("ast", "mir"):
                r_eng = run_salus("run", "--engine", engine, str(f))
                self.assertEqual(r_eng.returncode, 1, f"{engine}: {r_eng.stderr}")
                self.assertIn("[E_BORROW]", r_eng.stderr)
                self.assertIn("child task cannot capture", r_eng.stderr)
            out_bin = td / "escape_bin"
            r_bld = run_salus("build", "-o", str(out_bin), str(f))
            self.assertEqual(r_bld.returncode, 1, r_bld.stderr)
            self.assertIn("[E_BORROW]", r_bld.stderr)
            self.assertIn("child task cannot capture", r_bld.stderr)
            self.assertFalse(out_bin.exists())

    def test_arc_sync_and_send_diamond_struct_check(self) -> None:
        bad_src = """module clinic.arc_cell;
struct Leaf { val: Cell<i32>; }
struct Pair { a: Leaf; b: Leaf; }
fn read_pair(p: Arc<Pair>) -> i32 { 1 }
async fn main() {
    let x = Arc::<Pair>::new(Pair { a: Leaf { val: Cell::new(1) }, b: Leaf { val: Cell::new(2) } });
    task::scope(async |s| {
        s.spawn_parallel(read_pair(x));
    }).await;
}
"""
        bad_direct_wrap = """module clinic.arc_wrap_cell;
struct Wrap { c: Cell<i32>; }
fn read_wrap(w: Arc<Wrap>) -> i32 { 1 }
async fn main() {
    let x = Arc::<Wrap>::new(Wrap { c: Cell::new(7) });
    task::scope(async |s| {
        s.spawn_parallel(read_wrap(x));
    }).await;
}
"""
        ok_src = """module clinic.arc_dag;
struct Leaf { val: i32; }
struct Pair { a: Leaf; b: Leaf; }
fn read_pair(p: Arc<Pair>) -> i32 { 9 }
async fn main() {
    let x = Arc::<Pair>::new(Pair { a: Leaf { val: 4 }, b: Leaf { val: 5 } });
    task::scope(async |s| {
        s.spawn_parallel(read_pair(x));
    }).await;
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            for label, src in (("pair_cell", bad_src), ("wrap_cell", bad_direct_wrap)):
                with self.subTest(bad=label):
                    f_bad = td / f"{label}.sal"
                    f_bad.write_text(src, encoding="utf-8")
                    r_bad = run_salus("check", str(f_bad))
                    self.assertEqual(r_bad.returncode, 1, r_bad.stderr)
                    self.assertIn("[E_TYPE]", r_bad.stderr)

            f_ok = td / "ok.sal"
            f_ok.write_text(ok_src, encoding="utf-8")
            r_ok = run_salus("check", str(f_ok))
            # Arc<Pair> without Cell passes is_sync_type and is_send_type (only rejected for move-only E_MOVE)
            self.assertEqual(r_ok.returncode, 1, r_ok.stderr)
            self.assertIn("[E_MOVE]", r_ok.stderr)
            self.assertNotIn("[E_TYPE]", r_ok.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
