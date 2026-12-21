#!/usr/bin/env python3
"""Unit tests for the stackless coroutine executor ABI (salus_rt_exec_*),
zero-worker native async runtime execution, and IoReactor readiness.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROTO_DIR = ROOT / "compiler/prototype"
BINARY = PROTO_DIR / "build/salus"
RUNTIME_LIB = PROTO_DIR / "build/libsalus_rt.a"
SAN_RUNTIME_LIB = PROTO_DIR / "build/libsalus_rt_sanitized.a"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_thread_pool.cpp"


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_cc():
    for name in (os.environ.get("SALUS_CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


EXEC_HARNESS_CPP = r"""
#include "salus_rt_exec.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

struct SendTask {
    std::atomic<int>* completed;
    std::mutex* tid_mu;
    std::unordered_set<std::thread::id>* tids;
    std::mutex* wake_mu;
    std::condition_variable* wake_cv;
    std::vector<salus_rt_waker*>* pending_wakes;
    int stage = 0;
};

static int32_t send_task_poll(void* raw, salus_rt_poll_context* cx) {
    auto* t = static_cast<SendTask*>(raw);
    if (t->stage == 0) {
        t->stage = 1;
        salus_rt_waker* cloned = salus_rt_waker_clone(cx->waker);
        std::lock_guard<std::mutex> lock(*t->wake_mu);
        t->pending_wakes->push_back(cloned);
        t->wake_cv->notify_one();
        return SALUS_RT_POLL_PENDING;
    }
    if (t->stage == 1) {
        t->stage = 2;
        salus_rt_waker_wake(cx->waker);
        return SALUS_RT_POLL_PENDING;
    }
    {
        std::lock_guard<std::mutex> lock(*t->tid_mu);
        t->tids->insert(std::this_thread::get_id());
    }
    t->completed->fetch_add(1, std::memory_order_relaxed);
    return SALUS_RT_POLL_READY;
}

static void send_task_drop(void* raw) { delete static_cast<SendTask*>(raw); }

struct LocalTask {
    std::thread::id expected_tid;
    std::atomic<int>* completed;
    std::atomic<int>* wrong_tid;
    int step = 0;
};

static int32_t local_task_poll(void* raw, salus_rt_poll_context* cx) {
    auto* t = static_cast<LocalTask*>(raw);
    if (std::this_thread::get_id() != t->expected_tid) {
        t->wrong_tid->fetch_add(1, std::memory_order_relaxed);
    }
    if (t->step == 0) {
        t->step = 1;
        salus_rt_waker_wake(cx->waker);
        return SALUS_RT_POLL_PENDING;
    }
    t->completed->fetch_add(1, std::memory_order_relaxed);
    return SALUS_RT_POLL_READY;
}

static void local_task_drop(void* raw) { delete static_cast<LocalTask*>(raw); }

struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
};

static int32_t gate_poll(void* raw, salus_rt_poll_context*) {
    auto* g = static_cast<Gate*>(raw);
    std::unique_lock<std::mutex> lock(g->mu);
    g->entered = true;
    g->cv.notify_all();
    g->cv.wait(lock, [&] { return g->release; });
    return SALUS_RT_POLL_READY;
}

static int32_t noop_poll(void*, salus_rt_poll_context*) { return SALUS_RT_POLL_READY; }

struct ParkedTask {
    std::atomic<int>* polled;
    std::atomic<int>* dropped;
};

static int32_t parked_poll(void* raw, salus_rt_poll_context*) {
    static_cast<ParkedTask*>(raw)->polled->fetch_add(1, std::memory_order_relaxed);
    return SALUS_RT_POLL_PENDING;
}

static void parked_drop(void* raw) {
    auto* t = static_cast<ParkedTask*>(raw);
    t->dropped->fetch_add(1, std::memory_order_relaxed);
    delete t;
}

struct CaptureWakerTask {
    salus_rt_waker** slot;
    std::atomic<int>* dropped;
    int stage = 0;
};

static int32_t capture_waker_poll(void* raw, salus_rt_poll_context* cx) {
    auto* t = static_cast<CaptureWakerTask*>(raw);
    if (t->stage == 0) {
        t->stage = 1;
        *t->slot = salus_rt_waker_clone(cx->waker);
        return SALUS_RT_POLL_PENDING;
    }
    return SALUS_RT_POLL_READY;
}

static void capture_waker_drop(void* raw) {
    auto* t = static_cast<CaptureWakerTask*>(raw);
    t->dropped->fetch_add(1, std::memory_order_relaxed);
    delete t;
}

int main() {
    if (std::strcmp(salus_rt_exec_backend_name(), "standalone") != 0) return 1;
    if (salus_rt_exec_create(-1) != SALUS_RT_EXEC_ERR_INVALID) return 2;
    if (salus_rt_exec_create(65) != SALUS_RT_EXEC_ERR_INVALID) return 31;
    if (salus_rt_exec_destroy(999) != SALUS_RT_EXEC_ERR_NOT_FOUND) return 3;

    // workers = 0 creates a single-thread caller-pinned poller for both send and local tasks.
    {
        const int32_t h0 = salus_rt_exec_create(0);
        if (h0 < 1 || salus_rt_exec_worker_count(h0) != 0) return 32;
        std::atomic<int> zero_done{0};
        std::atomic<int> zero_wrong{0};
        const std::thread::id caller = std::this_thread::get_id();
        auto* lt = new LocalTask{caller, &zero_done, &zero_wrong};
        if (salus_rt_exec_spawn_local(h0, local_task_poll, local_task_drop, lt, nullptr) != SALUS_RT_EXEC_OK) {
            local_task_drop(lt);
            return 33;
        }
        auto* st = new LocalTask{caller, &zero_done, &zero_wrong};
        if (salus_rt_exec_spawn_send(h0, local_task_poll, local_task_drop, st, nullptr) != SALUS_RT_EXEC_OK) {
            local_task_drop(st);
            return 34;
        }
        uint64_t zero_completed = 0;
        if (salus_rt_exec_run_until_idle(h0, &zero_completed) != SALUS_RT_EXEC_OK) return 35;
        if (zero_completed != 2 || zero_done.load() != 2 || zero_wrong.load() != 0) return 36;
        if (salus_rt_exec_destroy(h0) != SALUS_RT_EXEC_OK) return 37;
    }

    const int32_t h = salus_rt_exec_create(4);
    if (h < 1 || salus_rt_exec_worker_count(h) != 4) return 4;
    if (salus_rt_exec_spawn_send(h, nullptr, nullptr, nullptr, nullptr) != SALUS_RT_EXEC_ERR_INVALID) return 5;

    // 10,000 concurrent multi-step send tasks across 4 workers + external waker thread.
    constexpr int kSendTasks = 10000;
    std::atomic<int> send_done{0};
    std::mutex tid_mu;
    std::unordered_set<std::thread::id> worker_tids;
    std::mutex wake_mu;
    std::condition_variable wake_cv;
    std::vector<salus_rt_waker*> pending_wakes;
    bool waker_stop = false;

    std::thread waker_thread([&] {
        int woken = 0;
        while (woken < kSendTasks) {
            std::vector<salus_rt_waker*> batch;
            {
                std::unique_lock<std::mutex> lock(wake_mu);
                wake_cv.wait(lock, [&] { return !pending_wakes.empty() || waker_stop; });
                batch.swap(pending_wakes);
            }
            for (salus_rt_waker* w : batch) {
                salus_rt_waker_wake(w);
                salus_rt_waker_drop(w);
                ++woken;
            }
        }
    });

    for (int i = 0; i < kSendTasks; ++i) {
        auto* task = new SendTask{&send_done, &tid_mu, &worker_tids, &wake_mu, &wake_cv, &pending_wakes};
        uint64_t tid = 0;
        if (salus_rt_exec_spawn_send(h, send_task_poll, send_task_drop, task, &tid) != SALUS_RT_EXEC_OK) {
            send_task_drop(task);
            waker_stop = true;
            wake_cv.notify_all();
            waker_thread.join();
            return 6;
        }
    }

    // Also run 500 LocalSet caller-pinned tasks on this executor.
    constexpr int kLocalTasks = 500;
    std::atomic<int> local_done{0};
    std::atomic<int> local_wrong_tid{0};
    const std::thread::id caller_tid = std::this_thread::get_id();
    for (int i = 0; i < kLocalTasks; ++i) {
        auto* task = new LocalTask{caller_tid, &local_done, &local_wrong_tid};
        if (salus_rt_exec_spawn_local(h, local_task_poll, local_task_drop, task, nullptr) != SALUS_RT_EXEC_OK) {
            local_task_drop(task);
            return 7;
        }
    }

    waker_thread.join();
    uint64_t total_completed = 0;
    if (salus_rt_exec_run_until_idle(h, &total_completed) != SALUS_RT_EXEC_OK) return 8;
    if (send_done.load() != kSendTasks) return 9;
    if (local_done.load() != kLocalTasks || local_wrong_tid.load() != 0) return 10;
    if (total_completed != static_cast<uint64_t>(kSendTasks + kLocalTasks)) return 11;
    if (worker_tids.empty() || worker_tids.size() > 4) return 12;
    if (salus_rt_exec_live_tasks(h) != 0) return 13;
    if (salus_rt_exec_destroy(h) != SALUS_RT_EXEC_OK) return 14;
    if (salus_rt_exec_destroy(h) != SALUS_RT_EXEC_ERR_NOT_FOUND) return 15;

    // Generational ABA check: new executor handle differs and old handle remains rejected.
    const int32_t h2 = salus_rt_exec_create(1);
    if (h2 < 1 || h2 == h) return 16;
    if (salus_rt_exec_live_tasks(h) != SALUS_RT_EXEC_ERR_NOT_FOUND) return 17;

    // Backpressure check (65536 live tasks cap; gate occupies 1 slot, so 65535 fit).
    Gate gate;
    if (salus_rt_exec_spawn_send(h2, gate_poll, nullptr, &gate, nullptr) != SALUS_RT_EXEC_OK) return 18;
    {
        std::unique_lock<std::mutex> lock(gate.mu);
        if (!gate.cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; })) return 19;
    }
    constexpr int kQueueCap = 65536;
    for (int i = 0; i < kQueueCap - 1; ++i) {
        const int32_t rc = salus_rt_exec_spawn_send(h2, noop_poll, nullptr, nullptr, nullptr);
        if (rc != SALUS_RT_EXEC_OK) return 20;
    }
    if (salus_rt_exec_spawn_send(h2, noop_poll, nullptr, nullptr, nullptr) != SALUS_RT_EXEC_ERR_FULL) return 21;
    {
        std::lock_guard<std::mutex> lock(gate.mu);
        gate.release = true;
        gate.cv.notify_all();
    }
    if (salus_rt_exec_run_until_idle(h2, &total_completed) != SALUS_RT_EXEC_OK) return 22;
    if (total_completed != static_cast<uint64_t>(kQueueCap)) return 23;
    if (salus_rt_exec_destroy(h2) != SALUS_RT_EXEC_OK) return 24;

    // Parked tasks cleanup + post-destroy waker safety check (tested under ASan/UBSan).
    const int32_t hp = salus_rt_exec_create(2);
    if (hp < 1) return 25;
    std::atomic<int> parked_polled{0};
    std::atomic<int> parked_dropped{0};
    for (int i = 0; i < 64; ++i) {
        auto* t = new ParkedTask{&parked_polled, &parked_dropped};
        if (salus_rt_exec_spawn_send(hp, parked_poll, parked_drop, t, nullptr) != SALUS_RT_EXEC_OK) return 26;
    }
    salus_rt_waker* late_waker = nullptr;
    std::atomic<int> cap_dropped{0};
    auto* cap = new CaptureWakerTask{&late_waker, &cap_dropped};
    if (salus_rt_exec_spawn_local(hp, capture_waker_poll, capture_waker_drop, cap, nullptr) != SALUS_RT_EXEC_OK) {
        return 27;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (parked_polled.load() < 64 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (parked_polled.load() != 64) return 28;
    if (salus_rt_exec_destroy(hp) != SALUS_RT_EXEC_OK) return 29;
    if (parked_dropped.load() != 64 || cap_dropped.load() != 1) return 30;
    if (late_waker) {
        salus_rt_waker_wake(late_waker);
        salus_rt_waker_drop(late_waker);
    }
    return 0;
}
"""


SALUS_10K_ASYNC_PROGRAM = """module ten_k_async;

async fn leaf(ch: Channel<i32>) {
    ch.send(1).await;
}

async fn chunk(count: i32, out: Channel<i32>) {
    task::scope(async |s| {
        var i: i32 = 0;
        while i < count {
            s.spawn(leaf(out));
            i += 1;
        }
    }).await;
}

async fn consumer(ch: Channel<i32>, total: i32) {
    var sum: i32 = 0;
    var i: i32 = 0;
    while i < total {
        sum += ch.recv().await;
        i += 1;
    }
    io::println(sum);
}

async fn main() {
    let ch = channel::bounded(64);
    task::scope(async |s| {
        s.spawn(consumer(ch, 10000));
        var g: i32 = 0;
        while g < 100 {
            s.spawn(chunk(100, ch));
            g += 1;
        }
    }).await;
}
"""


PROBE_CPP = r"""
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>

#if defined(__APPLE__)
#include <mach/mach.h>
static int current_os_threads() {
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) return -1;
    if (list) vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), count * sizeof(thread_t));
    return static_cast<int>(count);
}
#else
#include <fstream>
#include <string>
static int current_os_threads() {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("Threads:", 0) == 0) {
            return std::stoi(line.substr(8));
        }
    }
    return -1;
}
#endif

extern "C" uint64_t salus_rt_legacy_worker_spawns(void) noexcept;

namespace {
struct ThreadMonitor {
    std::atomic<bool> stop{false};
    std::atomic<int> peak{0};
    std::thread sampler;

    ThreadMonitor() {
        update_peak();
        sampler = std::thread([this] {
            while (!stop.load(std::memory_order_relaxed)) {
                update_peak();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }

    void update_peak() {
        const int n = current_os_threads();
        int cur = peak.load(std::memory_order_relaxed);
        while (n > cur && !peak.compare_exchange_weak(cur, n, std::memory_order_relaxed)) {}
    }

    ~ThreadMonitor() {
        stop.store(true, std::memory_order_relaxed);
        if (sampler.joinable()) sampler.join();
        std::fprintf(stderr, "LEGACY_SPAWNS=%llu PEAK_OS_THREADS=%d\n",
                     static_cast<unsigned long long>(salus_rt_legacy_worker_spawns()),
                     peak.load());
    }
};
ThreadMonitor g_monitor;
}
"""


SALUS_COOP_TCP_PROGRAM = """module coop_tcp_test;

async fn srv_slow(ready: Channel<i32>, port_out: Channel<i32>, done: Channel<i32>) {
    let listener = tcp::listen_loopback_plaintext(0);
    let port = tcp::port(listener);
    port_out.send(port).await;
    let stream = tcp::accept(listener, 3000);
    ready.send(1).await;
    let buf = bytes::new(4);
    let n = tcp::read(stream, buf, 4, 3000);
    assert(n == 4);
    let w = tcp::write(stream, buf, 3000);
    assert(w == 4);
    let ch0 = bytes::get(buf, 0);
    tcp::close_stream(stream);
    tcp::close_listener(listener);
    done.send(ch0).await;
}

async fn srv_fast(port_out: Channel<i32>, done: Channel<i32>) {
    let listener = tcp::listen_loopback_plaintext(0);
    let port = tcp::port(listener);
    port_out.send(port).await;
    let stream = tcp::accept(listener, 3000);
    let buf = bytes::new(4);
    let n = tcp::read(stream, buf, 4, 3000);
    assert(n == 4);
    let w = tcp::write(stream, buf, 3000);
    assert(w == 4);
    let ch0 = bytes::get(buf, 0);
    tcp::close_stream(stream);
    tcp::close_listener(listener);
    done.send(ch0).await;
}

async fn cli_slow(port: i32, accepted: Channel<i32>, c1_connected: Channel<i32>, gate: Channel<i32>, done: Channel<i32>) {
    let stream = tcp::try_connect_loopback_plaintext(port, 3000);
    let st = tcp::connect_status(stream);
    assert(st == 0);
    accepted.recv().await;
    c1_connected.send(1).await;
    gate.recv().await;
    let msg = bytes::from_text("slow", 4);
    let w = tcp::write(stream, msg, 3000);
    assert(w == 4);
    let reply = bytes::new(4);
    let r = tcp::read(stream, reply, 4, 3000);
    assert(r == 4);
    let ch0 = bytes::get(reply, 0);
    tcp::close_stream(stream);
    done.send(ch0).await;
}

async fn cli_fast(port: i32, c1_connected: Channel<i32>, gate: Channel<i32>, done: Channel<i32>) {
    c1_connected.recv().await;
    let stream = tcp::try_connect_loopback_plaintext(port, 3000);
    let st = tcp::connect_status(stream);
    assert(st == 0);
    let msg = bytes::from_text("fast", 4);
    let w = tcp::write(stream, msg, 3000);
    assert(w == 4);
    let reply = bytes::new(4);
    let r = tcp::read(stream, reply, 4, 3000);
    assert(r == 4);
    let ch0 = bytes::get(reply, 0);
    tcp::close_stream(stream);
    gate.send(1).await;
    done.send(ch0).await;
}

async fn main() {
    let p1_ch = channel::bounded(1);
    let p2_ch = channel::bounded(1);
    let s1_accepted = channel::bounded(1);
    let c1_connected = channel::bounded(1);
    let gate = channel::bounded(1);
    let s_done = channel::bounded(2);
    let c_done = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(srv_slow(s1_accepted, p1_ch, s_done));
        s.spawn(srv_fast(p2_ch, s_done));
        let p1 = p1_ch.recv().await;
        let p2 = p2_ch.recv().await;
        s.spawn(cli_slow(p1, s1_accepted, c1_connected, gate, c_done));
        s.spawn(cli_fast(p2, c1_connected, gate, c_done));
    }).await;
    let total = c_done.recv().await + c_done.recv().await;
    io::println(total);
}
"""


IO_REACTOR_HARNESS_CPP = r"""
#include "io_reactor.hpp"

#include <chrono>
#include <fcntl.h>
#include <unistd.h>

static void set_nonblock(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int main() {
    using salus::coop::IoInterest;
    using salus::coop::IoReactor;

    int fds[2]{-1, -1};
    if (::pipe(fds) != 0) return 1;
    set_nonblock(fds[0]);
    set_nonblock(fds[1]);

    IoReactor reactor;
    bool got_timeout = false;
    std::int32_t timeout_st = 0;
    reactor.register_wait(fds[0], IoInterest::Read, IoReactor::Clock::now() + std::chrono::milliseconds(15),
                          [&](std::int32_t st) {
                              got_timeout = true;
                              timeout_st = st;
                          });
    while (reactor.has_pending()) {
        if (!reactor.poll_once(100)) break;
    }
    if (!got_timeout || timeout_st != -2) return 2;

    bool got_cancel = false;
    const auto tok = reactor.register_wait(fds[0], IoInterest::Read, IoReactor::Clock::now() + std::chrono::seconds(2),
                                           [&](std::int32_t) { got_cancel = true; });
    reactor.cancel_wait(tok);
    if (reactor.has_pending() || got_cancel) return 3;

    bool got_read = false;
    std::int32_t read_st = -99;
    reactor.register_wait(fds[0], IoInterest::Read, IoReactor::Clock::now() + std::chrono::seconds(2),
                          [&](std::int32_t st) {
                              got_read = true;
                              read_st = st;
                          });
    const char byte = 'x';
    if (::write(fds[1], &byte, 1) != 1) return 4;
    if (!reactor.poll_once(100)) return 5;
    if (!got_read || read_st != 0) return 6;

    // Close write end -> EOF must wake reader with status 0.
    char tmp = 0;
    while (::read(fds[0], &tmp, 1) == 1) {}
    bool got_eof = false;
    std::int32_t eof_st = -99;
    reactor.register_wait(fds[0], IoInterest::Read, IoReactor::Clock::now() + std::chrono::seconds(2),
                          [&](std::int32_t st) {
                              got_eof = true;
                              eof_st = st;
                          });
    ::close(fds[1]);
    if (!reactor.poll_once(100)) return 7;
    if (!got_eof || eof_st != 0) return 8;
    ::close(fds[0]);
    return 0;
}
"""


class RuntimeExecutorAbiTests(unittest.TestCase):
    def test_c99_header_and_kcenon_stub_syntax(self):
        cc = find_cc()
        cxx = find_cxx()
        if not cc or not cxx:
            self.skipTest("C/C++ compiler not found")
        with tempfile.TemporaryDirectory() as tmp:
            hdr_c = Path(tmp) / "hdr.c"
            hdr_c.write_text('#include "salus_rt_exec.h"\nint ok(void) { return SALUS_RT_EXEC_OK; }\n',
                             encoding="utf-8")
            res_c = subprocess.run(
                [cc, "-std=c99", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                 f"-I{ABI_DIR}", str(hdr_c)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(res_c.returncode, 0, f"C99 header check failed:\n{res_c.stderr}")

            res_stub = subprocess.run(
                [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                 f"-I{ABI_DIR}", str(ADAPTER_SRC)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(res_stub.returncode, 0, f"kcenon stub syntax check failed:\n{res_stub.stderr}")

    def test_standalone_exec_10k_tasks_local_set_backpressure_and_asan_parked(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(RUNTIME_LIB.is_file(), f"missing {RUNTIME_LIB}")
        variants = [("release", RUNTIME_LIB, [])]
        if SAN_RUNTIME_LIB.is_file():
            variants.append((
                "asan", SAN_RUNTIME_LIB,
                ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"],
            ))
        with tempfile.TemporaryDirectory() as tmp:
            harness_cpp = Path(tmp) / "exec_harness.cpp"
            harness_cpp.write_text(EXEC_HARNESS_CPP, encoding="utf-8")
            for label, rt_lib, extra_flags in variants:
                with self.subTest(variant=label):
                    out_bin = Path(tmp) / f"exec_harness_{label}"
                    cmd = [cxx, "-std=c++20", "-pthread", "-O2", *extra_flags, f"-I{ABI_DIR}",
                           str(harness_cpp), str(rt_lib), "-o", str(out_bin)]
                    comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                    self.assertEqual(comp.returncode, 0, f"{label} compile failed:\n{comp.stderr}")
                    env = os.environ.copy()
                    if label == "asan":
                        env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
                    run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30, env=env)
                    self.assertEqual(run.returncode, 0, f"{label} harness failed (rc={run.returncode}):\n{run.stderr}")

    def test_salus_10k_async_tasks_zero_legacy_spawns_and_bounded_threads(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(BINARY.is_file(), f"missing {BINARY}")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "ten_k.sal"
            src.write_text(SALUS_10K_ASYNC_PROGRAM, encoding="utf-8")

            # Verify AST interpreter and MIR VM handle 10,000+ concurrent async tasks cleanly.
            for label, cmd in (
                ("ast", [str(BINARY), "run", str(src)]),
                ("mir", [str(BINARY), "run", "--engine", "mir", str(src)]),
            ):
                with self.subTest(engine=label):
                    res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                    self.assertEqual((res.returncode, res.stdout, res.stderr), (0, "10000\n", ""), f"{label} failed")

            # Emit LLVM IR and link with our thread-monitor probe against libsalus_rt.a to verify
            # 0 legacy Worker spawns and strictly bounded OS thread count.
            ll = tmp_path / "ten_k.ll"
            emit = subprocess.run([str(BINARY), "emit-llvm", str(src)], capture_output=True, text=True, timeout=30)
            self.assertEqual(emit.returncode, 0, emit.stderr)
            ll.write_text(emit.stdout, encoding="utf-8")

            probe_cpp = tmp_path / "probe.cpp"
            probe_cpp.write_text(PROBE_CPP, encoding="utf-8")
            probed_bin = tmp_path / "ten_k_probed"
            comp = subprocess.run(
                [cxx, "-std=c++20", "-pthread", "-O2", "-Wno-override-module",
                 str(ll), str(probe_cpp), str(RUNTIME_LIB), "-o", str(probed_bin)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, f"probe link failed:\n{comp.stderr}")
            run = subprocess.run([str(probed_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, "10000\n")
            self.assertIn("LEGACY_SPAWNS=0 ", run.stderr, run.stderr)
            peak_tok = [tok for tok in run.stderr.strip().split() if tok.startswith("PEAK_OS_THREADS=")]
            self.assertTrue(peak_tok, run.stderr)
            peak_threads = int(peak_tok[0].split("=", 1)[1])
            self.assertLessEqual(peak_threads, 8, f"expected bounded OS threads, saw {peak_threads}: {run.stderr}")

            # Also run ASan+UBSan native build on 10k async tasks if sanitized runtime is present.
            if SAN_RUNTIME_LIB.is_file():
                asan_bin = tmp_path / "ten_k_asan"
                built = subprocess.run(
                    [str(BINARY), "build", "--sanitize-native", "-o", str(asan_bin), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(built.returncode, 0, built.stderr)
                asan_run = subprocess.run([str(asan_bin)], capture_output=True, text=True, timeout=30)
                self.assertEqual((asan_run.returncode, asan_run.stdout, asan_run.stderr), (0, "10000\n", ""))

    def test_cooperative_async_tcp_loopback_ast_mir_native(self):
        self.assertTrue(BINARY.is_file(), f"missing {BINARY}")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "coop_tcp.sal"
            native_bin = tmp_path / "coop_tcp_bin"
            src.write_text(SALUS_COOP_TCP_PROGRAM, encoding="utf-8")
            built = subprocess.run([str(BINARY), "build", "-o", str(native_bin), str(src)],
                                   capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stderr)
            for label, cmd in (
                ("ast", [str(BINARY), "run", str(src)]),
                ("mir", [str(BINARY), "run", "--engine", "mir", str(src)]),
                ("native", [str(native_bin)]),
            ):
                with self.subTest(engine=label):
                    t0 = time.monotonic()
                    res = subprocess.run(cmd, capture_output=True, text=True, timeout=5)
                    elapsed = time.monotonic() - t0
                    self.assertEqual((res.returncode, res.stdout, res.stderr), (0, "217\n", ""), f"{label} failed")
                    self.assertLess(elapsed, 2.0, f"{label} took {elapsed:.3f}s (blocked instead of multiplexing)")

    def test_io_reactor_readiness_timeout_and_eof(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        with tempfile.TemporaryDirectory() as tmp:
            harness = Path(tmp) / "reactor_harness.cpp"
            harness.write_text(IO_REACTOR_HARNESS_CPP, encoding="utf-8")
            variants = [("plain", [])]
            if SAN_RUNTIME_LIB.is_file():
                variants.append((
                    "asan", ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"],
                ))
            for label, extra in variants:
                with self.subTest(variant=label):
                    bin_path = Path(tmp) / f"reactor_harness_{label}"
                    comp = subprocess.run(
                        [cxx, "-std=c++20", "-O2", *extra, f"-I{PROTO_DIR}", f"-I{PROTO_DIR / 'runtime'}",
                         str(harness), str(PROTO_DIR / "runtime/io_reactor.cpp"), "-o", str(bin_path)],
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(comp.returncode, 0, f"{label} compile failed:\n{comp.stderr}")
                    run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=15)
                    self.assertEqual(run.returncode, 0, f"{label} failed (rc={run.returncode}):\n{run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
        RUNTIME_LIB = BINARY.parent / "libsalus_rt.a"
        SAN_RUNTIME_LIB = BINARY.parent / "libsalus_rt_sanitized.a"
    unittest.main()
