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

    def test_cl15_scoped_outer_borrows_accepted_and_unsound_borrows_rejected(self) -> None:
        """CL-15: 2nd-gen borrowck accepts immutable outer Sync borrows in s.spawn across MIR/native/--release,
        rejects AST (--engine ast) with E_AST per ADR-017, and rejects scope-local escapes, indirect
        local-ref aliasing, concurrent mutation/move, spawn_parallel borrows, and slice borrows with E_BORROW."""
        ok_src = """module clinic.cl15_outer_borrow;

struct CopyCfg {
    port: i32;
    fn get_port(&self) -> i32 { self.port }
}

struct OwnedCfg {
    id: i32;
    label: String;
    ~OwnedCfg() { trace::audit(f"drop-owned-{self.id}"); }
}

async fn read_copy(cfg: &CopyCfg, ch: Channel<i32>) {
    ch.send(cfg.port).await;
}

async fn read_owned(cfg: &OwnedCfg, ch: Channel<i32>) {
    io::println(f"owned={cfg.id}:{cfg.label}");
    ch.send(cfg.id).await;
}

async fn read_arc_ref(a: &Arc<CopyCfg>, ch: Channel<i32>) {
    ch.send(a.get_port()).await;
}

async fn read_text(s: &str) {
    io::println(f"str={s}");
}

async fn main() {
    var cfg = CopyCfg { port: 104 };
    let owned = OwnedCfg { id: 9, label: String::from("PACS") };
    let shared_arc = Arc::<CopyCfg>::new(CopyCfg { port: 443 });
    let title = String::from("HL7-MLLP");
    let c1 = channel::bounded(2);
    let c2 = channel::bounded(2);
    let c3 = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(read_copy(&cfg, c1.clone()));
        s.spawn(read_owned(&owned, c2.clone()));
        s.spawn(read_arc_ref(&shared_arc, c3.clone()));
        s.spawn(read_text(&title));
        let p = c1.recv().await;
        let oid = c2.recv().await;
        let ok_arc = c3.recv().await;
        io::println(f"joined={p}:{oid}:{ok_arc}");
    }).await;
    cfg = CopyCfg { port: 208 };
    io::println(f"after={cfg.port}");
}
"""
        reject_cases = [
            (
                "scope_local_escape",
                """module clinic.escape_local;
struct Config { port: i32; }
async fn read_port(cfg: &Config) { io::println(f"{cfg.port}"); }
async fn main() {
    task::scope(async |s| {
        let local_cfg = Config { port: 104 };
        s.spawn(read_port(&local_cfg));
    }).await;
}
""",
                "declared inside task::scope",
            ),
            (
                "indirect_local_ref_escape",
                """module clinic.escape_indirect;
struct Config { port: i32; }
async fn read_port(cfg: &Config) { io::println(f"{cfg.port}"); }
async fn main() {
    task::scope(async |s| {
        let local_cfg = Config { port: 104 };
        let r = &local_cfg;
        s.spawn(read_port(r));
    }).await;
}
""",
                "E_BORROW",
            ),
            (
                "mutate_while_borrowed",
                """module clinic.mutate_borrowed;
struct Config { port: i32; }
async fn read_port(cfg: &Config) { io::println(f"{cfg.port}"); }
async fn main() {
    var cfg = Config { port: 104 };
    task::scope(async |s| {
        s.spawn(read_port(&cfg));
        cfg = Config { port: 999 };
    }).await;
}
""",
                "borrowed by a child task",
            ),
            (
                "move_while_borrowed",
                """module clinic.move_borrowed;
struct Owned { id: i32; ~Owned() {} }
async fn read_o(o: &Owned) { io::println(o.id); }
fn consume(o: Owned) { let _ = o.id; }
async fn main() {
    let o = Owned { id: 1 };
    task::scope(async |s| {
        s.spawn(read_o(&o));
        consume(o);
    }).await;
}
""",
                "borrowed by a child task",
            ),
            (
                "spawn_parallel_borrow_rejected",
                """module clinic.par_borrow;
struct Config { port: i32; }
fn read_port(cfg: &Config) -> i32 { cfg.port }
async fn main() {
    let cfg = Config { port: 104 };
    task::scope(async |s| {
        s.spawn_parallel(read_port(&cfg));
    }).await;
}
""",
                "child task cannot capture",
            ),
            (
                "cell_interior_mut_borrow_rejected",
                """module clinic.cell_borrow;
struct Wrap { id: i32; c: Cell<i32>; }
async fn read_wrap(w: &Wrap) { io::println(w.id); }
async fn main() {
    let w = Wrap { id: 1, c: Cell::new(1) };
    task::scope(async |s| {
        s.spawn(read_wrap(&w));
    }).await;
}
""",
                "non-Sync or interior-mutable",
            ),
        ]
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f_ok = td / "cl15_ok.sal"
            f_ok.write_text(ok_src, encoding="utf-8")
            r_chk = run_salus("check", str(f_ok))
            self.assertEqual(r_chk.returncode, 0, r_chk.stderr)
            r_ast = run_salus("run", "--engine", "ast", str(f_ok))
            self.assertEqual(r_ast.returncode, 1, r_ast.stderr)
            self.assertIn("[E_AST]", r_ast.stderr)

            r_mir = run_salus("run", "--engine", "mir", str(f_ok))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stderr.strip().splitlines(), ["audit:drop-owned-9"])
            for label, flags in (("native-debug", []), ("native-release", ["--release"])):
                bin_path = td / f"bin_{label}"
                r_bld = run_salus("build", *flags, "-o", str(bin_path), str(f_ok))
                self.assertEqual(r_bld.returncode, 0, f"{label}: {r_bld.stderr}")
                r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)
                self.assertEqual(r_nat.returncode, 0, f"{label}: {r_nat.stderr}")
                self.assertEqual(r_nat.stdout, r_mir.stdout, label)
                self.assertEqual(r_nat.stderr.strip().splitlines(), ["audit:drop-owned-9"], label)
            self.assertIn("owned=9:PACS", r_mir.stdout)
            self.assertIn("str=HL7-MLLP", r_mir.stdout)
            self.assertIn("joined=104:9:443", r_mir.stdout)
            self.assertIn("after=208", r_mir.stdout)

            for name, code, needle in reject_cases:
                with self.subTest(reject=name):
                    f_bad = td / f"{name}.sal"
                    f_bad.write_text(code, encoding="utf-8")
                    r = run_salus("check", str(f_bad))
                    self.assertEqual(r.returncode, 1, f"{name}: unexpectedly passed")
                    self.assertIn("[E_BORROW]", r.stderr, f"{name}: {r.stderr}")
                    self.assertIn(needle, r.stderr, f"{name}: {r.stderr}")
                    out_bin = td / f"bad_{name}"
                    r_b = run_salus("build", "-o", str(out_bin), str(f_bad))
                    self.assertEqual(r_b.returncode, 1, f"{name} build: {r_b.stderr}")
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
            # Arc<Pair> without Cell satisfies Send+Sync and transfers across spawn_parallel.
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(r_ok.stderr, "")

    def test_cl39_timeout_cancellation_drops_cl15_borrowed_children_before_outer_mutation_and_drop(self) -> None:
        """CL-39 + CL-15: task::timeout_at cancels and drops same-thread borrowed children
        (&CopyCfg, &OwnedCfg, &Arc<CopyCfg>, &str) before returning so outer mutation and drop
        proceed cleanly across MIR, native debug, native --release, and --sanitize-native."""
        cancel_src = """module clinic.cl39_cl15_cancel;

struct CopyCfg {
    port: i32;
}

struct OwnedCfg {
    id: i32;
    label: String;
    ~OwnedCfg() { trace::audit(f"drop-owned-{self.id}"); }
}

struct ChildGuard {
    tag: i32;
    ~ChildGuard() { trace::audit(f"drop-child-{self.tag}"); }
}

async fn parked_reader(cfg: &CopyCfg, owned: &OwnedCfg, title: &str, gate: Channel<i32>) {
    let _g = ChildGuard { tag: cfg.port + owned.id };
    io::println(f"parked={cfg.port}:{owned.id}:{title}");
    let _ = gate.recv().await;
    trace::audit("unreachable-after-cancel");
}

async fn main() {
    var cfg = CopyCfg { port: 100 };
    let owned = OwnedCfg { id: 9, label: String::from("PACS") };
    var title = String::from("BEFORE");
    let gate = channel::bounded(1);

    let done = task::timeout_at(5, async |s| {
        s.spawn(parked_reader(&cfg, &owned, &title, gate.clone()));
        task::scope(async |inner| {
            inner.spawn(parked_reader(&cfg, &owned, &title, gate.clone()));
            let _ = gate.recv().await;
        }).await;
    }).await;

    trace::audit("after-timeout");
    cfg = CopyCfg { port: 200 };
    title = String::from("AFTER");
    io::println(f"done={done}:port={cfg.port}:title={title}");
}
"""
        reject_mut_in_timeout = """module clinic.cl39_mutate_in_timeout;
struct CopyCfg { port: i32; }
async fn read_cfg(cfg: &CopyCfg) { io::println(cfg.port); }
async fn main() {
    var cfg = CopyCfg { port: 100 };
    let _ = task::timeout_at(5, async |s| {
        s.spawn(read_cfg(&cfg));
        cfg = CopyCfg { port: 999 };
    }).await;
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f_ok = td / "cl39_cancel.sal"
            f_ok.write_text(cancel_src, encoding="utf-8")

            r_mir = run_salus("run", "--engine", "mir", str(f_ok))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertIn("done=false:port=200:title=AFTER", r_mir.stdout)
            mir_audits = r_mir.stderr.strip().splitlines()
            self.assertNotIn("audit:unreachable-after-cancel", mir_audits)
            self.assertEqual(mir_audits[-2:], ["audit:after-timeout", "audit:drop-owned-9"], mir_audits)
            self.assertEqual(mir_audits.count("audit:drop-child-109"), 2, mir_audits)

            for label, flags in (("native-debug", []), ("native-release", ["--release"]), ("native-san", ["--sanitize-native"])):
                bin_path = td / f"cl39_{label}"
                r_bld = run_salus("build", *flags, "-o", str(bin_path), str(f_ok))
                self.assertEqual(r_bld.returncode, 0, f"{label}: {r_bld.stderr}")
                r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)
                self.assertEqual(r_nat.returncode, 0, f"{label}: {r_nat.stderr}")
                self.assertEqual(r_nat.stdout, r_mir.stdout, label)
                self.assertEqual(r_nat.stderr.strip().splitlines(), mir_audits, label)

            f_bad = td / "cl39_bad_mut.sal"
            f_bad.write_text(reject_mut_in_timeout, encoding="utf-8")
            r_bad = run_salus("check", str(f_bad))
            self.assertEqual(r_bad.returncode, 1)
            self.assertIn("[E_BORROW]", r_bad.stderr)
            self.assertIn("borrowed by a child task", r_bad.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
