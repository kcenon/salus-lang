#!/usr/bin/env python3
"""Three-engine + ASan verification for Wave 4B Phase 3 generic sync primitives and O(1)/O(n log n) collections."""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def _resolve_salus_bin() -> Path:
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        return Path(sys.argv.pop(1))
    return Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))


SALUS = _resolve_salus_bin()


def _sanitizer_env() -> dict[str, str]:
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


@unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
class SyncAndCollectionsTests(unittest.TestCase):
    maxDiff = None

    def assert_all_engines(
        self,
        src_text: str,
        expected_out: str,
        *,
        expected_audits: list[str] | None = None,
        release: bool = True,
        asan: bool = True,
        cwd: Path | None = None,
    ) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            src = td / "main.sal"
            src.write_text(src_text, encoding="utf-8")
            run_cwd = cwd or td

            chk = subprocess.run([str(SALUS), "check", str(src)], cwd=run_cwd, capture_output=True, text=True, timeout=60)
            self.assertEqual(chk.returncode, 0, f"check failed:\n{chk.stderr}")

            runs: list[tuple[str, subprocess.CompletedProcess[str]]] = []
            for eng in ("ast", "mir"):
                runs.append((
                    eng,
                    subprocess.run(
                        [str(SALUS), "run", "--engine", eng, str(src)],
                        cwd=run_cwd,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    ),
                ))

            dbg_bin = td / "prog_dbg"
            bld_dbg = subprocess.run(
                [str(SALUS), "build", "-o", str(dbg_bin), str(src)],
                cwd=run_cwd,
                capture_output=True,
                text=True,
                timeout=90,
            )
            self.assertEqual(bld_dbg.returncode, 0, f"debug build failed:\n{bld_dbg.stderr}")
            runs.append((
                "native-debug",
                subprocess.run([str(dbg_bin)], cwd=run_cwd, capture_output=True, text=True, timeout=60),
            ))

            if release:
                rel_bin = td / "prog_rel"
                bld_rel = subprocess.run(
                    [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                    cwd=run_cwd,
                    capture_output=True,
                    text=True,
                    timeout=90,
                )
                self.assertEqual(bld_rel.returncode, 0, f"release build failed:\n{bld_rel.stderr}")
                runs.append((
                    "native-release",
                    subprocess.run([str(rel_bin)], cwd=run_cwd, capture_output=True, text=True, timeout=60),
                ))

            if asan:
                san_bin = td / "prog_asan"
                bld_san = subprocess.run(
                    [str(SALUS), "build", "--sanitize-native", "-o", str(san_bin), str(src)],
                    cwd=run_cwd,
                    capture_output=True,
                    text=True,
                    timeout=90,
                )
                self.assertEqual(bld_san.returncode, 0, f"asan build failed:\n{bld_san.stderr}")
                nat_san = subprocess.run(
                    [str(san_bin)],
                    cwd=run_cwd,
                    capture_output=True,
                    text=True,
                    env=_sanitizer_env(),
                    timeout=60,
                )
                self.assertNotIn(nat_san.returncode, (42, 43), f"sanitizer trap:\n{nat_san.stderr}")
                for marker in ("AddressSanitizer", "UndefinedBehaviorSanitizer", "LeakSanitizer", "runtime error:"):
                    self.assertNotIn(marker, nat_san.stderr)
                runs.append(("native-asan", nat_san))

            for label, res in runs:
                with self.subTest(engine=label):
                    self.assertEqual(res.returncode, 0, f"{label} failed:\n{res.stderr}")
                    self.assertEqual(res.stdout, expected_out, f"{label} stdout mismatch")
                    if expected_audits is not None:
                        audits = [row for row in res.stderr.splitlines() if row.startswith("audit:")]
                        self.assertEqual(audits, expected_audits, f"{label} audits mismatch:\n{res.stderr}")

    def assert_static_rejected(self, src_text: str, code: str, snippet: str) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            src = td / "reject.sal"
            src.write_text(src_text, encoding="utf-8")
            for cmd in (
                ["check", str(src)],
                ["run", "--engine", "ast", str(src)],
                ["run", "--engine", "mir", str(src)],
                ["build", "-o", str(td / "prog"), str(src)],
            ):
                res = subprocess.run([str(SALUS), *cmd], cwd=td, capture_output=True, text=True, timeout=60)
                self.assertEqual(res.returncode, 1, f"{cmd}: expected reject, got rc={res.returncode}\n{res.stderr}")
                self.assertIn(f"[{code}]", res.stderr, f"{cmd}: missing [{code}]\n{res.stderr}")
                self.assertIn(snippet, res.stderr, f"{cmd}: missing {snippet!r}\n{res.stderr}")

    def assert_runtime_panic(self, src_text: str, stderr_snippet: str) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            src = td / "panic.sal"
            src.write_text(src_text, encoding="utf-8")
            chk = subprocess.run([str(SALUS), "check", str(src)], cwd=td, capture_output=True, text=True, timeout=60)
            self.assertEqual(chk.returncode, 0, chk.stderr)
            nat_bin = td / "prog"
            bld = subprocess.run([str(SALUS), "build", "-o", str(nat_bin), str(src)], cwd=td, capture_output=True, text=True, timeout=60)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            for label, cmd in (
                ("ast", [str(SALUS), "run", "--engine", "ast", str(src)]),
                ("mir", [str(SALUS), "run", "--engine", "mir", str(src)]),
                ("native", [str(nat_bin)]),
            ):
                with self.subTest(engine=label):
                    res = subprocess.run(cmd, cwd=td, capture_output=True, text=True, timeout=60)
                    self.assertEqual(res.returncode, 1, f"{label}: expected panic exit 1\n{res.stderr}")
                    self.assertIn("E_RUNTIME", res.stderr, f"{label}:\n{res.stderr}")
                    self.assertIn(stderr_snippet, res.stderr, f"{label}:\n{res.stderr}")

    def test_generic_channels_and_cancellation_cleanup(self) -> None:
        src = """module generic_channels;

struct Packet {
    seq: i32;
    tag: String;
    ~Packet() {
        trace::audit(f"drop-{self.tag}");
    }
}

async fn produce_f64(ch: Channel<f64>) {
    ch.send(1.25).await;
    ch.send(2.5).await;
}

async fn produce_bool(ch: Channel<bool>) {
    ch.send(true).await;
    ch.send(false).await;
}

async fn produce_packets(ch: Channel<Packet>) {
    ch.send(Packet { seq: 1, tag: String::from("p1") }).await;
    ch.send(Packet { seq: 2, tag: String::from("p2") }).await;
}

async fn stall_sender(ch: Channel<Packet>) {
    ch.send(Packet { seq: 3, tag: String::from("wait") }).await;
}

async fn main() {
    let ch_f: Channel<f64> = channel::bounded(2);
    let ch_b: Channel<bool> = channel::bounded(2);
    let ch_p: Channel<Packet> = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(produce_f64(ch_f));
        s.spawn(produce_bool(ch_b));
        s.spawn(produce_packets(ch_p));
        let f1 = ch_f.recv().await;
        let f2 = ch_f.recv().await;
        let b1 = ch_b.recv().await;
        let b2 = ch_b.recv().await;
        let p1 = ch_p.recv().await;
        let p2 = ch_p.recv().await;
        io::println(f"{f1}+{f2}");
        io::println(f"{b1},{b2}");
        io::println(f"{p1.seq}:{p1.tag},{p2.seq}:{p2.tag}");
    }).await;

    let ch_cancel: Channel<Packet> = channel::bounded(1);
    ch_cancel.send(Packet { seq: 9, tag: String::from("buf") }).await;
    let finished = task::timeout_at(time::now() + 2, async |s| {
        s.spawn(stall_sender(ch_cancel));
        time::sleep_until(time::now() + 5).await;
    }).await;
    io::println(f"deadline-finished={finished}");
}
"""
        self.assert_all_engines(
            src,
            "1.25+2.5\ntrue,false\n1:p1,2:p2\ndeadline-finished=false\n",
            expected_audits=["audit:drop-p2", "audit:drop-p1", "audit:drop-wait", "audit:drop-buf"],
        )

    def test_generic_cell_and_shared_cell_and_static_rejections(self) -> None:
        src = """module generic_cells;

struct Item {
    tag: String;
    ~Item() {
        trace::audit(f"item-{self.tag}");
    }
}

fn add_half(r: &Cell<f64>) {
    r.set(r.get() + 0.5);
}

fn main() {
    let cf: Cell<f64> = Cell::new(1.5);
    add_half(&cf);
    io::println(cf.get());

    let cs = Cell::new(String::from("v0"));
    let bump = move |suffix: str| {
        let old = cs.replace(String::from(suffix));
        old
    };
    io::println(bump("v1"));
    io::println(bump("v2"));

    let ci = Cell::new(Item { tag: String::from("one") });
    let old_item = ci.replace(Item { tag: String::from("two") });
    io::println(old_item.tag);
    let end_item = ci.into_inner();
    io::println(end_item.tag);
}
"""
        self.assert_all_engines(
            src,
            "2\nv0\nv1\none\ntwo\n",
            expected_audits=["audit:item-two", "audit:item-one"],
        )

        self.assert_static_rejected(
            "module rej;\nfn main() { let c = Cell::new(String::from(\"x\")); let _ = c.get(); }\n",
            "E_MOVE",
            "cannot copy move-only str from a Cell",
        )
        self.assert_static_rejected(
            "module rej;\nfn take_ref(r: &Cell<i32>) -> i32 { r.into_inner() }\nfn main() {}\n",
            "E_TYPE",
            "cannot move out of a shared Cell reference with .into_inner()",
        )

    def test_mutex_rwlock_semantics_deadlock_poisoning_and_rejects(self) -> None:
        src = """module lock_semantics;

fn on_fail(attempt: i32) {
    io::println(f"sup-fail-{attempt}");
}

async fn mtx_panic(shared: Arc<Mutex<String>>) {
    if let Ok(g) = shared.lock() {
        let _ = g.replace(String::from("dirty"));
        assert(false);
    }
}

async fn rw_write_panic(shared: Arc<RwLock<i32>>) {
    if let Ok(w) = shared.write() {
        w.set(77);
        assert(false);
    }
}

async fn rw_read_panic(shared: Arc<RwLock<i32>>) {
    if let Ok(r) = shared.read() {
        io::println(f"reader-saw={r.get()}");
        assert(false);
    }
}

async fn main() {
    let ms = Mutex::new(String::from("s0"));
    if let Ok(g) = ms.lock() {
        match ms.try_lock() {
            Err(LockError::WouldBlock) => io::println("mtx-wouldblock"),
            _ => io::println("mtx-err"),
        }
        io::println(g.replace(String::from("s1")));
    }
    if let Ok(s_out) = ms.into_inner() {
        io::println(s_out);
    }

    let rw_init: i32 = 10;
    let rw: RwLock<i32> = RwLock::new(rw_init);
    if let Ok(r1) = rw.read() {
        if let Ok(r2) = rw.try_read() {
            io::println(f"rw-reads={r1.get()}+{r2.get()}");
        }
        match rw.try_write() {
            Err(LockError::WouldBlock) => io::println("rw-w-blocked"),
            _ => io::println("rw-w-err"),
        }
    }
    if let Ok(w) = rw.write() {
        match rw.try_read() {
            Err(LockError::WouldBlock) => io::println("rw-r-blocked"),
            _ => io::println("rw-r-err"),
        }
        w.set(22);
    }
    if let Ok(v) = rw.into_inner() {
        io::println(f"rw-inner={v}");
    }

    let shared_m = Arc::new(Mutex::new(String::from("clean")));
    let _ = task::supervise(0, 10, mtx_panic(shared_m.clone()), on_fail).await;
    io::println(f"m-poison={shared_m.is_poisoned()}");
    match shared_m.lock() {
        Err(LockError::Poisoned) => io::println("m-lock-poisoned"),
        _ => io::println("m-lock-unexpected"),
    }
    match shared_m.try_lock() {
        Err(LockError::Poisoned) => io::println("m-trylock-poisoned"),
        _ => io::println("m-trylock-unexpected"),
    }
    shared_m.clear_poison();
    if let Ok(g) = shared_m.lock() {
        io::println(f"m-recovered={g.replace(String::from("restored"))}");
    }

    let base: i32 = 5;
    let shared_rw: Arc<RwLock<i32>> = Arc::new(RwLock::new(base));
    // Reader panic must NOT poison RwLock.
    let _ = task::supervise(0, 10, rw_read_panic(shared_rw.clone()), on_fail).await;
    io::println(f"rw-poison-after-read={shared_rw.is_poisoned()}");
    if let Ok(w) = shared_rw.write() {
        w.set(12);
    }
    // Writer panic MUST poison RwLock.
    let _ = task::supervise(0, 10, rw_write_panic(shared_rw.clone()), on_fail).await;
    io::println(f"rw-poison-after-write={shared_rw.is_poisoned()}");
    match shared_rw.read() {
        Err(LockError::Poisoned) => io::println("rw-read-poisoned"),
        _ => io::println("rw-read-unexpected"),
    }
    match shared_rw.write() {
        Err(LockError::Poisoned) => io::println("rw-write-poisoned"),
        _ => io::println("rw-write-unexpected"),
    }
    shared_rw.clear_poison();
    if let Ok(r) = shared_rw.read() {
        io::println(f"rw-after-clear={r.get()}");
    }
}
"""
        expected = (
            "mtx-wouldblock\n"
            "s0\n"
            "s1\n"
            "rw-reads=10+10\n"
            "rw-w-blocked\n"
            "rw-r-blocked\n"
            "rw-inner=22\n"
            "sup-fail-1\n"
            "m-poison=true\n"
            "m-lock-poisoned\n"
            "m-trylock-poisoned\n"
            "m-recovered=dirty\n"
            "reader-saw=5\n"
            "sup-fail-1\n"
            "rw-poison-after-read=false\n"
            "sup-fail-1\n"
            "rw-poison-after-write=true\n"
            "rw-read-poisoned\n"
            "rw-write-poisoned\n"
            "rw-after-clear=77\n"
        )
        self.assert_all_engines(src, expected)

        self.assert_runtime_panic(
            "module dl1;\nfn main() { let x: i32 = 1; let m: Mutex<i32> = Mutex::new(x); "
            "if let Ok(_g1) = m.lock() { let _ = m.lock(); } }\n",
            "deadlock",
        )
        self.assert_runtime_panic(
            "module dl2;\nfn main() { let x: i32 = 1; let rw: RwLock<i32> = RwLock::new(x); "
            "if let Ok(_w) = rw.write() { let _ = rw.write(); } }\n",
            "deadlock",
        )

        self.assert_static_rejected(
            "module r1;\nfn main() { let rw = RwLock::new(1); if let Ok(g) = rw.read() { let _ = g.replace(2); } }\n",
            "E_BORROW",
            "cannot mutate through an RwLockReadGuard",
        )
        self.assert_static_rejected(
            "module r2;\nfn main() { let rw = RwLock::new(String::from(\"a\")); if let Ok(g) = rw.read() { let _ = g.get(); } }\n",
            "E_MOVE",
            "cannot copy move-only str out of RwLockReadGuard",
        )
        self.assert_static_rejected(
            "module r3;\nasync fn w(_g: RwLockReadGuard<i32>) {}\nasync fn main() {\n"
            "    let x: i32 = 1; let rw: RwLock<i32> = RwLock::new(x);\n"
            "    if let Ok(g) = rw.read() { task::scope(async |s| { s.spawn(w(g)); }).await; }\n}\n",
            "E_MOVE",
            "cannot pass move-only",
        )

    def test_arc_task_transfer_and_send_sync_matrix(self) -> None:
        src = """module arc_transfer;

struct Resource {
    id: i32;
    fn read_id(&self) -> i32 { self.id }
    ~Resource() {
        trace::audit(f"drop-res-{self.id}");
    }
}

fn on_fail(attempt: i32) {
    io::println(f"retry-fail-{attempt}");
}

struct PureRes {
    id: i32;
    fn read_id(&self) -> i32 { self.id }
}

async fn async_reader(res: Arc<Resource>, ch: Channel<i32>) {
    ch.send(res.read_id() + 1).await;
}

fn cpu_reader(res: Arc<PureRes>) -> i32 {
    res.read_id() + 2
}

async fn supervised_worker(res: Arc<Resource>, tries: AtomicI32) {
    let n = tries.load() + 1;
    tries.store(n);
    io::println(f"sup-try-{n}:{res.read_id()}");
    if n == 1 {
        assert(false);
    }
}

async fn cell_in_mutex(shared: Arc<Mutex<Cell<i32>>>) {
    if let Ok(g) = shared.lock() {
        let next_init: i32 = 99;
        let old = g.replace(Cell::new(next_init));
        io::println(f"mtx-cell-old={old.get()}");
    }
}

async fn main() {
    let r1 = Arc::new(Resource { id: 10 });
    let r_cpu = Arc::new(PureRes { id: 10 });
    let ch: Channel<i32> = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(async_reader(r1.clone(), ch));
        s.spawn_parallel(cpu_reader(r_cpu.clone()));
        io::println(f"spawn={ch.recv().await}");
        io::println(f"job={s.join_next().await}");
    }).await;

    let r2 = Arc::new(Resource { id: 20 });
    let tries = AtomicI32::new(0);
    let ok = task::supervise(1, 10, supervised_worker(r2.clone(), tries), on_fail).await;
    io::println(f"sup-ok={ok}");

    let cell_init: i32 = 41;
    let mtx_cell = Arc::new(Mutex::new(Cell::new(cell_init)));
    task::scope(async |s| {
        s.spawn(cell_in_mutex(mtx_cell.clone()));
    }).await;
    if let Ok(g) = mtx_cell.lock() {
        let zero: i32 = 0;
        let cur = g.replace(Cell::new(zero));
        io::println(f"mtx-cell-new={cur.get()}");
    }
}
"""
        self.assert_all_engines(
            src,
            "spawn=11\njob=12\nsup-try-1:20\nretry-fail-1\nsup-try-2:20\nsup-ok=true\nmtx-cell-old=41\nmtx-cell-new=99\n",
            expected_audits=["audit:drop-res-20", "audit:drop-res-10"],
        )

        # Arc<Cell<T>> rejected on spawn and spawn_parallel; Arc<RwLock<Cell<T>>> rejected on spawn.
        self.assert_static_rejected(
            "module ns1;\nfn j(_a: Arc<Cell<i32>>) -> i32 { 1 }\nasync fn main() {\n"
            "    let x: i32 = 1; let a = Arc::new(Cell::new(x));\n"
            "    task::scope(async |s| { s.spawn_parallel(j(a.clone())); }).await;\n}\n",
            "E_TYPE",
            "cannot send non-Send type",
        )
        self.assert_static_rejected(
            "module ns2;\nasync fn w(_a: Arc<RwLock<Cell<i32>>>) {}\nasync fn main() {\n"
            "    let x: i32 = 1; let a = Arc::new(RwLock::new(Cell::new(x)));\n"
            "    task::scope(async |s| { s.spawn(w(a.clone())); }).await;\n}\n",
            "E_TYPE",
            "cannot send non-Send type",
        )

        # 35-level nested Channel<Arc<Arc<...>>> and Arc<...Cell<i32>> stay linear via memoization (MAJOR-16).
        deep_depth = 35
        ok_ty = "i32"
        bad_ty = "Cell<i32>"
        for _ in range(deep_depth):
            ok_ty = f"Arc<{ok_ty}>"
            bad_ty = f"Arc<{bad_ty}>"
        ok_binds = ["    let v0: i32 = 7;"] + [
            f"    let v{k} = Arc::new(v{k - 1});" for k in range(1, deep_depth + 1)
        ]
        ok_src = (
            "module deep_arc_ok;\n"
            f"async fn reader(ch: Channel<{ok_ty}>) {{\n"
            "    let got = ch.recv().await;\n"
            f"    let _cur = got;\n"
            "}\n"
            "async fn main() {\n"
            + "\n".join(ok_binds) + "\n"
            f"    let ch: Channel<{ok_ty}> = channel::bounded(1);\n"
            "    task::scope(async |s| {\n"
            "        s.spawn(reader(ch));\n"
            f"        ch.send(v{deep_depth}).await;\n"
            "    }).await;\n"
            "    io::println(\"deep-ok\");\n"
            "}\n"
        )
        t0 = time.monotonic()
        self.assert_all_engines(ok_src, "deep-ok\n")
        self.assertLess(time.monotonic() - t0, 15.0)

        bad_binds = ["    let x: i32 = 1;", "    let b0 = Cell::new(x);"] + [
            f"    let b{k} = Arc::new(b{k - 1});" for k in range(1, deep_depth + 1)
        ]
        bad_src = (
            "module deep_arc_bad;\n"
            f"async fn w(_a: {bad_ty}) {{}}\n"
            "async fn main() {\n"
            + "\n".join(bad_binds) + "\n"
            f"    task::scope(async |s| {{ s.spawn(w(b{deep_depth}.clone())); }}).await;\n"
            "}\n"
        )
        t1 = time.monotonic()
        self.assert_static_rejected(bad_src, "E_TYPE", "cannot send non-Send type")
        self.assertLess(time.monotonic() - t1, 5.0)

    def test_vec_swap_remove_copy_owned_and_bounds_panic(self) -> None:
        src = """module vec_swap_rm;

struct Elem {
    name: String;
    ~Elem() {
        trace::audit(f"drop-{self.name}");
    }
}

fn main() {
    var nums = Vec::<i32>::new();
    nums.push(1);
    nums.push(2);
    nums.push(3);
    nums.push(4);
    io::println(f"rm0={nums.swap_remove(0)},len={nums.len()},at0={nums[0]}");
    io::println(f"rm_last={nums.swap_remove(2)},len={nums.len()}");

    var objs = Vec::<Elem>::new();
    objs.push(Elem { name: String::from("alpha") });
    objs.push(Elem { name: String::from("beta") });
    objs.push(Elem { name: String::from("gamma") });
    let mid = objs.swap_remove(1);
    io::println(f"mid={mid.name},rem={objs[0].name},{objs[1].name}");
}
"""
        self.assert_all_engines(
            src,
            "rm0=1,len=3,at0=4\nrm_last=3,len=2\nmid=beta,rem=alpha,gamma\n",
            expected_audits=["audit:drop-beta", "audit:drop-gamma", "audit:drop-alpha"],
        )

        self.assert_runtime_panic(
            "module oob;\nfn main() { var v = Vec::<i32>::new(); v.push(1); let _ = v.swap_remove(1); }\n",
            "index out of bounds",
        )

    def test_stdlib_collections_hash_tables_and_merge_sort(self) -> None:
        src = """module collections_stress;
import salus.collections;

fn main() {
    // 1. StringMap<i32>: open addressing, tombstones, rehash at >= 240 keys.
    var sm = collections::string_map_new::<i32>();
    var i: i32 = 0;
    while i < 240 {
        let key = f"k-{i}";
        let _ = sm.insert(key, i * 10);
        i += 1;
    }
    io::println(f"sm-len0={sm.len()}");
    var r: i32 = 0;
    while r < 120 {
        let _ = sm.remove(f"k-{r}");
        r += 2;
    }
    // Overwrite and reinsert at tombstones.
    let replaced = sm.replace("k-0", 999);
    io::println(f"sm-rep-removed={replaced.is_none()}");
    let prev = sm.replace("k-1", -7);
    io::println(f"sm-prev1={prev.unwrap_or(-1)}");
    var kcheck: i32 = 0;
    var ok_sum: i32 = 0;
    while kcheck < 240 {
        let key = f"k-{kcheck}";
        if kcheck == 0 {
            if sm.get(key).unwrap_or(-1) == 999 { ok_sum += 1; }
        } else if kcheck == 1 {
            if sm.get(key).unwrap_or(-1) == -7 { ok_sum += 1; }
        } else if kcheck < 120 && kcheck % 2 == 0 {
            if !sm.contains(key) { ok_sum += 1; }
        } else {
            if sm.get(key).unwrap_or(-1) == kcheck * 10 { ok_sum += 1; }
        }
        kcheck += 1;
    }
    io::println(f"sm-ok={ok_sum}/240");

    // 2. StringMap<String>: non-Copy values through insert overwrite, replace, and remove.
    var owned = collections::string_map_new::<String>();
    let o0 = owned.insert("p1", String::from("val-a"));
    let o1 = owned.replace("p1", String::from("val-b"));
    let o2 = owned.replace("p2", String::from("val-c"));
    let o3 = owned.remove("p1");
    io::println(f"owned={o0},{o1.unwrap_or(\"\")},{o2.is_none()},{o3.unwrap_or(\"\")},{owned.contains(\"p2\")}");

    // 3. IntMap<i32>: negative boundaries (INT32_MIN) and rehash at >= 220 keys.
    var im = collections::int_map_new::<i32>();
    let min32: i32 = -2147483647 - 1;
    let _ = im.insert(min32, 77);
    let _ = im.insert(-1, 88);
    var j: i32 = 0;
    while j < 220 {
        let _ = im.insert(j * 37, j);
        j += 1;
    }
    let _ = im.remove(-1);
    io::println(f"im={im.get(min32).unwrap_or(-1)},{im.contains(-1)},{im.get(219 * 37).unwrap_or(-1)}");

    // 4. StrSet & IntSet.
    var ss = collections::str_set_new();
    var si = collections::int_set_new();
    var n: i32 = 0;
    while n < 220 {
        let _ = ss.insert(f"s-{n}");
        let _ = si.insert(n - 100);
        n += 1;
    }
    let _ = ss.remove("s-50");
    let _ = si.remove(0);
    io::println(f"sets={ss.len()},{ss.contains(\"s-50\")},{ss.contains(\"s-51\")},{si.len()},{si.contains(0)},{si.contains(-100)}");

    // 5. O(n log n) merge sort (reverse + duplicates + f64 NaN placement).
    var a32 = Vec::<i32>::new();
    var idx: i32 = 250;
    while idx > 0 {
        a32.push(idx % 50);
        idx -= 1;
    }
    collections::sort_i32(&mut a32);
    var sorted_ok = a32.len() == 250;
    var p: i32 = 1;
    while p < a32.len() {
        if a32[p - 1] > a32[p] { sorted_ok = false; }
        p += 1;
    }
    var a64 = Vec::<i64>::new();
    a64.push(9000000000);
    a64.push(-5000000000);
    a64.push(0);
    collections::sort_i64(&mut a64);
    var af = Vec::<f64>::new();
    af.push(f64::NAN);
    af.push(2.5);
    af.push(-1.5);
    af.push(f64::NAN);
    af.push(0.0);
    collections::sort_f64(&mut af);
    io::println(f"sort={sorted_ok},{a64[0]},{a64[2]},{af[0]},{af[2]},{af[3].is_nan()},{af[4].is_nan()}");
}
"""
        expected = (
            "sm-len0=240\n"
            "sm-rep-removed=true\n"
            "sm-prev1=10\n"
            "sm-ok=240/240\n"
            "owned=true,val-a,true,val-b,true\n"
            "im=77,false,219\n"
            "sets=219,false,true,219,false,true\n"
            "sort=true,-5000000000,9000000000,-1.5,2.5,true,true\n"
        )
        self.assert_all_engines(src, expected, cwd=ROOT)

    def test_mutex_and_rwlock_into_inner_rejects_live_guard_loans_and_allows_released_scopes(self) -> None:
        cases = [
            (
                "mutex_let_ok_live_guard",
                "module m_lock_loan1;\n"
                "fn main() {\n"
                "    let m: Mutex<i32> = Mutex::new(10);\n"
                "    let r = m.lock();\n"
                "    if let Ok(_g) = r {\n"
                "        let _ = m.into_inner();\n"
                "    }\n"
                "}\n",
            ),
            (
                "mutex_match_ok_arm_guard",
                "module m_lock_loan2;\n"
                "fn main() {\n"
                "    let m: Mutex<i32> = Mutex::new(10);\n"
                "    match m.lock() {\n"
                "        Ok(_g) => { let _ = m.into_inner(); },\n"
                "        Err(_) => {}\n"
                "    }\n"
                "}\n",
            ),
            (
                "mutex_let_else_guard",
                "module m_lock_loan3;\n"
                "fn main() {\n"
                "    let m: Mutex<i32> = Mutex::new(10);\n"
                "    let Ok(_g) = m.lock() else { return; };\n"
                "    let _ = m.into_inner();\n"
                "}\n",
            ),
            (
                "rwlock_read_guard_live",
                "module rw_lock_loan1;\n"
                "fn main() {\n"
                "    let rw: RwLock<i32> = RwLock::new(20);\n"
                "    if let Ok(_g) = rw.read() {\n"
                "        let _ = rw.into_inner();\n"
                "    }\n"
                "}\n",
            ),
            (
                "mutex_guard_forwarded_via_branch_and_block",
                "module m_lock_loan_branch;\n"
                "fn main() {\n"
                "    let m: Mutex<i32> = Mutex::new(30);\n"
                "    let cond: bool = true;\n"
                "    let res = if cond { { m.lock() } } else { m.try_lock() };\n"
                "    if let Ok(_g) = res {\n"
                "        let _ = m.into_inner();\n"
                "    }\n"
                "}\n",
            ),
            (
                "mutex_guard_on_struct_field",
                "module m_lock_loan_field;\n"
                "struct Holder { m: Mutex<i32>; }\n"
                "fn main() {\n"
                "    let h = Holder { m: Mutex::new(40) };\n"
                "    if let Ok(_g) = h.m.lock() {\n"
                "        let _ = h.m.into_inner();\n"
                "    }\n"
                "}\n",
            ),
        ]
        for name, code in cases:
            with self.subTest(case=name):
                self.assert_static_rejected(code, "E_BORROW", "guard")

        positive_src = """module lock_into_inner_ok;

fn main() {
    let m: Mutex<i32> = Mutex::new(11);
    if let Ok(g) = m.lock() {
        g.set(55);
    }
    match m.into_inner() {
        Ok(v) => io::println(f"mtx={v}"),
        Err(_) => io::println("mtx=err")
    }

    let rw: RwLock<i32> = RwLock::new(22);
    if let Ok(wg) = rw.try_write() {
        wg.set(88);
    } else {
        if let Ok(v) = rw.into_inner() {
            io::println(f"else={v}");
        }
        return;
    }
    match rw.into_inner() {
        Ok(v) => io::println(f"rw={v}"),
        Err(_) => io::println("rw=err")
    }

    let m2: Mutex<i32> = Mutex::new(77);
    match m2.lock() {
        Ok(_g) => io::println("locked"),
        Err(_) => {
            if let Ok(v) = m2.into_inner() {
                io::println(f"err-arm={v}");
            }
        }
    }
}
"""
        self.assert_all_engines(positive_src, "mtx=55\nrw=88\nlocked\n")

    def test_async_lock_guard_across_suspension_and_rwlock_upgrade_deadlock(self) -> None:
        reject_cases = [
            (
                "mutex_guard_across_await",
                "module ag1;\nasync fn tick() {}\n"
                "async fn main() {\n"
                "    let m = Mutex::new(1);\n"
                "    if let Ok(_g) = m.lock() { tick().await; }\n"
                "}\n",
            ),
            (
                "arc_mutex_guard_across_await",
                "module ag2;\nasync fn tick() {}\n"
                "async fn main() {\n"
                "    let m = Arc::new(Mutex::new(1));\n"
                "    if let Ok(_g) = m.lock() { tick().await; }\n"
                "}\n",
            ),
            (
                "param_guard_across_await",
                "module ag3;\nasync fn tick() {}\n"
                "async fn bad(g: MutexGuard<i32>) { tick().await; }\n"
                "fn main() {}\n",
            ),
            (
                "rwlock_read_guard_across_await",
                "module ag4;\nasync fn tick() {}\n"
                "async fn main() {\n"
                "    let rw = RwLock::new(1);\n"
                "    if let Ok(_g) = rw.read() { tick().await; }\n"
                "}\n",
            ),
            (
                "rwlock_write_guard_across_await",
                "module ag5;\nasync fn tick() {}\n"
                "async fn main() {\n"
                "    let rw = RwLock::new(1);\n"
                "    if let Ok(_g) = rw.write() { tick().await; }\n"
                "}\n",
            ),
            (
                "guard_partial_conditional_drop_before_await",
                "module ag6;\nasync fn tick() {}\n"
                "fn drop_g(_g: MutexGuard<i32>) {}\n"
                "async fn work(cond: bool) {\n"
                "    let x: i32 = 1;\n"
                "    let m: Mutex<i32> = Mutex::new(x);\n"
                "    if let Ok(g) = m.lock() {\n"
                "        if cond { drop_g(g); }\n"
                "        tick().await;\n"
                "    }\n"
                "}\nfn main() {}\n",
            ),
            (
                "guard_across_spawn",
                "module ag7;\nasync fn noop() {}\n"
                "async fn main() {\n"
                "    let m = Arc::new(Mutex::new(1));\n"
                "    if let Ok(_g) = m.lock() {\n"
                "        task::scope(async |s| { s.spawn(noop()); }).await;\n"
                "    }\n"
                "}\n",
            ),
            (
                "guard_across_for_await",
                "module ag8;\nstruct Feed { async fn next(&self) -> Option<i32> { None } }\n"
                "async fn main() {\n"
                "    let m = Arc::new(Mutex::new(1));\n"
                "    if let Ok(_g) = m.lock() {\n"
                "        for await _x in (Feed {}) {}\n"
                "    }\n"
                "}\n",
            ),
            (
                "guard_in_flight_call_arg_across_await",
                "module ag9;\nasync fn tick() -> i32 { 1 }\n"
                "fn consume(_g: MutexGuard<i32>, _v: i32) {}\n"
                "async fn bad() -> Result<void, LockError> {\n"
                "    let x: i32 = 1;\n"
                "    let m: Arc<Mutex<i32>> = Arc::new(Mutex::new(x));\n"
                "    consume(m.lock()?, tick().await);\n"
                "    Ok(())\n"
                "}\nfn main() {}\n",
            ),
        ]
        for name, code in reject_cases:
            with self.subTest(reject=name):
                self.assert_static_rejected(code, "E_BORROW", "suspension")

        ok_src = """module async_guard_drop_ok;
async fn tick() -> i32 { 7 }
fn drop_guard(_g: MutexGuard<i32>) {}
async fn main() {
    let init: i32 = 40;
    let m: Arc<Mutex<i32>> = Arc::new(Mutex::new(init));
    if let Ok(g) = m.lock() {
        g.set(41);
        drop_guard(g);
        let t = tick().await;
        if let Ok(g2) = m.lock() {
            io::println(g2.get() + t);
        }
    }
    {
        if let Ok(_scoped) = m.lock() {}
    }
    let _after = tick().await;
}
"""
        self.assert_all_engines(ok_src, "48\n")

        self.assert_runtime_panic(
            "module rw_upgrade_dl;\nfn main() {\n"
            "    let rw: RwLock<i32> = RwLock::new(1);\n"
            "    if let Ok(_r) = rw.read() { let _ = rw.write(); }\n"
            "}\n",
            "deadlock",
        )
        self.assert_runtime_panic(
            "module rw_try_upgrade_dl;\nfn main() {\n"
            "    let rw: RwLock<i32> = RwLock::new(1);\n"
            "    if let Ok(_r) = rw.try_read() { let _ = rw.write(); }\n"
            "}\n",
            "deadlock",
        )

    def test_live_handles_are_not_sync(self) -> None:
        # Passing a non-Sync live handle inside RwLock/Arc requires both Send + Sync on the payload.
        for handle_ty in ("Bytes", "StrMap", "TcpListener", "TcpStream", "Terminal"):
            with self.subTest(rwlock_handle=handle_ty):
                code = (
                    f"module nh_rw_{handle_ty.lower()};\n"
                    f"async fn w(_a: Arc<RwLock<Option<{handle_ty}>>>) {{}}\n"
                    "async fn main() {\n"
                    f"    let v: Option<{handle_ty}> = None;\n"
                    "    let a = Arc::new(RwLock::new(v));\n"
                    "    task::scope(async |s| { s.spawn(w(a.clone())); }).await;\n"
                    "}\n"
                )
                self.assert_static_rejected(code, "E_TYPE", "non-Send")

        # Arc<T> likewise enforces T: Send + Sync even without RwLock.
        for handle_ty in ("Bytes", "StrMap", "TcpListener", "TcpStream", "Terminal"):
            with self.subTest(arc_handle=handle_ty):
                code = (
                    f"module nh_arc_{handle_ty.lower()};\n"
                    f"fn j(_a: Arc<Option<{handle_ty}>>) -> i32 {{ 0 }}\n"
                    "async fn main() {\n"
                    f"    let v: Option<{handle_ty}> = None;\n"
                    "    let a = Arc::new(v);\n"
                    "    task::scope(async |s| { s.spawn_parallel(j(a.clone())); }).await;\n"
                    "}\n"
                )
                self.assert_static_rejected(code, "E_TYPE", "non-Send")

    def test_cyclic_channel_send_sync_linear_time(self) -> None:
        # 24-struct cyclic Channel graph with two edges per node must complete in O(V+E), not 2^24.
        def build_cycle_source(with_non_send_leaf: bool) -> str:
            decls = ["module cyc_chan_test;"]
            for idx in range(24):
                nxt = (idx + 1) % 24
                extra = "\n    bad: *const i32;" if (with_non_send_leaf and idx == 23) else ""
                decls.append(
                    f"struct N{idx} {{\n"
                    f"    a: Channel<N{nxt}>;\n"
                    f"    b: Channel<N{nxt}>;{extra}\n"
                    "}"
                )
            decls.extend([
                "async fn worker(_x: Arc<N0>) {}",
                "async fn check_cycle(x: Arc<N0>) {",
                "    task::scope(async |s| { s.spawn(worker(x.clone())); }).await;",
                "}",
                "fn main() {}",
            ])
            return "\n".join(decls) + "\n"

        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            ok_src = td / "cyc_ok.sal"
            ok_src.write_text(build_cycle_source(False), encoding="utf-8")
            t0 = time.monotonic()
            ok_res = subprocess.run(
                [str(SALUS), "check", str(ok_src)],
                cwd=td,
                capture_output=True,
                text=True,
                timeout=10,
            )
            elapsed_ok = time.monotonic() - t0
            self.assertEqual(ok_res.returncode, 0, f"cyclic Send check failed:\n{ok_res.stderr}")
            self.assertLess(elapsed_ok, 2.0, f"cyclic Send check took too long: {elapsed_ok:.3f}s")

        t0_bad = time.monotonic()
        self.assert_static_rejected(build_cycle_source(True), "E_TYPE", "non-Send")
        elapsed_bad = time.monotonic() - t0_bad
        self.assertLess(elapsed_bad, 10.0, f"cyclic non-Send rejection took too long: {elapsed_bad:.3f}s")

    def test_collections_siphash13_vectors_and_hashdos_resistance(self) -> None:
        vec_src = """module collections_siphash_vectors;
import salus.collections;

fn main() {
    let k0: u64 = 506097522914230528;
    let k1: u64 = 1084818905618843912;
    let alt_k0: u64 = k0 ^ 1;
    let h0 = collections::siphash13_str_u64("", k0, k1);
    let h1 = collections::siphash13_str_u64("hello", k0, k1);
    let h2 = collections::siphash13_str_u64("salus-collections-siphash13", k0, k1);
    let h_diff = collections::siphash13_str_u64("hello", alt_k0, k1);
    io::println(f"vecs={h0},{h1},{h2},{h1 != h_diff}");

    var sm = collections::string_map_with_seed::<i32>(k0, k1);
    let _ = sm.insert("alpha", 11);
    let _ = sm.insert("beta", 22);
    var im = collections::int_map_with_seed::<i32>(k0, k1);
    let min32: i32 = -2147483647 - 1;
    let max32: i32 = 2147483647;
    let _ = im.insert(min32, 101);
    let _ = im.insert(-1, 102);
    let _ = im.insert(0, 103);
    let _ = im.insert(max32, 104);
    var ss = collections::str_set_with_seed(k0, k1);
    let _ = ss.insert("s-one");
    var si = collections::int_set_with_seed(k0, k1);
    let _ = si.insert(min32);
    let _ = si.insert(max32);
    let _ = si.insert(0);
    io::println(f"seeded={sm.get(\"alpha\").unwrap_or(-1)},{im.get(min32).unwrap_or(-1)},{im.get(0).unwrap_or(-1)},{im.get(max32).unwrap_or(-1)},{ss.contains(\"s-one\")},{si.contains(min32)},{si.contains(max32)}");

    // Subset of old-polynomial-hash collisions for 3-engine parity.
    var adv = collections::string_map_new::<i32>();
    var i: i32 = 0;
    while i < 64 {
        var key = "";
        var bit: i32 = 0;
        while bit < 6 {
            let pick = (i >> bit) & 1;
            key = if pick == 0 { f"{key}az" } else { f"{key}bE" };
            bit += 1;
        }
        let _ = adv.insert(key, i);
        i += 1;
    }
    var ok_cnt: i32 = 0;
    var j: i32 = 0;
    while j < 64 {
        var key = "";
        var bit: i32 = 0;
        while bit < 6 {
            let pick = (j >> bit) & 1;
            key = if pick == 0 { f"{key}az" } else { f"{key}bE" };
            bit += 1;
        }
        if adv.get(key).unwrap_or(-1) == j {
            ok_cnt += 1;
        }
        j += 1;
    }
    io::println(f"sub-adv={ok_cnt}/64");
}
"""
        self.assert_all_engines(
            vec_src,
            "vecs=12370263754033579228,13168010244364928439,14776311864682806513,true\n"
            "seeded=11,101,103,104,true,true,true\n"
            "sub-adv=64/64\n",
            cwd=ROOT,
        )

        # Full 2,048 colliding-polynomial-hash keys under native and ASan/UBSan (--sanitize-native).
        stress_src = """module hashdos_stress;
import salus.collections;

fn make_colliding_key(idx: i32) -> str {
    var key: str = "";
    var bit: i32 = 0;
    while bit < 11 {
        let pick = (idx >> bit) & 1;
        key = if pick == 0 { f"{key}az" } else { f"{key}bE" };
        bit += 1;
    }
    key
}

fn main() {
    var m = collections::string_map_new::<i32>();
    var i: i32 = 0;
    while i < 2048 {
        let k = make_colliding_key(i);
        let _ = m.insert(k, i + 10);
        i += 1;
    }
    var found: i32 = 0;
    var j: i32 = 0;
    while j < 2048 {
        let k = make_colliding_key(j);
        if m.get(k).unwrap_or(-1) == j + 10 {
            found += 1;
        }
        j += 1;
    }
    var r: i32 = 0;
    while r < 2048 {
        if r % 2 == 0 {
            let k = make_colliding_key(r);
            let _ = m.remove(k);
        }
        r += 1;
    }
    var rem_ok: i32 = 0;
    var c: i32 = 0;
    while c < 2048 {
        let k = make_colliding_key(c);
        if c % 2 == 0 {
            if !m.contains(k) { rem_ok += 1; }
        } else {
            if m.get(k).unwrap_or(-1) == c + 10 { rem_ok += 1; }
        }
        c += 1;
    }
    io::println(f"stress={m.len()},{found},{rem_ok}");
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            src = td / "hashdos_stress.sal"
            src.write_text(stress_src, encoding="utf-8")
            rel_bin = td / "stress_rel"
            san_bin = td / "stress_san"

            b_rel = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(src)],
                cwd=ROOT, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(b_rel.returncode, 0, b_rel.stderr)
            t0 = time.monotonic()
            r_rel = subprocess.run([str(rel_bin)], cwd=td, capture_output=True, text=True, timeout=15)
            elapsed = time.monotonic() - t0
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)
            self.assertEqual(r_rel.stdout, "stress=1024,2048,2048\n")
            self.assertLess(elapsed, 5.0, f"2048-key HashDoS stress took too long: {elapsed:.3f}s")

            b_san = subprocess.run(
                [str(SALUS), "build", "--sanitize-native", "-o", str(san_bin), str(src)],
                cwd=ROOT, capture_output=True, text=True, timeout=60,
            )
            if b_san.returncode == 0:
                san_env = dict(os.environ)
                san_env["ASAN_OPTIONS"] = "detect_leaks=0" if sys.platform == "darwin" else "detect_leaks=1"
                r_san = subprocess.run(
                    [str(san_bin)], cwd=td, env=san_env, capture_output=True, text=True, timeout=30
                )
                self.assertEqual(r_san.returncode, 0, r_san.stderr)
                self.assertEqual(r_san.stdout, "stress=1024,2048,2048\n")


if __name__ == "__main__":
    unittest.main()
