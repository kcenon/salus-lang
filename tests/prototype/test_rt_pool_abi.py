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
                build = subprocess.run(
                    [str(BINARY), "build", *extra, "-o", str(out_bin), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(build.returncode, 0, f"{label} build failed:\n{build.stdout}\n{build.stderr}")
                run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30)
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
                str(harness_cpp), str(RUNTIME_LIB),
                "-o", str(harness_bin),
            ]
            comp = subprocess.run(compile_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, f"harness compile failed:\n{comp.stderr}")
            run = subprocess.run([str(harness_bin)], capture_output=True, text=True, timeout=30)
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
#include "salus_rt_exec.h"
#include "salus_rt_pool.h"
#include <cstdint>
static int32_t noop_poll(void*, salus_rt_poll_context*) { return SALUS_RT_POLL_READY; }
int main() {
    int32_t ph = salus_rt_pool_create(2);
    if (ph < 1) return 1;
    if (salus_rt_pool_run_i32(ph, SALUS_RT_PRIO_NORMAL, 9, 4) < 0) return 2;
    int32_t eh = salus_rt_exec_create(2);
    if (eh < 1) return 3;
    uint64_t tid = 0;
    if (salus_rt_exec_spawn_send(eh, &noop_poll, nullptr, nullptr, &tid) != SALUS_RT_EXEC_OK) return 4;
    uint64_t done = 0;
    if (salus_rt_exec_run_until_idle(eh, &done) != SALUS_RT_EXEC_OK || done != 1) return 5;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            h_cpp = Path(tmp) / "leak_teardown.cpp"
            h_bin = Path(tmp) / "leak_teardown"
            h_cpp.write_text(harness_src, encoding="utf-8")
            comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", "-O2", f"-I{ABI_DIR}", str(h_cpp), str(RUNTIME_LIB), "-o", str(h_bin)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(h_bin)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"un-destroyed pool/exec failed: {run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
        RUNTIME_LIB = BINARY.parent / "libsalus_rt.a"
    unittest.main()
