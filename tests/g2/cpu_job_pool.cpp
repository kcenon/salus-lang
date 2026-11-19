#include "cpu_job_pool.hpp"
#include "task_runtime.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <set>
#include <sstream>

using namespace std::chrono_literals;
using salus::coop::CpuJobPool;
using salus::coop::StackTasks;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

// All four high-priority callbacks must enter before any can return. Repeat the gate with
// the four lower-priority jobs to prove the same set of physical threads serves both waves.
static void check_dispatch() {
    std::mutex mutex;
    std::condition_variable wake;
    std::array<std::set<std::thread::id>, 2> threads;
    std::array<int, 2> arrived{};
    auto callback = [&](int index) {
        const int wave = index >= 4 ? 0 : 1;
        std::unique_lock lock(mutex);
        if (wave == 1) require(arrived[0] == 4, "a waiting Low ran before a High");
        threads[wave].insert(std::this_thread::get_id());
        ++arrived[wave];
        wake.notify_all();
        require(wake.wait_for(lock, 10s, [&] { return arrived[wave] == 4; }), "four callbacks did not overlap");
        return index;
    };
    std::ostringstream stats;
    salus::RunOptions options;
    options.job_workers = 4;
    options.job_stats = &stats;
    const salus::Position pos{1, 1};
    int value = StackTasks::run(options, {}, pos, [&] {
        const auto scope = StackTasks::open(pos);
        for (int i = 0; i < 8; ++i) {
            auto level = i < 4 ? salus::JobPriority::Low : salus::JobPriority::High;
            StackTasks::spawn_job(scope, [&, i] { return callback(i); }, pos, level, 0, true);
        }
        for (int i = 0; i < 8; ++i)
            require(StackTasks::next_job(scope, pos) == i, "results did not follow submission order");
        StackTasks::join(scope, pos);
        require(StackTasks::close(scope, pos), "scope failed to close");
        return 42;
    });
    require(value == 42 && threads[0].size() == 4 && threads[0] == threads[1], "workers were not reused");
    require(stats.str().find("workers=4 dispatched=8 peak-active=4") != std::string::npos, "missing overlap evidence");
}

static void check_cancel() {
    CpuJobPool pool(1);
    std::promise<void> started, finish;
    auto release = finish.get_future();
    auto active = pool.submit([&] { started.set_value(); release.wait(); return 9; });
    started.get_future().wait();
    auto captured = std::make_shared<int>(7);
    std::weak_ptr<int> life = captured;
    auto unclaimed = pool.submit([item = std::move(captured)] { return *item; });
    bool full = false;
    try { pool.submit([] { return 0; }); } catch (const std::length_error&) { full = true; }
    pool.cancel_pending();
    finish.set_value(); // Release the claimed job even if one of the following checks fails.
    require(full && life.expired(), "handoff limit or cancellation lifetime");
    try { (void)unclaimed.get(); throw std::runtime_error("a cancelled handoff ran"); }
    catch (const std::future_error& error) {
        require(error.code() == std::future_errc::broken_promise, "unexpected cancelled future");
    }
    bool closed = false;
    try { pool.submit([] { return 0; }); } catch (const std::logic_error&) { closed = true; }
    require(closed && active.get() == 9, "closed admission or in-flight result");
}

int main() {
    try { check_dispatch(); check_cancel(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
