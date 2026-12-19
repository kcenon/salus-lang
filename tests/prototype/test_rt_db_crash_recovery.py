#!/usr/bin/env python3
"""Unit R4 tests: durable transactional SQLite WAL storage C ABI (salus_rt_db_*),
real SIGKILL crash recovery without duplicate external effects (CL-29), and
guarded kcenon::database adapter syntax.
"""
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SHIM_C = ROOT / "stdlib/salus/sqlite_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_database_adapter.cpp"


def find_cc():
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


WRITER_BEFORE_SIGKILL_SAL = """
module writer_crash_proc;
import salus.db;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    if db::backend_name() != "standalone-sqlite3" {
        return 10;
    }
    let db_path: str = env::arg(0);
    let ready_file: str = env::arg(1);

    let h: i32 = db::open_wal(db_path);
    if h < 1 {
        return 11;
    }

    // Transaction 1 (COMMITTED): key-done -> DONE, key-pending -> PENDING.
    if db::begin(h) != 0 { return 12; }
    if db::journal_append(h, "msg-001", "ADT^A01|pat-1", 1000) != 1 { return 13; }
    if db::journal_mark_done(h, "msg-001") != 0 { return 14; }
    if db::journal_append(h, "msg-002", "ADT^A08|pat-2", 1001) != 1 { return 15; }
    if db::commit(h) != 0 { return 16; }

    // Transaction 2 (UNCOMMITTED): insert msg-uncommitted and wait for SIGKILL.
    if db::begin(h) != 0 { return 17; }
    if db::journal_append(h, "msg-uncommitted", "SHOULD_ROLLBACK", 1002) != 1 { return 18; }
    let _w: i32 = fs::write_text(ready_file, "READY_FOR_SIGKILL");

    // Block in a side-effecting loop waiting for SIGKILL (never commits Transaction 2).
    while fs::exists(ready_file) {
        let _p: i32 = db::journal_pending_count(h);
    }
    let _rb: i32 = db::rollback(h);
    let _cl: i32 = db::close(h);
    return 19;
}
"""

RECOVERY_AFTER_SIGKILL_SAL = """
module recovery_proc;
import salus.db;
import salus.env;

export fn main() -> i32 {
    let db_path: str = env::arg(0);
    let h: i32 = db::open_wal(db_path);
    if h < 1 {
        return 30;
    }

    // Committed entries must survive SIGKILL.
    if db::journal_state(h, "msg-001") != db::journal_done() { return 31; }
    if db::journal_state(h, "msg-002") != db::journal_pending() { return 32; }

    // Uncommitted entry from the killed process must be rolled back.
    if db::journal_state(h, "msg-uncommitted") != db::journal_missing() { return 33; }

    if db::journal_pending_count(h) != 1 { return 34; }
    if db::journal_done_count(h) != 1 { return 35; }

    // CL-29 idempotency: replaying msg-001 or msg-002 must return 0 (duplicate -> no duplicate effect).
    if db::journal_append(h, "msg-001", "DUP", 2000) != 0 { return 36; }
    if db::journal_append(h, "msg-002", "DUP", 2001) != 0 { return 37; }

    // Complete pending entry msg-002 inside a committed transaction.
    if db::begin(h) != 0 { return 38; }
    if db::journal_mark_done(h, "msg-002") != 0 { return 39; }
    if db::commit(h) != 0 { return 40; }

    if db::journal_pending_count(h) != 0 { return 41; }
    if db::journal_done_count(h) != 2 { return 42; }

    // Explicit rollback verification.
    if db::begin(h) != 0 { return 43; }
    if db::journal_append(h, "msg-rolled-back", "TEMP", 2002) != 1 { return 44; }
    if db::rollback(h) != 0 { return 45; }
    if db::journal_state(h, "msg-rolled-back") != db::journal_missing() { return 46; }

    // CL-xx: get_checked distinguishes empty value "", non-empty value, missing key, and invalid handle.
    if db::put(h, "k-empty", "", 2003) != 0 { return 52; }
    if db::put(h, "k-val", "payload-1", 2004) != 0 { return 53; }
    match db::get_checked(h, "k-empty") {
        Ok(opt) => match opt {
            Some(v) => { if v != "" { return 54; } },
            None => { return 55; },
        },
        Err(_) => { return 56; },
    }
    match db::get_checked(h, "k-val") {
        Ok(opt) => match opt {
            Some(v) => { if v != "payload-1" { return 57; } },
            None => { return 58; },
        },
        Err(_) => { return 59; },
    }
    match db::get_checked(h, "k-never-existed") {
        Ok(opt) => match opt {
            Some(_) => { return 60; },
            None => {},
        },
        Err(_) => { return 61; },
    }

    if db::close(h) != 0 { return 47; }
    // Generational handle ABA guard: reopening reuses slot with a new generation;
    // the closed handle `h` must remain invalid, and get_checked/journal_list_pending return Err.
    let h2: i32 = db::open_wal(db_path);
    if h2 < 1 || h2 == h { return 48; }
    if db::count(h) >= 0 { return 49; }
    if db::close(h) >= 0 { return 50; }
    match db::get_checked(h, "k-val") {
        Ok(_) => { return 62; },
        Err(e) => { if e.code >= 0 { return 63; } },
    }
    match db::journal_list_pending(h) {
        Ok(_) => { return 64; },
        Err(e) => { if e.code >= 0 { return 65; } },
    }
    if db::close(h2) != 0 { return 51; }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""


MULTI_BOUNDARY_SAL = """
module multi_boundary_crash;
import salus.db;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    if db::backend_name() != "standalone-sqlite3" {
        return 10;
    }
    let mode: str = env::arg(0);
    let db_path: str = env::arg(1);

    let h: i32 = db::open_wal(db_path);
    if h < 1 { return 11; }

    if mode == "commit-pending-then-crash" {
        let ready_file: str = env::arg(2);
        if db::begin(h) != 0 { return 12; }
        if db::journal_append(h, "msg-p1", "ADT^A01|pat-p1", 1000) != 1 { return 13; }
        if db::commit(h) != 0 { return 14; }

        if db::begin(h) != 0 { return 15; }
        if db::journal_append(h, "msg-p2", "UNCOMMITTED_APPEND", 1001) != 1 { return 16; }
        let _w: i32 = fs::write_text(ready_file, "READY_1");
        while fs::exists(ready_file) {
            let _p: i32 = db::journal_pending_count(h);
        }
        return 17;
    }

    if mode == "uncommitted-mark-done-crash" {
        let ready_file: str = env::arg(2);
        if db::journal_state(h, "msg-p1") != db::journal_pending() { return 21; }
        if db::journal_state(h, "msg-p2") != db::journal_missing() { return 22; }
        if db::journal_pending_count(h) != 1 { return 23; }
        if db::journal_done_count(h) != 0 { return 24; }

        if db::begin(h) != 0 { return 25; }
        if db::journal_mark_done(h, "msg-p1") != 0 { return 26; }
        let _w: i32 = fs::write_text(ready_file, "READY_2");
        while fs::exists(ready_file) {
            let _p: i32 = db::journal_done_count(h);
        }
        return 27;
    }

    if mode == "recover-and-complete" {
        if db::journal_state(h, "msg-p1") != db::journal_pending() { return 31; }
        if db::journal_state(h, "msg-p2") != db::journal_missing() { return 32; }
        if db::journal_pending_count(h) != 1 { return 33; }
        if db::journal_done_count(h) != 0 { return 34; }
        // Duplicate replay across multiple SIGKILL crashes must still return 0.
        if db::journal_append(h, "msg-p1", "DUP_REPLAY", 2000) != 0 { return 35; }
        if db::begin(h) != 0 { return 36; }
        if db::journal_mark_done(h, "msg-p1") != 0 { return 37; }
        if db::commit(h) != 0 { return 38; }
        if db::journal_state(h, "msg-p1") != db::journal_done() { return 39; }
        if db::journal_pending_count(h) != 0 { return 40; }
        if db::journal_done_count(h) != 1 { return 41; }

        // Pending scan order (ts ASC, idempotency_key ASC) + empty check after completion.
        match db::journal_list_pending(h) {
            Ok(empty_p) => { if empty_p.len() != 0 { return 43; } },
            Err(_) => { return 44; },
        }
        if db::journal_append(h, "k-b", "p-b", 3002) != 1 { return 45; }
        if db::journal_append(h, "k-t-tie-z", "p-z", 3000) != 1 { return 46; }
        if db::journal_append(h, "k-t-tie-a", "p-a", 3000) != 1 { return 47; }
        match db::journal_list_pending(h) {
            Ok(items) => {
                if items.len() != 3 { return 48; }
                if items[0].key != "k-t-tie-a" || items[0].payload != "p-a" { return 49; }
                if items[1].key != "k-t-tie-z" || items[1].payload != "p-z" { return 50; }
                if items[2].key != "k-b" || items[2].payload != "p-b" { return 51; }
            },
            Err(_) => { return 52; },
        }
        match db::journal_list_pending_keys(h) {
            Ok(keys) => {
                if keys.len() != 3 || keys[0] != "k-t-tie-a" || keys[1] != "k-t-tie-z" || keys[2] != "k-b" {
                    return 53;
                }
            },
            Err(_) => { return 54; },
        }
        if db::close(h) != 0 { return 42; }
        io::println("SALUS_MULTI_BOUNDARY_OK");
        return 0;
    }

    return 99;
}
"""


class TestRtDbCrashRecovery(unittest.TestCase):
    def test_sigkill_wal_crash_recovery_and_idempotency(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "sqlite_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            if comp.returncode != 0:
                self.skipTest(f"sqlite3 headers unavailable: {comp.stderr}")

            writer_src = tmpdir / "writer.sal"
            recover_src = tmpdir / "recover.sal"
            writer_bin = tmpdir / "writer"
            recover_bin = tmpdir / "recover"
            writer_src.write_text(WRITER_BEFORE_SIGKILL_SAL, encoding="utf-8")
            recover_src.write_text(RECOVERY_AFTER_SIGKILL_SAL, encoding="utf-8")

            for src, out in ((writer_src, writer_bin), (recover_src, recover_bin)):
                build = subprocess.run(
                    [str(BINARY), "build", "--link-arg", str(shim_obj), "--link-lib", "sqlite3",
                     "-o", str(out), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            db_path = tmpdir / "gateway_journal.db"
            ready_file = tmpdir / "ready.flag"
            proc = subprocess.Popen([str(writer_bin), str(db_path), str(ready_file)])
            try:
                deadline = time.time() + 5.0
                while not ready_file.is_file() and time.time() < deadline:
                    time.sleep(0.02)
                self.assertTrue(ready_file.is_file(), "writer did not reach uncommitted transaction state")
                # Hard crash with SIGKILL while Transaction 2 is uncommitted.
                os.kill(proc.pid, signal.SIGKILL)
                proc.wait(timeout=5)
                self.assertEqual(proc.returncode, -signal.SIGKILL)
            finally:
                if proc.poll() is None:
                    proc.kill()

            rec = subprocess.run([str(recover_bin), str(db_path)], capture_output=True, text=True, timeout=15)
            self.assertEqual(rec.returncode, 0, f"recovery failed rc={rec.returncode}: {rec.stderr}")
            self.assertIn("SALUS_TEST_OK", rec.stdout, f"recovery assertions failed:\n{rec.stdout}\n{rec.stderr}")
            if os.name == "posix":
                self.assertEqual(db_path.stat().st_mode & 0o777, 0o600, "SQLite DB file must be 0600")

    def test_sigkill_multi_boundary_recovery_and_uncommitted_mark_done(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "sqlite_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            if comp.returncode != 0:
                self.skipTest(f"sqlite3 headers unavailable: {comp.stderr}")

            src = tmpdir / "multi_boundary.sal"
            bin_path = tmpdir / "multi_boundary"
            src.write_text(MULTI_BOUNDARY_SAL, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "--link-lib", "sqlite3",
                 "-o", str(bin_path), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            db_path = tmpdir / "multi.db"
            for phase_mode, ready_name in (
                ("commit-pending-then-crash", "ready_a.flag"),
                ("uncommitted-mark-done-crash", "ready_b.flag"),
            ):
                ready_file = tmpdir / ready_name
                proc = subprocess.Popen([str(bin_path), phase_mode, str(db_path), str(ready_file)])
                try:
                    deadline = time.time() + 5.0
                    while not ready_file.is_file() and time.time() < deadline:
                        time.sleep(0.02)
                    self.assertTrue(ready_file.is_file(), f"{phase_mode} failed (poll={proc.poll()})")
                    os.kill(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=5)
                    self.assertEqual(proc.returncode, -signal.SIGKILL)
                finally:
                    if proc.poll() is None:
                        proc.kill()

            rec = subprocess.run(
                [str(bin_path), "recover-and-complete", str(db_path)],
                capture_output=True, text=True, timeout=15,
            )
            self.assertEqual(rec.returncode, 0, f"multi-boundary recovery failed rc={rec.returncode}: {rec.stderr}")
            self.assertIn("SALUS_MULTI_BOUNDARY_OK", rec.stdout)

    def test_kcenon_database_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        res = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"database adapter syntax check failed:\n{res.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
