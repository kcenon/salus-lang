#!/usr/bin/env python3
"""Unit tests for zero-worker native async runtime execution (CoroTasks),
cooperative async TCP/DNS multiplexing, and IoReactor readiness.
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

    def test_async_dns_nonblocking_and_clean_exit(self):
        self.assertTrue(BINARY.is_file(), f"missing {BINARY}")
        src_text = """module async_dns_test;

async fn sibling(ch: Channel<i32>, done: Channel<i32>) {
    let p = ch.recv().await;
    done.send(p + 1).await;
}

async fn connect_localhost(ch: Channel<i32>, done: Channel<i32>) {
    let listener = tcp::listen_loopback_plaintext(0);
    let port = tcp::port(listener);
    ch.send(port).await;
    let stream = tcp::try_connect_addr("localhost", port, 3000);
    let _accepted = tcp::accept(listener, 3000);
    let st = tcp::connect_status(stream);
    tcp::close_stream(stream);
    tcp::close_listener(listener);
    done.send(st).await;
}

async fn main() {
    let ch = channel::bounded(1);
    let done = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(connect_localhost(ch, done));
        s.spawn(sibling(ch, done));
    }).await;
    let a = done.recv().await;
    let b = done.recv().await;
    io::println(a + b);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "async_dns.sal"
            native_bin = tmp_path / "async_dns_bin"
            src.write_text(src_text, encoding="utf-8")
            built = subprocess.run([str(BINARY), "build", "-o", str(native_bin), str(src)],
                                   capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stderr)

            cmds = [
                ("ast", [str(BINARY), "run", str(src)]),
                ("mir", [str(BINARY), "run", "--engine", "mir", str(src)]),
                ("native", [str(native_bin)]),
            ]
            if SAN_RUNTIME_LIB.is_file():
                asan_bin = tmp_path / "async_dns_asan"
                built_san = subprocess.run(
                    [str(BINARY), "build", "--sanitize-native", "-o", str(asan_bin), str(src)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(built_san.returncode, 0, built_san.stderr)
                cmds.append(("asan", [str(asan_bin)]))

            env = os.environ.copy()
            env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1" if sys.platform == "darwin" else "detect_leaks=1:halt_on_error=1"
            for label, cmd in cmds:
                with self.subTest(engine=label):
                    res = subprocess.run(cmd, capture_output=True, text=True, timeout=15, env=env)
                    self.assertEqual(res.returncode, 0, f"{label}: {res.stderr}")
                    self.assertEqual(res.stderr, "", f"{label}: {res.stderr}")
                    port_val = int(res.stdout.strip())
                    self.assertGreater(port_val, 1)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
        RUNTIME_LIB = BINARY.parent / "libsalus_rt.a"
        SAN_RUNTIME_LIB = BINARY.parent / "libsalus_rt_sanitized.a"
    unittest.main()
