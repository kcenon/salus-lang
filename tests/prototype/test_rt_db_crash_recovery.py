#!/usr/bin/env python3
"""Unit R4 tests: durable transactional SQLite WAL storage C ABI (salus_rt_db_*),
real SIGKILL crash recovery without duplicate external effects (CL-29), and
guarded kcenon::database adapter syntax.
"""
from contextlib import closing
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
import select
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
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

    def test_concurrent_threads_isolated_fetch_and_empty_db_get(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        if not BINARY.is_file():
            self.skipTest("prototype binary not built")

        c_mt_src = r"""
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "salus_rt_db.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

extern int32_t salus_sqlite_open_wal(const char* path);
extern int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
extern int32_t salus_sqlite_close(int32_t handle);

typedef struct {
    int32_t handle;
    int tid;
    int failed;
} DbWorkerArg;

static void* db_worker(void* raw) {
    DbWorkerArg* a = (DbWorkerArg*)raw;
    char key[32];
    char expect[32];
    snprintf(key, sizeof(key), "key_%d", a->tid);
    snprintf(expect, sizeof(expect), "payload_%d", a->tid);
    for (int i = 0; i < 80; ++i) {
        if (salus_rt_db_kv_fetch(a->handle, key) != SALUS_DB_OK) {
            a->failed = 1;
            return NULL;
        }
        if (strcmp(salus_rt_db_kv_last_value(a->handle), expect) != 0) {
            a->failed = 2;
            return NULL;
        }
        int32_t cnt = salus_rt_db_journal_snapshot_pending(a->handle);
        if (cnt != 2 ||
            strcmp(salus_rt_db_journal_snapshot_key(a->handle, 0), "jp-a") != 0 ||
            strcmp(salus_rt_db_journal_snapshot_payload(a->handle, 0), "va") != 0 ||
            strcmp(salus_rt_db_journal_snapshot_key(a->handle, 1), "jp-b") != 0) {
            a->failed = 3;
            return NULL;
        }
    }
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 2) return 99;
    int32_t h = salus_sqlite_open_wal(argv[1]);
    if (h <= 0) return 10;
    for (int t = 0; t < 4; ++t) {
        char k[32], v[32];
        snprintf(k, sizeof(k), "key_%d", t);
        snprintf(v, sizeof(v), "payload_%d", t);
        if (salus_sqlite_put(h, k, v, 100 + t) != SALUS_DB_OK) return 11;
    }
    if (salus_rt_db_begin(h) != SALUS_DB_OK) return 12;
    if (salus_rt_db_journal_append(h, "jp-b", "vb", 202) != 1) return 13;
    if (salus_rt_db_journal_append(h, "jp-a", "va", 201) != 1) return 14;
    if (salus_rt_db_commit(h) != SALUS_DB_OK) return 15;

    pthread_t th[4];
    DbWorkerArg args[4];
    for (int t = 0; t < 4; ++t) {
        args[t].handle = h;
        args[t].tid = t;
        args[t].failed = 0;
        if (pthread_create(&th[t], NULL, db_worker, &args[t]) != 0) return 16;
    }
    for (int t = 0; t < 4; ++t) {
        if (pthread_join(th[t], NULL) != 0) return 17;
        if (args[t].failed != 0) return 20 + args[t].failed;
    }
    if (salus_sqlite_close(h) != SALUS_DB_OK) return 18;
    return 0;
}
"""
        sal_empty_src = """
module test_db_empty_get;
import salus.db;
import salus.env;

fn main() -> i32 {
    if env::arg_count() < 1 { return 90; }
    let db_path = env::arg(0);
    match db::open_wal_raii(db_path) {
        Err(_) => { return 91; },
        Ok(raw_dbh) => {
            var dbh = raw_dbh;
            if dbh.put("empty", "", 1).is_err() { return 92; }
            if dbh.put("nonempty", "hello", 2).is_err() { return 93; }
            match dbh.get("empty") {
                Some(v) => {
                    if v != "" { return 94; }
                },
                None => { return 95; },
            }
            match dbh.get("nonempty") {
                Some(v) => {
                    if v != "hello" { return 96; }
                },
                None => { return 97; },
            }
            match dbh.get("missing") {
                Some(_) => { return 98; },
                None => {},
            }
            io::println("DB_EMPTY_GET_OK");
            return 0;
        },
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "sqlite_shim.o"
            comp_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_shim.returncode, 0, comp_shim.stderr)

            mt_c = tmpdir / "db_mt.c"
            mt_bin = tmpdir / "db_mt"
            mt_c.write_text(c_mt_src, encoding="utf-8")
            comp_mt = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", str(mt_c), str(shim_obj), "-lsqlite3", "-lpthread",
                 "-o", str(mt_bin)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_mt.returncode, 0, comp_mt.stderr)
            mt_run = subprocess.run([str(mt_bin), str(tmpdir / "mt.db")], capture_output=True, text=True, timeout=20)
            self.assertEqual(mt_run.returncode, 0, f"DB multithread fetch failed rc={mt_run.returncode} stderr={mt_run.stderr}")

            sal_file = tmpdir / "db_empty_get.sal"
            sal_bin = tmpdir / "db_empty_get"
            sal_file.write_text(sal_empty_src, encoding="utf-8")
            bld = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "--link-lib", "sqlite3",
                 "-o", str(sal_bin), str(sal_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stdout}\n{bld.stderr}")
            s_run = subprocess.run([str(sal_bin), str(tmpdir / "empty.db")], capture_output=True, text=True, timeout=15)
            self.assertEqual(s_run.returncode, 0, f"DbHandle::get empty check failed rc={s_run.returncode} stderr={s_run.stderr}")
            self.assertIn("DB_EMPTY_GET_OK", s_run.stdout)

    def test_exclusive_wal_lock_intra_and_cross_process(self) -> None:
        cc = shutil.which("cc") or shutil.which("clang")
        if not cc:
            self.skipTest("no C compiler found")
        if not BINARY.exists():
            self.skipTest(f"salus binary not built at {BINARY}")
        sal_src = """module db_exclusive_lock_test;
import salus.db;
import salus.env;
export fn main() -> i32 {
    let mode = env::arg(0);
    let path = env::arg(1);
    if mode == "probe" {
        let rc = db::open_wal_exclusive(path);
        if rc == db::err_locked() {
            io::println("LOCKED");
            return 0;
        }
        if rc > 0 {
            let _ = db::close(rc);
            io::println("ACQUIRED");
            return 0;
        }
        io::println(f"ERR:{rc}");
        return 2;
    }
    if db::err_locked() != -9 { return 11; }
    if db::open_wal_exclusive(":memory:") != -1 { return 12; }
    let h1 = db::open_wal_exclusive(path);
    if h1 <= 0 { return 13; }
    // Intra-process duplicate open must return err_locked (-9) without dropping h1's fcntl lock.
    if db::open_wal_exclusive(path) != db::err_locked() {
        let _ = db::close(h1);
        return 14;
    }
    io::println("HELD_READY");
    // Wait for parent Python runner to spawn a cross-process probe and send newline on stdin.
    let _ = io::read_line();
    if db::close(h1) != 0 { return 15; }
    // RAII variant holds and releases lock on scope exit.
    {
        match db::open_wal_exclusive_raii(path) {
            Ok(_dbh) => {
                if db::open_wal_exclusive(path) != db::err_locked() { return 16; }
            },
            Err(_) => { return 17; },
        }
    }
    let h2 = db::open_wal_exclusive(path);
    if h2 <= 0 { return 18; }
    let _ = db::close(h2);
    io::println("LOCK_CYCLE_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "sqlite_shim.o"
            comp_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_shim.returncode, 0, comp_shim.stderr)
            sal_file = tmpdir / "db_excl.sal"
            sal_bin = tmpdir / "db_excl"
            sal_file.write_text(sal_src, encoding="utf-8")
            bld = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "--link-lib", "sqlite3",
                 "-o", str(sal_bin), str(sal_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stdout}\n{bld.stderr}")
            db_path = tmpdir / "excl.db"
            holder = subprocess.Popen(
                [str(sal_bin), "hold", str(db_path)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                assert holder.stdout is not None and holder.stdin is not None
                line = holder.stdout.readline().strip()
                self.assertEqual(line, "HELD_READY")
                # Cross-process probe must see LOCKED while holder still owns h1 (even after holder tried intra-process open).
                probe_locked = subprocess.run(
                    [str(sal_bin), "probe", str(db_path)],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(probe_locked.returncode, 0, probe_locked.stderr)
                self.assertEqual(probe_locked.stdout.strip(), "LOCKED")
                holder.stdin.write("go\n")
                holder.stdin.flush()
                out, err = holder.communicate(timeout=15)
                self.assertEqual(holder.returncode, 0, f"holder rc={holder.returncode} out={out} err={err}")
                self.assertIn("LOCK_CYCLE_OK", out)
            finally:
                if holder.poll() is None:
                    holder.kill()
                    holder.wait()
            # After holder exited and RAII dropped, child process acquires lock cleanly.
            probe_free = subprocess.run(
                [str(sal_bin), "probe", str(db_path)],
                capture_output=True, text=True, timeout=15,
            )
            self.assertEqual(probe_free.returncode, 0, probe_free.stderr)
            self.assertEqual(probe_free.stdout.strip(), "ACQUIRED")

    def test_db_handle_raii_transactions_and_count(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        if not BINARY.exists():
            self.skipTest(f"salus binary not built at {BINARY}")
        sal_src = """module db_handle_tx_test;
import salus.db;
import salus.env;

fn leave_uncommitted(path: str) -> i32 {
    var d2 = match db::open_wal_raii(path) {
        Ok(h) => h,
        Err(_) => return 30,
    };
    if d2.begin().is_err() { return 31; }
    if d2.put("k_uncommitted", "bad", 300).is_err() { return 32; }
    return 0;
}

export fn main() -> i32 {
    let path = env::arg(0);
    {
        var dbh = match db::open_wal_raii(path) {
            Ok(h) => h,
            Err(_) => return 10,
        };
        if !dbh.commit().is_err() { return 101; }
        if !dbh.rollback().is_err() { return 102; }
        if dbh.begin().is_err() { return 11; }
        if !dbh.begin().is_err() { return 103; }
        if dbh.put("k1", "v1", 100).is_err() { return 12; }
        if dbh.commit().is_err() { return 13; }
        match dbh.count() {
            Ok(c) => { if c != 1 { return 14; } },
            Err(_) => return 15,
        }
        if dbh.begin().is_err() { return 16; }
        if dbh.put("k2", "v2", 200).is_err() { return 17; }
        if dbh.rollback().is_err() { return 18; }
        match dbh.count() {
            Ok(c) => { if c != 1 { return 19; } },
            Err(_) => return 20,
        }
        match dbh.get_checked("k2") {
            Ok(None) => {},
            _ => return 21,
        }
    }
    if leave_uncommitted(path) != 0 { return 22; }
    var reopened = match db::open_wal_raii(path) {
        Ok(h) => h,
        Err(_) => return 23,
    };
    match reopened.count() {
        Ok(c) => { if c != 1 { return 24; } },
        Err(_) => return 25,
    }
    match reopened.get_checked("k1") {
        Ok(Some(v)) => { if v != "v1" { return 26; } },
        _ => return 27,
    }
    match reopened.get_checked("k_uncommitted") {
        Ok(None) => {},
        _ => return 28,
    }
    if reopened.begin().is_err() { return 29; }
    if reopened.put("k_after", "v_after", 300).is_err() { return 30; }
    if reopened.rollback().is_err() { return 31; }
    match reopened.count() {
        Ok(c) => { if c != 1 { return 32; } },
        Err(_) => return 33,
    }
    io::println("DB_RAII_TX_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "sqlite_shim.o"
            comp_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_shim.returncode, 0, comp_shim.stderr)
            sal_file = tmpdir / "db_tx.sal"
            sal_bin = tmpdir / "db_tx"
            sal_file.write_text(sal_src, encoding="utf-8")
            bld = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "--link-lib", "sqlite3",
                 "-o", str(sal_bin), str(sal_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stdout}\n{bld.stderr}")
            run_tx = subprocess.run([str(sal_bin), str(tmpdir / "tx.db")], capture_output=True, text=True, timeout=15)
            self.assertEqual(run_tx.returncode, 0, f"rc={run_tx.returncode} stderr={run_tx.stderr}")
            self.assertIn("DB_RAII_TX_OK", run_tx.stdout)


class ImagingRecovery(unittest.TestCase):
    """One synthetic CT, native C-STORE and WAL, independent loopback FHIR peer."""

    SOP = "2.25.251823734814795433188356063467571808540"
    STUDY = "2.25.251823734814795433188356063467571808541"

    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="salus-imaging-")
        cls.addClassCleanup(scratch.cleanup)
        cls.bin_dir = Path(scratch.name)
        for src in ("examples/dicom/ct_fixture", "examples/dicom/pacs_scu",
                    "tests/prototype/support/imaging_recovery"):
            subprocess.run([BINARY, "build", "--release", "-o", cls.bin_dir / Path(src).name,
                            src + ".sal"], cwd=ROOT, check=True, timeout=120)
        cls.ct = cls.bin_dir / "fixture.dcm"
        result = subprocess.run([cls.bin_dir / "ct_fixture"], text=True, capture_output=True,
                                input=f"{cls.ct}\nexplicit\n", check=True, timeout=10)
        if result.stdout != "fixture written\n":
            raise AssertionError(result)
        # Use the instrumented receiver only for the publication/acknowledgement gap.
        obj = cls.bin_dir / "pacs_bridge_shim.o"
        support = Path(__file__).resolve().parent / "support"
        subprocess.run([find_cc() or "cc", "-std=c99", "-I", ROOT / "stdlib/salus", "-c",
                        support / "pacs_before_ack.c", "-o", obj], check=True, timeout=30)
        subprocess.run([BINARY, "build", "--release", "--link-arg", obj, "-o",
                        cls.bin_dir / "before_ack", support / "imaging_recovery.sal"],
                       cwd=ROOT, check=True, timeout=120)

    def setUp(self):
        class Peer(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def reply(self, status, body=b""):
                self.send_response(status)
                self.send_header("Content-Type", "application/fhir+json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                body = self.server.resources.get(self.path)
                self.reply(404 if body is None else 200, body or b"")

            def do_PUT(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                self.server.writes.append(self.path)
                if self.path in self.server.resources:
                    self.reply(409)
                    return
                self.server.resources[self.path] = body
                if not self.server.lose_reply:
                    self.reply(201)

        self.peer = HTTPServer(("127.0.0.1", 0), Peer)
        self.addCleanup(self.peer.server_close)
        self.peer.lose_reply = False
        self.peer.resources = {}
        self.peer.writes = []
        thread = threading.Thread(target=self.peer.serve_forever, args=(0.05,), daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.peer.shutdown)
        self.resource = f"/ImagingStudy/{self.STUDY}"

    def new_case(self, phase):
        self.work = self.bin_dir / phase
        self.original = self.work / "quarantine" / f"{self.SOP}.dcm"
        self.archive = self.work / "archive" / self.original.name
        self.original.parent.mkdir(parents=True)
        self.archive.parent.mkdir()
        self.peer.resources.clear()
        self.peer.writes.clear()

    def worker(self, phase="-", receive=False):
        exe = "before_ack" if phase == "published" else "imaging_recovery"
        return [self.bin_dir / exe, self.work, str(self.peer.server_port),
                phase, "receive" if receive else "recover"]

    def recover(self, result=0):
        run = subprocess.run(self.worker(), input="", text=True, capture_output=True,
                             timeout=15, check=True)
        self.assertEqual((run.stdout, run.stderr), (f"result {result}\n", ""))

    def next_line(self, proc):
        self.assertTrue(select.select([proc.stdout], [], [], 10)[0], "worker stalled")
        line = proc.stdout.readline()
        self.assertTrue(line, "worker exited before checkpoint")
        return line.strip()

    def interrupt(self, phase):
        with subprocess.Popen(self.worker(phase, receive=True), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True) as proc:
            try:
                ready = self.next_line(proc)
                self.assertRegex(ready, r"^ready [1-9][0-9]*$")
                if phase != "listening":
                    sent = subprocess.run([self.bin_dir / "pacs_scu", "store-tcp", ready.split()[1],
                                           "SCU", "SALUS", self.ct, "0"], capture_output=True,
                                          text=True, check=True, timeout=15)
                    if phase == "published":
                        self.assertEqual(proc.wait(timeout=5), -signal.SIGKILL)
                        self.assertIn("pacs-scu-err store", sent.stdout)
                        return
                    self.assertIn("status=0 modality=CT pixel_len=8 ", sent.stdout)
                    self.assertEqual(self.original.read_bytes()[-8:], self.ct.read_bytes()[-8:])
                    proc.stdin.write("continue\n")
                    proc.stdin.flush()
                    self.assertEqual(self.next_line(proc), phase)
                if phase == "pending":
                    self.recover(result=2)  # The first worker still holds the exclusive lock.
            finally:
                proc.kill()
                proc.wait(timeout=5)
            self.assertEqual(proc.returncode, -signal.SIGKILL)

    def rows(self):
        with closing(sqlite3.connect(self.work / "jobs.db")) as db:
            return (db.execute("SELECT idempotency_key, state, payload FROM workflow_journal").fetchall(),
                    db.execute("SELECT k, v FROM kv_journal").fetchall())

    def assert_completed(self):
        self.assertEqual(self.archive.read_bytes(), self.original.read_bytes())
        self.assertEqual(self.peer.writes, [self.resource])
        raw = self.peer.resources[self.resource]
        self.assertEqual(json.loads(raw), {
            "resourceType": "ImagingStudy", "id": self.STUDY, "status": "available",
            "identifier": [{"system": "urn:dicom:uid", "value": f"urn:oid:{self.STUDY}"}],
            "subject": {"reference": "Patient/fixture"},
            "series": [{
                "uid": "2.25.251823734814795433188356063467571808542",
                "modality": {"code": "CT"},
                "instance": [{"uid": self.SOP, "sopClass": {
                    "system": "urn:ietf:rfc:3986", "code": "urn:oid:1.2.840.10008.5.1.4.1.1.2",
                }}],
            }],
        })
        self.assertEqual(self.rows(), ([(self.SOP, 2, raw.decode())], [(self.SOP, self.STUDY)]))

    def test_imaging_recovery_at_each_boundary(self):
        for phase in ("listening", "acknowledged", "uncommitted", "pending",
                      "archived", "registered", "completing", "done"):
            with self.subTest(phase=phase):
                self.new_case(phase)
                self.interrupt(phase)
                if phase == "listening":
                    self.assertFalse(self.original.exists())
                    self.assertEqual(self.rows(), ([], []))
                    self.interrupt("acknowledged")  # Retry delivery to a fresh receiver.
                receipt = self.original.read_bytes()
                jobs, links = self.rows()
                if phase in ("listening", "acknowledged", "uncommitted"):
                    self.assertEqual(jobs, [])
                else:
                    self.assertEqual([(key, state) for key, state, _ in jobs],
                                     [(self.SOP, 2 if phase == "done" else 1)])
                self.assertEqual(links, [(self.SOP, self.STUDY)] if phase == "done" else [])
                registered = phase in ("registered", "completing", "done")
                self.assertEqual(self.peer.writes, [self.resource] if registered else [])
                self.assertEqual(self.archive.exists(), registered or phase == "archived")
                self.recover()
                self.assert_completed()
                self.recover()
                self.assert_completed()
                self.assertEqual(self.original.read_bytes(), receipt)

    def test_imaging_publication_before_ack_allows_sender_retry(self):
        self.new_case("published")
        self.interrupt("published")
        receipt = self.original.read_bytes()
        self.assertEqual(self.rows(), ([], []))
        self.interrupt("acknowledged")
        self.assertEqual(self.original.read_bytes(), receipt)
        self.recover()
        self.assert_completed()

    def test_imaging_lost_response_does_not_repeat_remote_write(self):
        self.new_case("response-loss")
        self.interrupt("archived")
        self.peer.lose_reply = True
        self.recover(result=19)
        self.assertEqual(self.rows()[0][0][1], 1)
        self.peer.lose_reply = False
        self.recover()
        self.assert_completed()

    def test_imaging_wrong_patient_stays_in_quarantine(self):
        self.new_case("different-patient")
        source = self.ct.read_bytes()
        self.assertEqual(source.count(b"SALUS_SYNTHETIC"), 1)
        self.ct = self.work / "other.dcm"
        self.ct.write_bytes(source.replace(b"SALUS_SYNTHETIC", b"OTHER_SYNTHETIC"))
        self.interrupt("acknowledged")
        self.recover(result=12)
        self.assertTrue(self.original.exists())
        self.assertFalse(self.archive.exists())
        self.assertEqual(self.rows(), ([], []))
        self.assertEqual(self.peer.writes, [])

    def test_imaging_conflicts_leave_work_pending(self):
        self.new_case("conflicts")
        self.interrupt("pending")
        original = self.original.read_bytes()
        conflict = original[:-1] + bytes([original[-1] ^ 1])
        self.archive.write_bytes(conflict)
        self.recover(result=16)
        self.assertEqual(self.archive.read_bytes(), conflict)
        self.assertEqual(self.original.read_bytes(), original)
        self.archive.unlink()
        self.peer.resources[self.resource] = b'{"subject":{"reference":"Patient/other"}}'
        self.recover(result=19)
        jobs, links = self.rows()
        self.assertEqual((jobs[0][1], links, self.peer.writes), (1, [], []))


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
