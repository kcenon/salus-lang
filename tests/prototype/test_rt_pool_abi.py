#!/usr/bin/env python3
"""Unit R1 tests: Salus native runtime C ABI for worker pools (salus_rt_pool_*)
and opt-in kcenon::thread adapter boundary.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
RUNTIME_LIB = ROOT / "compiler/prototype/build/libsalus_rt.a"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_thread_pool.cpp"


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def _sanitizers_enabled():
    return (
        os.environ.get("SALUS_ENABLE_SANITIZERS", "0").strip() == "1"
        or os.environ.get("SALUS_TEST_SANITIZERS", "0").strip() == "1"
    )


def _san_cxx_flags():
    if _sanitizers_enabled():
        return ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    return []


def _san_run_env():
    env = os.environ.copy()
    if _sanitizers_enabled():
        env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
        env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    return env


def runtime_lib_path():
    if _sanitizers_enabled():
        san = RUNTIME_LIB.parent / "libsalus_rt_sanitized.a"
        if not san.is_file():
            raise FileNotFoundError(
                f"Sanitizer mode requires sanitized runtime archive at {san}"
            )
        return san
    return RUNTIME_LIB


SALUS_POOL_PROGRAM = """
module pool_test;
import salus.pool;

export fn main() -> i32 {
    let backend: str = pool::backend_name();
    if backend != "standalone" {
        return 10;
    }

    let bad0: i32 = pool::create(0);
    if bad0 != -1 {
        return 11;
    }

    let h: i32 = pool::create(4);
    if h < 1 {
        return 12;
    }

    let r1: i32 = pool::run_i32(h, pool::prio_high(), 42, 64);
    let r2: i32 = pool::run_i32(h, pool::prio_normal(), 42, 64);
    let r3: i32 = pool::run_i32(h, pool::prio_low(), 99, 32);
    if r1 <= 0 || r1 != r2 || r3 <= 0 || r1 == r3 {
        return 13;
    }

    let q0: i32 = pool::queued_count(h);
    if q0 != 0 {
        return 24;
    }

    let c: i64 = pool::claims(h);
    if c < 3 {
        return 14;
    }

    let peak: i32 = pool::peak_active(h);
    if peak < 1 {
        return 15;
    }

    let rc_cancel: i32 = pool::cancel_pending(h);
    if rc_cancel != 0 {
        return 16;
    }

    let after_close: i32 = pool::run_i32(h, pool::prio_normal(), 1, 1);
    if after_close != -3 {
        return 17;
    }

    let rc_destroy: i32 = pool::destroy(h);
    if rc_destroy != 0 {
        return 18;
    }

    let double_destroy: i32 = pool::destroy(h);
    if double_destroy != -5 {
        return 19;
    }

    // L-c generational ABA check: newly created pool must not alias freed handle.
    let h2: i32 = pool::create(2);
    if h2 < 1 || h2 == h {
        return 20;
    }
    if pool::run_i32(h, pool::prio_normal(), 7, 4) != -5 {
        return 21;
    }
    if pool::destroy(h) != -5 {
        return 22;
    }
    if pool::destroy(h2) != 0 {
        return 23;
    }

    match pool::create_raii(2) {
        Result::Ok(wp) => {
            var pool_raii = wp;
            if !pool_raii.is_valid() { return 28; }
            if pool_raii.backend_name() != "standalone" { return 29; }
            if pool_raii.queued_count() != 0 { return 25; }
            if pool_raii.run_i32(pool::prio_high(), 11, 8) <= 0 { return 26; }
            if pool_raii.peak_active() < 1 { return 30; }
            if pool_raii.claims() < 1 { return 31; }
            if pool_raii.cancel_pending() != 0 { return 32; }
            if pool_raii.run_i32(pool::prio_normal(), 11, 8) != -3 { return 33; }
        }
        Result::Err(_) => { return 27; }
    }

    // Leaving a raw pool active at exit must still join and drain via ~PoolRegistry.
    let leaked_ok: i32 = pool::create(2);
    if leaked_ok < 1 { return 34; }
    if pool::run_i32(leaked_ok, pool::prio_low(), 5, 4) <= 0 { return 35; }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""

CPP_ABI_HARNESS = r"""
#include "salus_rt_pool.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

struct AddCtx {
    int32_t a;
    int32_t b;
};

static int32_t add_job(void* raw) {
    auto* ctx = static_cast<AddCtx*>(raw);
    return ctx->a + ctx->b;
}

static int32_t throwing_job(void*) {
    throw std::runtime_error("intentional panic inside C ABI callback");
}

struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
};

static int32_t gate_job(void* raw) {
    auto* g = static_cast<Gate*>(raw);
    std::unique_lock<std::mutex> lock(g->mu);
    g->entered = true;
    g->cv.notify_all();
    g->cv.wait(lock, [&] { return g->release; });
    return 1;
}

struct OrderLog {
    std::mutex mu;
    std::vector<int32_t> seen;
};

struct OrderItem {
    OrderLog* log;
    int32_t tag;
    std::atomic<int>* ran_count = nullptr;
};

static int32_t record_order_job(void* raw) {
    auto* item = static_cast<OrderItem*>(raw);
    if (item->ran_count) item->ran_count->fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(item->log->mu);
    item->log->seen.push_back(item->tag);
    return item->tag;
}

struct ClaimItem {
    std::atomic<uint64_t>* last_order;
    std::atomic<int32_t>* wrong_worker;
    int32_t tag;
};

static int32_t claim_job(void* raw, uint32_t worker_idx, uint64_t claim_order) {
    auto* item = static_cast<ClaimItem*>(raw);
    if (worker_idx != 0) item->wrong_worker->fetch_add(1, std::memory_order_relaxed);
    uint64_t prev = item->last_order->exchange(claim_order, std::memory_order_relaxed);
    if (claim_order == 0 || claim_order == prev) item->wrong_worker->fetch_add(1, std::memory_order_relaxed);
    return item->tag;
}

static bool test_priority_aging_backpressure_and_ordered() {
    // 1. Strict priority order (HIGH > NORMAL > LOW)
    int32_t p = salus_rt_pool_create(1);
    if (p < 1) return false;
    {
        Gate gate;
        int64_t g_id = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, gate_job, &gate, &g_id) != SALUS_RT_OK) return false;
        {
            std::unique_lock<std::mutex> lock(gate.mu);
            if (!gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; })) return false;
        }
        OrderLog log;
        OrderItem lo{&log, 3}, med{&log, 2}, hi{&log, 1};
        int64_t jl = 0, jm = 0, jh = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, record_order_job, &lo, &jl) != SALUS_RT_OK) return false;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, record_order_job, &med, &jm) != SALUS_RT_OK) return false;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, record_order_job, &hi, &jh) != SALUS_RT_OK) return false;
        if (salus_rt_pool_queued_count(p) != 3) return false;
        {
            std::lock_guard<std::mutex> lock(gate.mu);
            gate.release = true;
            gate.cv.notify_all();
        }
        int32_t out = 0;
        if (salus_rt_pool_wait(p, g_id, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(p, jl, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(p, jm, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(p, jh, &out) != SALUS_RT_OK) return false;
        if (log.seen.size() != 3 || log.seen[0] != 1 || log.seen[1] != 2 || log.seen[2] != 3) return false;
    }

    // 2. Aging fairness: 1 LOW enqueued before 20 HIGH must not starve past position 17
    {
        Gate gate;
        int64_t g_id = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, gate_job, &gate, &g_id) != SALUS_RT_OK) return false;
        {
            std::unique_lock<std::mutex> lock(gate.mu);
            if (!gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; })) return false;
        }
        OrderLog log;
        OrderItem lo{&log, 999};
        int64_t j_lo = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_LOW, record_order_job, &lo, &j_lo) != SALUS_RT_OK) return false;
        std::vector<OrderItem> highs(20, OrderItem{&log, 1});
        std::vector<int64_t> high_ids(20, 0);
        for (size_t i = 0; i < 20; ++i) {
            if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, record_order_job, &highs[i], &high_ids[i]) != SALUS_RT_OK)
                return false;
        }
        {
            std::lock_guard<std::mutex> lock(gate.mu);
            gate.release = true;
            gate.cv.notify_all();
        }
        int32_t out = 0;
        if (salus_rt_pool_wait(p, g_id, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(p, j_lo, &out) != SALUS_RT_OK) return false;
        for (int64_t jid : high_ids) {
            if (salus_rt_pool_wait(p, jid, &out) != SALUS_RT_OK) return false;
        }
        size_t lo_pos = log.seen.size();
        for (size_t i = 0; i < log.seen.size(); ++i) {
            if (log.seen[i] == 999) { lo_pos = i; break; }
        }
        if (lo_pos == 0 || lo_pos >= 18) return false;
    }

    // 3. Bounded backpressure (256 max queued) + cancel_job
    {
        Gate gate;
        int64_t g_id = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, gate_job, &gate, &g_id) != SALUS_RT_OK) return false;
        {
            std::unique_lock<std::mutex> lock(gate.mu);
            if (!gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; })) return false;
        }
        std::atomic<int> cancelled_ran{0};
        OrderLog log;
        OrderItem victim{&log, 777, &cancelled_ran};
        std::vector<OrderItem> filler(256, OrderItem{&log, 1});
        std::vector<int64_t> ids(256, 0);
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, record_order_job, &victim, &ids[0]) != SALUS_RT_OK) return false;
        for (size_t i = 1; i < 256; ++i) {
            if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, record_order_job, &filler[i], &ids[i]) != SALUS_RT_OK)
                return false;
        }
        if (salus_rt_pool_queued_count(p) != 256) return false;
        int64_t extra = 0;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_HIGH, record_order_job, &filler[0], &extra) != SALUS_RT_ERR_FULL)
            return false;
        if (salus_rt_pool_cancel_job(p, ids[0]) != SALUS_RT_OK) return false;
        if (salus_rt_pool_cancel_job(p, ids[0]) != SALUS_RT_ERR_NOT_FOUND) return false;
        if (salus_rt_pool_queued_count(p) != 255) return false;
        int32_t dummy = 0;
        if (salus_rt_pool_wait(p, ids[0], &dummy) != SALUS_RT_ERR_NOT_FOUND) return false;
        if (salus_rt_pool_submit(p, SALUS_RT_PRIO_NORMAL, record_order_job, &filler[0], &ids[0]) != SALUS_RT_OK)
            return false;
        {
            std::lock_guard<std::mutex> lock(gate.mu);
            gate.release = true;
            gate.cv.notify_all();
        }
        if (salus_rt_pool_wait(p, g_id, &dummy) != SALUS_RT_OK) return false;
        for (int64_t jid : ids) {
            if (salus_rt_pool_wait(p, jid, &dummy) != SALUS_RT_OK) return false;
        }
        if (cancelled_ran.load() != 0) return false;
    }
    if (salus_rt_pool_destroy(p) != SALUS_RT_OK) return false;

    // 4. create_ordered ([LOW, HIGH] omits NORMAL) + submit_with_claim
    const int32_t bad_dup[] = {SALUS_RT_PRIO_HIGH, SALUS_RT_PRIO_HIGH};
    const int32_t bad_cnt[] = {2};
    if (salus_rt_pool_create_ordered(1, bad_dup, bad_cnt) != SALUS_RT_ERR_INVALID) return false;
    const int32_t ord_prios[] = {SALUS_RT_PRIO_LOW, SALUS_RT_PRIO_HIGH};
    const int32_t ord_cnts[] = {2};
    int32_t op = salus_rt_pool_create_ordered(1, ord_prios, ord_cnts);
    if (op < 1) return false;
    int64_t bad_j = 0;
    if (salus_rt_pool_submit(op, SALUS_RT_PRIO_NORMAL, add_job, nullptr, &bad_j) != SALUS_RT_ERR_INVALID) return false;
    {
        Gate gate;
        int64_t g_id = 0;
        if (salus_rt_pool_submit(op, SALUS_RT_PRIO_LOW, gate_job, &gate, &g_id) != SALUS_RT_OK) return false;
        {
            std::unique_lock<std::mutex> lock(gate.mu);
            if (!gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; })) return false;
        }
        OrderLog log;
        OrderItem hi{&log, 1}, lo{&log, 3};
        int64_t jh = 0, jl = 0, jc = 0;
        std::atomic<uint64_t> last_order{0};
        std::atomic<int32_t> wrong_worker{0};
        ClaimItem ci{&last_order, &wrong_worker, 55};
        if (salus_rt_pool_submit(op, SALUS_RT_PRIO_HIGH, record_order_job, &hi, &jh) != SALUS_RT_OK) return false;
        if (salus_rt_pool_submit(op, SALUS_RT_PRIO_LOW, record_order_job, &lo, &jl) != SALUS_RT_OK) return false;
        if (salus_rt_pool_submit_with_claim(op, SALUS_RT_PRIO_HIGH, claim_job, &ci, &jc) != SALUS_RT_OK) return false;
        {
            std::lock_guard<std::mutex> lock(gate.mu);
            gate.release = true;
            gate.cv.notify_all();
        }
        int32_t out = 0;
        if (salus_rt_pool_wait(op, g_id, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(op, jh, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(op, jl, &out) != SALUS_RT_OK) return false;
        if (salus_rt_pool_wait(op, jc, &out) != SALUS_RT_OK || out != 55) return false;
        if (wrong_worker.load() != 0 || last_order.load() == 0) return false;
        if (log.seen.size() != 2 || log.seen[0] != 3 || log.seen[1] != 1) return false;
    }
    if (salus_rt_pool_destroy(op) != SALUS_RT_OK) return false;
    return true;
}

int main() {
    if (std::strcmp(salus_rt_pool_backend_name(), "standalone") != 0) return 1;
    if (salus_rt_pool_create(0) != SALUS_RT_ERR_INVALID) return 2;
    if (salus_rt_pool_create(65) != SALUS_RT_ERR_INVALID) return 3;

    int32_t h = salus_rt_pool_create(2);
    if (h < 1) return 4;

    AddCtx c1{17, 25};
    AddCtx c2{100, 234};
    int64_t j1 = 0, j2 = 0, j3 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_HIGH, add_job, &c1, &j1) != SALUS_RT_OK) return 5;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_LOW, add_job, &c2, &j2) != SALUS_RT_OK) return 6;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, throwing_job, nullptr, &j3) != SALUS_RT_OK) return 7;

    int32_t v1 = 0, v2 = 0, v3 = 0;
    if (salus_rt_pool_wait(h, j1, &v1) != SALUS_RT_OK || v1 != 42) return 8;
    if (salus_rt_pool_wait(h, j2, &v2) != SALUS_RT_OK || v2 != 334) return 9;
    // Exception thrown inside callback must be translated to SALUS_RT_ERR_PANIC, never unwind.
    if (salus_rt_pool_wait(h, j3, &v3) != SALUS_RT_ERR_PANIC) return 10;

    if (salus_rt_pool_claims(h) < 3) return 11;
    if (salus_rt_pool_peak_active(h) < 1) return 12;

    if (salus_rt_pool_cancel_pending(h) != SALUS_RT_OK) return 13;
    // Both already-completed and currently-running jobs must remain waitable after cancel_pending.
    int32_t ph2 = salus_rt_pool_create(1);
    if (ph2 < 1) return 18;
    int64_t j_done = 0, j_run = 0;
    if (salus_rt_pool_submit(ph2, SALUS_RT_PRIO_NORMAL, add_job, &c1, &j_done) != SALUS_RT_OK) return 19;
    int32_t v_wait_first = 0;
    if (salus_rt_pool_wait(ph2, j_done, &v_wait_first) != SALUS_RT_OK || v_wait_first != 42) return 20;
    Gate run_gate;
    if (salus_rt_pool_submit(ph2, SALUS_RT_PRIO_NORMAL, gate_job, &run_gate, &j_run) != SALUS_RT_OK) return 21;
    {
        std::unique_lock<std::mutex> lock(run_gate.mu);
        if (!run_gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return run_gate.entered; })) return 22;
    }
    int64_t j_done2 = 0;
    // Also test a completed job not yet waited on: enqueue behind gate, release gate, wait via order flag, or run on 2nd pool.
    {
        std::lock_guard<std::mutex> lock(run_gate.mu);
        run_gate.release = true;
        run_gate.cv.notify_all();
    }
    int32_t ph3 = salus_rt_pool_create(1);
    if (ph3 < 1) return 23;
    if (salus_rt_pool_submit(ph3, SALUS_RT_PRIO_NORMAL, add_job, &c1, &j_done2) != SALUS_RT_OK) return 24;
    int64_t j_barrier = 0;
    if (salus_rt_pool_submit(ph3, SALUS_RT_PRIO_NORMAL, add_job, &c2, &j_barrier) != SALUS_RT_OK) return 34;
    int32_t v_barrier = 0;
    if (salus_rt_pool_wait(ph3, j_barrier, &v_barrier) != SALUS_RT_OK || v_barrier != 334) return 35;
    if (salus_rt_pool_cancel_pending(ph3) != SALUS_RT_OK) return 25;
    int32_t v_pre = 0;
    if (salus_rt_pool_wait(ph3, j_done2, &v_pre) != SALUS_RT_OK || v_pre != 42) return 26;
    if (salus_rt_pool_destroy(ph3) != SALUS_RT_OK) return 27;
    if (salus_rt_pool_wait(ph2, j_run, &v_wait_first) != SALUS_RT_OK || v_wait_first != 1) return 28;
    Gate run_gate2;
    int64_t j_run2 = 0;
    if (salus_rt_pool_submit(ph2, SALUS_RT_PRIO_NORMAL, gate_job, &run_gate2, &j_run2) != SALUS_RT_OK) return 29;
    {
        std::unique_lock<std::mutex> lock(run_gate2.mu);
        if (!run_gate2.cv.wait_for(lock, std::chrono::seconds(5), [&] { return run_gate2.entered; })) return 30;
    }
    if (salus_rt_pool_cancel_pending(ph2) != SALUS_RT_OK) return 31;
    {
        std::lock_guard<std::mutex> lock(run_gate2.mu);
        run_gate2.release = true;
        run_gate2.cv.notify_all();
    }
    if (salus_rt_pool_wait(ph2, j_run2, &v_wait_first) != SALUS_RT_OK || v_wait_first != 1) return 32;
    if (salus_rt_pool_destroy(ph2) != SALUS_RT_OK) return 33;
    int64_t j4 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, add_job, &c1, &j4) != SALUS_RT_ERR_CLOSED) return 14;

    if (salus_rt_pool_destroy(h) != SALUS_RT_OK) return 15;
    if (salus_rt_pool_destroy(h) != SALUS_RT_ERR_NOT_FOUND) return 16;
    if (!test_priority_aging_backpressure_and_ordered()) return 17;
    return 0;
}
"""


class TestRtPoolAbi(unittest.TestCase):
    def test_salus_pool_stdlib_native_and_release(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "pool_app.sal"
            src.write_text(SALUS_POOL_PROGRAM, encoding="utf-8")
            for label, extra in (("default", []), ("release", ["--release"])):
                out_bin = Path(tmp) / f"pool_app_{label}"
                build_cmd = [str(BINARY), "build"]
                if _sanitizers_enabled() and "--release" not in extra:
                    build_cmd.append("--sanitize-native")
                build_cmd.extend([*extra, "-o", str(out_bin), str(src)])
                build = subprocess.run(
                    build_cmd,
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"{label} build failed:\n{build.stdout}\n{build.stderr}")
                run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30, env=_san_run_env())
                self.assertEqual(run.returncode, 0, f"{label} run failed (rc={run.returncode}): {run.stderr}")
                self.assertIn("SALUS_TEST_OK", run.stdout, f"{label} assertions failed:\n{run.stdout}\n{run.stderr}")

    def test_c_abi_direct_link_and_exception_containment(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            harness_cpp = Path(tmp) / "harness.cpp"
            harness_bin = Path(tmp) / "harness"
            harness_cpp.write_text(CPP_ABI_HARNESS, encoding="utf-8")
            compile_cmd = [
                cxx, "-std=c++20", "-pthread", "-O2",
                f"-I{ABI_DIR}",
                str(harness_cpp), str(runtime_lib_path()),
                "-o", str(harness_bin),
                *_san_cxx_flags(),
            ]
            comp = subprocess.run(compile_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, f"harness compile failed:\n{comp.stderr}")
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=30, env=_san_run_env())
            self.assertEqual(run.returncode, 0, f"harness failed with rc={run.returncode}")

    def test_kcenon_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        check = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(check.returncode, 0, f"adapter guarded syntax check failed:\n{check.stderr}")

    def test_kcenon_ecosystem_manifest_main_default_and_develop_override(self):
        import json
        tool = ROOT / "tools/kcenon_deps.py"
        # Default resolves every adapter to main
        env_clean = {k: v for k, v in os.environ.items() if k != "SALUS_KCENON_REF"}
        res_main = subprocess.run(
            [sys.executable, str(tool)],
            capture_output=True, text=True, timeout=20, env=env_clean,
        )
        self.assertEqual(res_main.returncode, 0, res_main.stderr)
        data_main = json.loads(res_main.stdout)
        self.assertEqual(data_main["default_ref"], "main")
        self.assertEqual(data_main["release_ref"], "main")
        for name, info in data_main["repositories"].items():
            self.assertEqual(info["effective_ref"], "main", f"{name} should default to main")

        # --release resolves every adapter to main
        res_rel = subprocess.run(
            [sys.executable, str(tool), "--release"],
            capture_output=True, text=True, timeout=20, env=env_clean,
        )
        self.assertEqual(res_rel.returncode, 0, res_rel.stderr)
        data_rel = json.loads(res_rel.stdout)
        for name, info in data_rel["repositories"].items():
            self.assertEqual(info["effective_ref"], "main", f"{name} should resolve to main with --release")

        # SALUS_KCENON_REF env var overrides ref cleanly
        env_dev = dict(env_clean, SALUS_KCENON_REF="develop")
        res_env = subprocess.run(
            [sys.executable, str(tool), "--repo", "thread_system"],
            capture_output=True, text=True, timeout=20, env=env_dev,
        )
        self.assertEqual(res_env.returncode, 0, res_env.stderr)
        data_env = json.loads(res_env.stdout)
        self.assertEqual(data_env["repositories"]["thread_system"]["effective_ref"], "develop")
        self.assertEqual(
            data_env["repositories"]["thread_system"]["adapter"],
            "runtime/adapters/kcenon_thread_pool.cpp",
        )

    def test_un_destroyed_pool_clean_exit(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = """
#include "salus_rt_pool.h"
#include <cstdint>
int main() {
    int32_t ph = salus_rt_pool_create(2);
    if (ph < 1) return 1;
    if (salus_rt_pool_run_i32(ph, SALUS_RT_PRIO_NORMAL, 9, 4) < 0) return 2;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "leak_teardown.cpp"
            h_bin = Path(tmp) / "leak_teardown"
            h_cpp.write_text(harness_src, encoding="utf-8")
            comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ABI_DIR}",
                 str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin), *_san_cxx_flags()],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=15, env=_san_run_env())
            self.assertEqual(run.returncode, 0, f"un-destroyed pool/exec failed: {run.stderr}")

    def test_external_ops_self_shutdown_reentrancy_and_races(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = r"""
#include "cpu_job_pool.hpp"
#include "salus_rt_pool.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using salus::coop::CpuJobPool;

namespace {
struct MockSlot {
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<bool> active{false};
    std::atomic<bool> destroyed{false};
    std::atomic<int> destroy_calls{0};
    std::atomic<int> peak_active_calls{0};
    std::atomic<int> cancel_pending_calls{0};
    int destroy_fail_countdown = 0;
    bool stop = false;
    std::int64_t next_jid = 1;
    std::deque<std::pair<std::int64_t, void*>> queue;
    std::vector<std::thread> workers;
    std::atomic<std::int64_t> claims{0};
};

struct MockRegistry {
    std::mutex mu;
    std::array<MockSlot, 64> slots;
    std::atomic<std::int32_t> next_handle{1};

    MockSlot* get(std::int32_t h) noexcept {
        if (h < 1 || h >= static_cast<std::int32_t>(slots.size())) return nullptr;
        return &slots[static_cast<std::size_t>(h)];
    }
} g_mock;

const char* mock_name() { return "mock_ext"; }

std::int32_t mock_create_ordered(std::int32_t workers, const std::int32_t*, const std::int32_t*) {
    std::int32_t h = g_mock.next_handle.fetch_add(1, std::memory_order_acq_rel);
    if (h >= static_cast<std::int32_t>(g_mock.slots.size())) return SALUS_RT_ERR_FULL;
    MockSlot* s = &g_mock.slots[static_cast<std::size_t>(h)];
    std::lock_guard<std::mutex> lock(s->mu);
    s->active.store(true, std::memory_order_release);
    s->destroyed.store(false, std::memory_order_release);
    s->destroy_calls.store(0, std::memory_order_relaxed);
    s->peak_active_calls.store(0, std::memory_order_relaxed);
    s->cancel_pending_calls.store(0, std::memory_order_relaxed);
    s->destroy_fail_countdown = 0;
    s->stop = false;
    s->next_jid = 1;
    s->queue.clear();
    s->workers.clear();
    s->claims.store(0, std::memory_order_relaxed);
    for (int32_t w = 0; w < workers; ++w) {
        s->workers.emplace_back([s, w]() {
            for (;;) {
                void* ctx = nullptr;
                std::int64_t jid = 0;
                {
                    std::unique_lock<std::mutex> l(s->mu);
                    s->cv.wait(l, [&] { return s->stop || !s->queue.empty(); });
                    if (s->stop && s->queue.empty()) break;
                    auto front = s->queue.front();
                    s->queue.pop_front();
                    jid = front.first;
                    ctx = front.second;
                }
                if (ctx) {
                    const auto order = static_cast<std::uint64_t>(
                        s->claims.fetch_add(1, std::memory_order_acq_rel) + 1);
                    (void)CpuJobPool::external_trampoline(ctx, static_cast<std::uint32_t>(w), order);
                }
                (void)jid;
            }
        });
    }
    return h;
}

std::int32_t mock_create(std::int32_t workers) {
    return mock_create_ordered(workers, nullptr, nullptr);
}

std::int32_t mock_submit_with_claim(std::int32_t h, std::int32_t, void* ctx, std::int64_t* out_id) {
    MockSlot* s = g_mock.get(h);
    if (!s || !s->active.load(std::memory_order_acquire) || s->destroyed.load(std::memory_order_acquire)) {
        std::abort();
    }
    std::lock_guard<std::mutex> l(s->mu);
    if (s->stop) return SALUS_RT_ERR_CLOSED;
    const std::int64_t id = s->next_jid++;
    s->queue.emplace_back(id, ctx);
    if (out_id) *out_id = id;
    s->cv.notify_one();
    return SALUS_RT_OK;
}

std::int32_t mock_cancel_job(std::int32_t h, std::int64_t jid) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    std::lock_guard<std::mutex> l(s->mu);
    for (auto it = s->queue.begin(); it != s->queue.end(); ++it) {
        if (it->first == jid) {
            s->queue.erase(it);
            return SALUS_RT_OK;
        }
    }
    return SALUS_RT_ERR_NOT_FOUND;
}

std::int32_t mock_cancel_pending(std::int32_t h) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    s->cancel_pending_calls.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> l(s->mu);
    s->queue.clear();
    return SALUS_RT_OK;
}

std::int32_t mock_peak_active(std::int32_t h) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    s->peak_active_calls.fetch_add(1, std::memory_order_relaxed);
    return static_cast<std::int32_t>(s->workers.size());
}

std::int64_t mock_claims(std::int32_t h) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    return s->claims.load(std::memory_order_acquire);
}

std::int32_t mock_queued_count(std::int32_t h) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    std::lock_guard<std::mutex> l(s->mu);
    return static_cast<std::int32_t>(s->queue.size());
}

std::int32_t mock_destroy(std::int32_t h) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    s->destroy_calls.fetch_add(1, std::memory_order_relaxed);
    std::vector<std::thread> to_join;
    {
        std::lock_guard<std::mutex> l(s->mu);
        if (s->destroy_fail_countdown > 0) {
            --s->destroy_fail_countdown;
            return SALUS_RT_ERR_INVALID;
        }
        s->stop = true;
        to_join.swap(s->workers);
        s->cv.notify_all();
    }
    for (auto& t : to_join) {
        if (t.joinable()) t.join();
    }
    s->destroyed.store(true, std::memory_order_release);
    return SALUS_RT_OK;
}

std::int32_t mock_wait(std::int32_t h, std::int64_t, std::int32_t* out) {
    MockSlot* s = g_mock.get(h);
    if (!s || s->destroyed.load(std::memory_order_acquire)) std::abort();
    if (out) *out = 0;
    return SALUS_RT_OK;
}

const CpuJobPool::ExternalPoolOps kMockOps{
    &mock_name,
    &mock_create,
    &mock_create_ordered,
    &mock_submit_with_claim,
    &mock_cancel_job,
    &mock_cancel_pending,
    &mock_peak_active,
    &mock_claims,
    &mock_queued_count,
    &mock_destroy,
    &mock_wait,
};

struct ReentrantCapture {
    CpuJobPool* pool = nullptr;
    std::atomic<int>* dtor_calls = nullptr;
    std::atomic<int>* true_returns = nullptr;
    std::mutex* gate_mu = nullptr;
    std::condition_variable* gate_cv = nullptr;
    bool* gate_release = nullptr;
    bool release_before_shutdown = false;

    ~ReentrantCapture() {
        if (release_before_shutdown && gate_mu && gate_cv && gate_release) {
            {
                std::lock_guard<std::mutex> l(*gate_mu);
                *gate_release = true;
            }
            gate_cv->notify_all();
        }
        if (pool) {
            dtor_calls->fetch_add(1, std::memory_order_relaxed);
            if (pool->try_shut_down()) {
                true_returns->fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (!release_before_shutdown && gate_mu && gate_cv && gate_release) {
            {
                std::lock_guard<std::mutex> l(*gate_mu);
                *gate_release = true;
            }
            gate_cv->notify_all();
        }
    }
};
}  // namespace

int main() {
    CpuJobPool::set_external_backend(&kMockOps);

    // 1. WorkerFrameGuard self-try_shut_down == false, plus failing destroy() preserves ext_handle_.
    {
        const std::int32_t h = g_mock.next_handle.load(std::memory_order_acquire);
        CpuJobPool pool(1);
        auto fut = pool.submit([&]() -> int { return pool.try_shut_down() ? 1 : 0; });
        if (fut.get() != 0) return 1;
        MockSlot* s = g_mock.get(h);
        {
            std::lock_guard<std::mutex> l(s->mu);
            s->destroy_fail_countdown = 1;
        }
        if (pool.try_shut_down()) return 2;
        if (s->destroy_calls.load() != 1 || s->destroyed.load()) return 3;
        const int before_peaks = s->peak_active_calls.load();
        if (pool.peak_active() != 1 || s->peak_active_calls.load() <= before_peaks) return 4;
        if (!pool.try_shut_down()) return 5;
        if (s->destroy_calls.load() != 2 || !s->destroyed.load()) return 6;
        if (pool.peak_active() != 0) return 7;
    }

    // 2. Reentrant capture dtor inside try_shut_down(): try_shut_down() == false (ShutdownFrameGuard).
    {
        std::mutex g_mu;
        std::condition_variable g_cv;
        bool g_entered = false;
        bool g_release = false;
        std::atomic<int> dtor_calls{0};
        std::atomic<int> true_returns{0};

        CpuJobPool pool(1, {{salus::JobPriority::High, salus::JobPriority::Normal}});
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, salus::JobPriority::High, [&](CpuJobPool::Claim) -> int {
            std::unique_lock<std::mutex> l(g_mu);
            g_entered = true;
            g_cv.notify_all();
            g_cv.wait(l, [&] { return g_release; });
            return 10;
        }});
        auto f0 = std::move(pool.submit_prioritized(0, std::move(b0)).front());
        {
            std::unique_lock<std::mutex> l(g_mu);
            if (!g_cv.wait_for(l, std::chrono::seconds(5), [&] { return g_entered; })) return 10;
        }
        std::future<int> f1;
        {
            auto cap = std::make_shared<ReentrantCapture>();
            cap->pool = &pool;
            cap->dtor_calls = &dtor_calls;
            cap->true_returns = &true_returns;
            cap->gate_mu = &g_mu;
            cap->gate_cv = &g_cv;
            cap->gate_release = &g_release;
            cap->release_before_shutdown = false;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back(CpuJobPool::Job{2, salus::JobPriority::Normal, [cap](CpuJobPool::Claim) -> int { return 20; }});
            f1 = std::move(pool.submit_prioritized(0, std::move(b1)).front());
        }
        if (!pool.try_shut_down()) return 11;
        if (dtor_calls.load() != 1 || true_returns.load() != 0) return 12;
        if (f0.get() != 10) return 13;
        (void)f1;
    }

    // 3a. Reentrant capture dtor inside direct cancel_pending() when called from worker -> false.
    {
        std::atomic<int> dtor_calls{0};
        std::atomic<int> true_returns{0};
        CpuJobPool pool(1, {{salus::JobPriority::High, salus::JobPriority::Normal}});
        std::mutex m;
        std::condition_variable cv;
        bool block_release = false;
        std::future<int> f_queued;
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, salus::JobPriority::High, [&](CpuJobPool::Claim) -> int {
            {
                std::unique_lock<std::mutex> l(m);
                cv.wait(l, [&] { return block_release; });
            }
            pool.cancel_pending();
            return 30;
        }});
        auto f0 = std::move(pool.submit_prioritized(0, std::move(b0)).front());
        {
            auto cap = std::make_shared<ReentrantCapture>();
            cap->pool = &pool;
            cap->dtor_calls = &dtor_calls;
            cap->true_returns = &true_returns;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back(CpuJobPool::Job{2, salus::JobPriority::Normal, [cap](CpuJobPool::Claim) -> int { return 31; }});
            f_queued = std::move(pool.submit_prioritized(0, std::move(b1)).front());
        }
        {
            std::lock_guard<std::mutex> l(m);
            block_release = true;
        }
        cv.notify_all();
        if (f0.get() != 30) return 20;
        if (dtor_calls.load() != 1 || true_returns.load() != 0) return 21;
        if (!pool.try_shut_down()) return 22;
        (void)f_queued;
    }

    // 3b. Direct cancel_pending() on main with failing destroy -> dtor try_shut_down() == false, no deadlock.
    {
        const std::int32_t h = g_mock.next_handle.load(std::memory_order_acquire);
        std::mutex g_mu;
        std::condition_variable g_cv;
        bool g_entered = false;
        bool g_release = false;
        std::atomic<int> dtor_calls{0};
        std::atomic<int> true_returns{0};

        CpuJobPool pool(1, {{salus::JobPriority::High, salus::JobPriority::Normal}});
        MockSlot* s = g_mock.get(h);
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, salus::JobPriority::High, [&](CpuJobPool::Claim) -> int {
            std::unique_lock<std::mutex> l(g_mu);
            g_entered = true;
            g_cv.notify_all();
            g_cv.wait(l, [&] { return g_release; });
            return 40;
        }});
        auto f0 = std::move(pool.submit_prioritized(0, std::move(b0)).front());
        {
            std::unique_lock<std::mutex> l(g_mu);
            if (!g_cv.wait_for(l, std::chrono::seconds(5), [&] { return g_entered; })) return 30;
        }
        std::future<int> f1;
        {
            auto cap = std::make_shared<ReentrantCapture>();
            cap->pool = &pool;
            cap->dtor_calls = &dtor_calls;
            cap->true_returns = &true_returns;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back(CpuJobPool::Job{2, salus::JobPriority::Normal, [cap](CpuJobPool::Claim) -> int { return 41; }});
            f1 = std::move(pool.submit_prioritized(0, std::move(b1)).front());
        }
        {
            std::lock_guard<std::mutex> l(s->mu);
            s->destroy_fail_countdown = 1;
        }
        pool.cancel_pending();
        if (dtor_calls.load() != 1 || true_returns.load() != 0) return 31;
        if (s->destroy_calls.load() != 1 || s->destroyed.load()) return 32;
        {
            std::lock_guard<std::mutex> l(g_mu);
            g_release = true;
        }
        g_cv.notify_all();
        if (f0.get() != 40) return 33;
        if (!pool.try_shut_down()) return 34;
        if (s->destroy_calls.load() != 2 || !s->destroyed.load()) return 35;
        (void)f1;
    }

    // 4. Concurrent peak_active / claims / queued_count racing try_shut_down (50 rounds).
    for (int round = 0; round < 50; ++round) {
        CpuJobPool pool(4);
        std::vector<std::future<int>> futs;
        for (int i = 0; i < 4; ++i) {
            futs.push_back(pool.submit([i]() -> int { return i + 1; }));
        }
        std::atomic<bool> stop_readers{false};
        std::atomic<std::uint64_t> ops_count{0};
        auto reader = [&]() {
            while (!stop_readers.load(std::memory_order_acquire)) {
                (void)pool.peak_active();
                (void)pool.claims();
                (void)pool.queued_count();
                ops_count.fetch_add(1, std::memory_order_relaxed);
            }
        };
        std::thread t1(reader);
        std::thread t2(reader);
        while (ops_count.load(std::memory_order_relaxed) < 10) {
            std::this_thread::yield();
        }
        if (!pool.try_shut_down()) return 50;
        stop_readers.store(true, std::memory_order_release);
        t1.join();
        t2.join();
        for (auto& f : futs) {
            try { (void)f.get(); } catch (...) {}
        }
    }

    CpuJobPool::set_external_backend(nullptr);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "ext_ops_guards.cpp"
            h_bin = Path(tmp) / "ext_ops_guards"
            h_cpp.write_text(harness_src, encoding="utf-8")
            proto_dir = ROOT / "compiler/prototype"
            comp = subprocess.run(
                [
                    cxx, "-std=c++20", "-pthread", "-O2",
                    f"-I{ABI_DIR}", f"-I{proto_dir / 'runtime'}", f"-I{proto_dir / 'frontend'}",
                    str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin),
                    *_san_cxx_flags(),
                ],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=30, env=_san_run_env())
            self.assertEqual(run.returncode, 0, f"external ops shutdown guard test failed rc={run.returncode}: {run.stderr}")

    def test_standalone_worker_initiated_exit_no_self_join(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = """
#include "salus_rt_pool.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <thread>

static int32_t exit_worker(void*) {
    std::exit(42);
}

static int32_t blocker_worker(void*) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return 7;
}

int main() {
    int32_t p_other = salus_rt_pool_create(2);
    int32_t p_exit = salus_rt_pool_create(2);
    if (p_other < 1 || p_exit < 1) return 1;
    int64_t j_other = 0;
    int64_t j_exit = 0;
    if (salus_rt_pool_submit(p_other, SALUS_RT_PRIO_NORMAL, blocker_worker, nullptr, &j_other) != SALUS_RT_OK) return 2;
    if (salus_rt_pool_submit(p_exit, SALUS_RT_PRIO_NORMAL, exit_worker, nullptr, &j_exit) != SALUS_RT_OK) return 3;
    int32_t res = 0;
    (void)salus_rt_pool_wait(p_exit, j_exit, &res);
    return 4;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "worker_exit.cpp"
            h_bin = Path(tmp) / "worker_exit"
            h_cpp.write_text(harness_src, encoding="utf-8")
            comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ABI_DIR}",
                 str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin), *_san_cxx_flags()],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=15, env=_san_run_env())
            self.assertEqual(
                run.returncode, 42,
                f"standalone worker exit failed rc={run.returncode} stderr={run.stderr}",
            )

    def test_standalone_self_destroy_and_concurrent_lookup_destroy(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = """
#include "salus_rt_pool.h"
#include "cpu_job_pool.hpp"
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <thread>

struct SelfCtx {
    std::atomic<int32_t> pool{0};
    std::atomic<int32_t> self_rc{999};
};

static int32_t self_destroy_cb(void* raw) {
    auto* ctx = static_cast<SelfCtx*>(raw);
    const int32_t h = ctx->pool.load(std::memory_order_acquire);
    ctx->self_rc.store(salus_rt_pool_destroy(h), std::memory_order_release);
    return 11;
}

static int32_t ok_cb(void*) {
    return 29;
}

struct SpinCtx {
    std::atomic<int32_t> pool{0};
    std::atomic<int32_t> ok_lookups{0};
    std::atomic<bool> saw_not_found{false};
    std::atomic<bool> callback_done{false};
};

static int32_t spin_lookup_cb(void* raw) {
    auto* ctx = static_cast<SpinCtx*>(raw);
    const int32_t h = ctx->pool.load(std::memory_order_acquire);
    while (true) {
        const int32_t q = salus_rt_pool_queued_count(h);
        const int64_t c = salus_rt_pool_claims(h);
        if (q == SALUS_RT_ERR_NOT_FOUND || c == SALUS_RT_ERR_NOT_FOUND) {
            ctx->saw_not_found.store(true, std::memory_order_release);
            break;
        }
        if (q >= 0 && c >= 0) {
            ctx->ok_lookups.fetch_add(1, std::memory_order_acq_rel);
        }
        std::this_thread::yield();
    }
    ctx->callback_done.store(true, std::memory_order_release);
    return 0;
}

int main() {
    SelfCtx sctx;
    int32_t h = salus_rt_pool_create(2);
    if (h < 1) return 1;
    sctx.pool.store(h, std::memory_order_release);
    int64_t j1 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, self_destroy_cb, &sctx, &j1) != SALUS_RT_OK) return 2;
    int32_t out = 0;
    if (salus_rt_pool_wait(h, j1, &out) != SALUS_RT_OK || out != 11) return 3;
    if (sctx.self_rc.load(std::memory_order_acquire) != SALUS_RT_ERR_INVALID) return 4;
    int64_t j2 = 0;
    if (salus_rt_pool_submit(h, SALUS_RT_PRIO_NORMAL, ok_cb, nullptr, &j2) != SALUS_RT_OK) return 5;
    if (salus_rt_pool_wait(h, j2, &out) != SALUS_RT_OK || out != 29) return 6;
    if (salus_rt_pool_destroy(h) != SALUS_RT_OK) return 7;

        // Direct C++ CpuJobPool::try_shut_down() refuses self-join on own worker thread.
        {
            salus::coop::CpuJobPool cpp_pool(1);
            std::atomic<int> self_shut{99};
            auto fut = cpp_pool.submit([&]() -> int {
                self_shut.store(cpp_pool.try_shut_down() ? 1 : 0, std::memory_order_release);
                return 7;
            });
            if (fut.get() != 7 || self_shut.load(std::memory_order_acquire) != 0) return 8;
            if (!cpp_pool.try_shut_down()) return 9;
        }

        // MAJOR-07: Worker drops last std::shared_ptr<CpuJobPool> via explicit reset AND implicit lambda drop.
        {
            auto sp = std::make_shared<salus::coop::CpuJobPool>(1);
            std::shared_ptr<salus::coop::CpuJobPool>* held = &sp;
            (void)held;
            std::future<int> f = sp->submit([pool_copy = sp]() mutable -> int {
                pool_copy.reset();
                return 41;
            });
            sp.reset();
            if (f.get() != 41) return 10;
        }
        {
            auto sp = std::make_shared<salus::coop::CpuJobPool>(2);
            std::future<int> f = sp->submit([pool_copy = sp]() -> int {
                (void)pool_copy;
                return 42;
            });
            sp.reset();
            if (f.get() != 42) return 11;
        }

        for (int round = 0; round < 50; ++round) {
        SpinCtx rctx;
        int32_t rh = salus_rt_pool_create(2);
        if (rh < 1) return 10 + round;
        rctx.pool.store(rh, std::memory_order_release);
        int64_t rj = 0;
        if (salus_rt_pool_submit(rh, SALUS_RT_PRIO_NORMAL, spin_lookup_cb, &rctx, &rj) != SALUS_RT_OK) return 70;
        while (rctx.ok_lookups.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }
        if (salus_rt_pool_destroy(rh) != SALUS_RT_OK) return 71;
        if (rctx.ok_lookups.load(std::memory_order_acquire) < 1) return 72;
        if (!rctx.saw_not_found.load(std::memory_order_acquire)) return 73;
        if (!rctx.callback_done.load(std::memory_order_acquire)) return 74;
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "self_destroy.cpp"
            h_bin = Path(tmp) / "self_destroy"
            h_cpp.write_text(harness_src, encoding="utf-8")
            proto_dir = ROOT / "compiler/prototype"
            cmd = [
                cxx, "-std=c++20", "-pthread", "-O2",
                f"-I{ABI_DIR}", f"-I{proto_dir / 'runtime'}", f"-I{proto_dir / 'frontend'}",
                str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin),
                *_san_cxx_flags(),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=30, env=_san_run_env())
            self.assertEqual(
                run.returncode, 0,
                f"standalone self-destroy / concurrent teardown failed rc={run.returncode} stderr={run.stderr}",
            )

    def test_reverse_exit_order_quiesce_after_pool_registry_destroyed(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = r"""
#include "salus_rt_handle_table.hpp"
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <unistd.h>

namespace {
struct ReverseOrderGuard {
    std::atomic<int> started{0};
    std::atomic<int> seen_ticks{0};
    ~ReverseOrderGuard() {
        // Constructed BEFORE PoolRegistry so it is destroyed AFTER ~PoolRegistry().
        auto& q = salus::rt::exit_quiesce_registry();
        if (q.active_pool_quiesce_count() != 0) _exit(91);
        if (!q.quiesce_all_pools()) _exit(92);
        if (salus_rt_pool_create(1) != SALUS_RT_ERR_CLOSED) _exit(93);
        if (seen_ticks.load(std::memory_order_acquire) < 1) _exit(94);
    }
};

ReverseOrderGuard& reverse_guard() noexcept {
    static ReverseOrderGuard g;
    return g;
}

int32_t worker_tick_cb(void* raw) {
    auto* g = static_cast<ReverseOrderGuard*>(raw);
    g->started.fetch_add(1, std::memory_order_acq_rel);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    g->seen_ticks.fetch_add(1, std::memory_order_acq_rel);
    return 1;
}
} // namespace

int main() {
    auto& g = reverse_guard();
    if (salus::rt::exit_quiesce_registry().active_pool_quiesce_count() != 0) return 10;
    int32_t ph = salus_rt_pool_create(2);
    if (ph < 1) return 1;
    if (salus::rt::exit_quiesce_registry().active_pool_quiesce_count() < 1) return 11;
    int64_t jid = 0;
    if (salus_rt_pool_submit(ph, SALUS_RT_PRIO_NORMAL, worker_tick_cb, &g, &jid) != SALUS_RT_OK) return 2;
    int32_t out = 0;
    if (salus_rt_pool_wait(ph, jid, &out) != SALUS_RT_OK || out != 1) return 3;
    // Submit another un-waited job and exit normally while in-flight so ~PoolRegistry() runs before ~ReverseOrderGuard().
    int64_t jid2 = 0;
    if (salus_rt_pool_submit(ph, SALUS_RT_PRIO_NORMAL, worker_tick_cb, &g, &jid2) != SALUS_RT_OK) return 4;
    while (g.started.load(std::memory_order_acquire) < 2) {
        std::this_thread::yield();
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "rev_exit.cpp"
            h_bin = Path(tmp) / "rev_exit"
            h_cpp.write_text(harness_src, encoding="utf-8")
            proto_dir = ROOT / "compiler/prototype"
            cmd = [
                cxx, "-std=c++20", "-pthread", "-O2",
                f"-I{ABI_DIR}", f"-I{proto_dir / 'runtime'}",
                str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin),
                *_san_cxx_flags(),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            for _ in range(4):
                run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=15, env=_san_run_env())
                self.assertEqual(run.returncode, 0, f"reverse exit order failed rc={run.returncode} stderr={run.stderr}")

    def test_external_failed_destroy_retains_callback_context(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        harness_src = r"""
#include "cpu_job_pool.hpp"
#include "salus_rt_pool.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace {
struct MockExtState {
    std::mutex mu;
    std::condition_variable cv;
    bool dequeued = false;
    bool proceed = false;
    bool trampoline_done = false;
    std::atomic<int32_t> trampoline_rc{0};
    void* raw_ctx = nullptr;
    std::thread worker;
};

MockExtState* g_mock = nullptr;

int32_t mock_create(int32_t) { return 1; }
int32_t mock_create_ordered(int32_t, const int32_t*, const int32_t*) { return 1; }
int32_t mock_cancel_pending(int32_t) { return SALUS_RT_OK; }
int32_t mock_destroy_fail(int32_t) { return SALUS_RT_ERR_PANIC; }

int32_t mock_submit_with_claim(int32_t, int32_t, void* ctx, int64_t* out_job_id) {
    *out_job_id = 1;
    g_mock->raw_ctx = ctx;
    g_mock->worker = std::thread([]() {
        {
            std::lock_guard<std::mutex> lk(g_mock->mu);
            g_mock->dequeued = true;
        }
        g_mock->cv.notify_all();
        {
            std::unique_lock<std::mutex> lk(g_mock->mu);
            g_mock->cv.wait(lk, []() { return g_mock->proceed; });
        }
        const int32_t rc = salus::coop::CpuJobPool::external_trampoline(g_mock->raw_ctx, 0, 1);
        g_mock->trampoline_rc.store(rc, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(g_mock->mu);
            g_mock->trampoline_done = true;
        }
        g_mock->cv.notify_all();
    });
    return SALUS_RT_OK;
}
} // namespace

int main() {
    MockExtState mock;
    g_mock = &mock;
    salus::coop::CpuJobPool::ExternalPoolOps ops{};
    ops.create = mock_create;
    ops.create_ordered = mock_create_ordered;
    ops.submit_with_claim = mock_submit_with_claim;
    ops.cancel_pending = mock_cancel_pending;
    ops.destroy = mock_destroy_fail;
    salus::coop::CpuJobPool::set_external_backend(&ops);

    std::future<int> fut;
    {
        auto pool = std::make_unique<salus::coop::CpuJobPool>(1);
        fut = pool->submit([]() -> int { return 77; });
        {
            std::unique_lock<std::mutex> lk(mock.mu);
            if (!mock.cv.wait_for(lk, std::chrono::seconds(5), [&]() { return mock.dequeued; })) {
                salus::coop::CpuJobPool::set_external_backend(nullptr);
                return 1;
            }
        }
        // Destroy pool while destroy() returns SALUS_RT_ERR_PANIC and worker is paused before external_trampoline.
        pool.reset();
    }

    {
        std::lock_guard<std::mutex> lk(mock.mu);
        mock.proceed = true;
    }
    mock.cv.notify_all();
    if (mock.worker.joinable()) mock.worker.join();
    if (!mock.trampoline_done || mock.trampoline_rc.load(std::memory_order_acquire) != 0) {
        salus::coop::CpuJobPool::set_external_backend(nullptr);
        return 2;
    }
    try {
        (void)fut.get();
        salus::coop::CpuJobPool::set_external_backend(nullptr);
        return 3;
    } catch (const std::future_error&) {
    }

    // Phase 2: try_shut_down() reentrantly drops the last external handle via queued capture destruction.
    MockExtState mock2;
    g_mock = &mock2;
    std::future<int> fut2;
    salus::coop::CpuJobPool* raw_pool = nullptr;
    {
        auto sp = std::make_shared<salus::coop::CpuJobPool>(1);
        raw_pool = sp.get();
        fut2 = sp->submit([sp]() -> int {
            (void)sp;
            return 88;
        });
        sp.reset();
        {
            std::unique_lock<std::mutex> lk(mock2.mu);
            if (!mock2.cv.wait_for(lk, std::chrono::seconds(5), [&]() { return mock2.dequeued; })) {
                salus::coop::CpuJobPool::set_external_backend(nullptr);
                return 4;
            }
        }
        if (raw_pool->try_shut_down()) {
            salus::coop::CpuJobPool::set_external_backend(nullptr);
            return 5;
        }
    }
    {
        std::lock_guard<std::mutex> lk(mock2.mu);
        mock2.proceed = true;
    }
    mock2.cv.notify_all();
    if (mock2.worker.joinable()) mock2.worker.join();
    salus::coop::CpuJobPool::set_external_backend(nullptr);
    g_mock = nullptr;

    if (!mock2.trampoline_done || mock2.trampoline_rc.load(std::memory_order_acquire) != 0) return 6;
    try {
        (void)fut2.get();
        return 7;
    } catch (const std::future_error&) {
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "ext_fail_destroy.cpp"
            h_bin = Path(tmp) / "ext_fail_destroy"
            h_cpp.write_text(harness_src, encoding="utf-8")
            proto_dir = ROOT / "compiler/prototype"
            cmd = [
                cxx, "-std=c++20", "-pthread", "-O2",
                f"-I{ABI_DIR}", f"-I{proto_dir / 'runtime'}", f"-I{proto_dir / 'frontend'}",
                str(h_cpp), str(runtime_lib_path()), "-o", str(h_bin),
                *_san_cxx_flags(),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=30, env=_san_run_env())
            self.assertEqual(run.returncode, 0, f"failed destroy retention test failed rc={run.returncode} stderr={run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
        RUNTIME_LIB = BINARY.parent / "libsalus_rt.a"
    unittest.main()
