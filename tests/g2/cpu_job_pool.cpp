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

static void check_worker_fallback_and_wakeup() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::promise<void> started, release;
    auto gate = release.get_future().share();
    CpuJobPool pool(2, {{High}, {Low, Normal}});
    auto busy = pool.submit_prioritized(1, {{1, High, [&, gate](Claim c) {
        started.set_value();
        require(gate.wait_for(10s) == std::future_status::ready, "High gate timed out");
        require(c.worker == 0, "High ran on a worker that excludes it");
        return 1;
    }}});
    require(started.get_future().wait_for(3s) == std::future_status::ready, "High worker never started");
    auto second = [&](std::uint64_t id, salus::JobPriority grade) {
        return pool.submit_prioritized(id, {{id, grade, [](Claim c) { return static_cast<int>(c.worker); }}});
    };
    auto low = second(2, Low);
    const bool first = low.front().wait_for(3s) == std::future_status::ready && low.front().get() == 1;
    auto normal = second(3, Normal);
    const bool fallback = normal.front().wait_for(3s) == std::future_status::ready && normal.front().get() == 1;
    release.set_value();
    require(first && fallback && busy.front().get() == 1, "idle worker did not take an eligible primary/fallback job");
    require(pool.claims() == 3 && pool.peak_active() == 2, "invalid physical claim count");
    // Both threads can now park. Only one accepts Normal, so waking an arbitrary
    // waiter can strand the new job when the other worker checks its own list.
    for (std::uint64_t id = 4; id < 10; ++id) {
        std::this_thread::sleep_for(10ms);
        auto only = second(id, Normal);
        require(only.front().wait_for(2s) == std::future_status::ready && only.front().get() == 1,
                "new fallback job stayed queued with its worker idle");
    }
}

static void check_worker_yield_preserves_claim_order() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::vector<int> events;
    CpuJobPool pool(1, {{Low, High}});
    auto slow = [&](int id, Claim c) {
        require(c.worker == 0 && c.order == static_cast<unsigned>(id), "preferred job lost its first claim");
        events.push_back(id);
        pool.yield_for_awaited(c.worker);
        return id * 10;
    };
    auto work = pool.submit_prioritized(3, {
        {1, Low, [&](Claim c) { return slow(1, c); }},
        {2, Low, [&](Claim c) { return slow(2, c); }},
        {3, High, [&](Claim c) {
            require(c.worker == 0 && c.order == 3, "fallback skipped a preferred job");
            events.push_back(3);
            return 30;
        }}});
    require(work[0].get() == 10 && work[1].get() == 20 && work[2].get() == 30, "lost callback result");
    require(events == std::vector<int>{1, 2, 3, 1, 2}, "deferred calculations did not resume in order");
    require(pool.claims() == 3 && pool.peak_active() == 1, "a resumed calculation counted as a new claim");
}

static void check_primary_arrives_during_fallback() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::vector<int> events;
    std::promise<void> started, release;
    auto gate = release.get_future().share();
    CpuJobPool pool(1, {{High, Normal, Low}});
    auto current = pool.submit_prioritized(1, {{1, Normal, [&, gate](Claim) {
        started.set_value();
        require(gate.wait_for(5s) == std::future_status::ready, "fallback gate timed out");
        events.push_back(1);
        return 1;
    }}});
    require(started.get_future().wait_for(3s) == std::future_status::ready, "fallback never started");
    auto waiting = pool.submit_prioritized(2, {
        {2, Low, [&](Claim) { events.push_back(2); return 2; }},
        {3, High, [&](Claim) { events.push_back(3); return 3; }}});
    release.set_value();
    require(current.front().get() == 1 && waiting[0].get() == 2 && waiting[1].get() == 3, "missing result");
    require(events == std::vector<int>{1, 3, 2}, "worker failed to recheck primary after a fallback");
}

static void check_worker_order_admission() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::promise<void> started, release;
    auto gate = release.get_future().share();
    CpuJobPool pool(1, {{Normal}});
    auto busy = pool.submit_prioritized(0, {{0, Normal, [&, gate](Claim) {
        started.set_value();
        require(gate.wait_for(5s) == std::future_status::ready, "admission gate timed out");
        return 0;
    }}});
    require(started.get_future().wait_for(3s) == std::future_status::ready, "admission gate never started");
    auto item = std::make_shared<int>(42);
    std::weak_ptr<int> life = item;
    std::vector<CpuJobPool::Job> pending;
    pending.push_back({1, Normal, [item = std::move(item)](Claim) { return *item; }});
    for (std::uint64_t id = 2; id <= 256; ++id)
        pending.push_back({id, Normal, [](Claim) { return 2; }});
    auto queued = pool.submit_prioritized(1, std::move(pending));
    bool full = false, invalid = false;
    try { pool.submit_prioritized(3, {{257, Normal, [](Claim) { return 3; }}}); }
    catch (const std::length_error&) { full = true; }
    pool.cancel_queued(1);
    const bool released = life.expired();
    pool.cancel_queued(256);
    try { pool.submit_prioritized(3, {{257, Normal, [](Claim) { return 3; }}, {258, High, [](Claim) { return 4; }}}); }
    catch (const std::invalid_argument&) { invalid = true; }
    // The invalid batch must have consumed neither of the two available queue slots.
    auto replacement = pool.submit_prioritized(3, {{259, Normal, [](Claim) { return 5; }},
                                                   {260, Normal, [](Claim) { return 6; }}});
    for (auto& result : replacement) queued.push_back(std::move(result));
    pool.cancel_pending();
    release.set_value();
    require(full && invalid && released && busy.front().get() == 0, "partial admission, cap, or capture lifetime");
    for (auto& result : queued) {
        try { (void)result.get(); throw std::runtime_error("cancelled worker handoff executed"); }
        catch (const std::future_error& e) { require(e.code() == std::future_errc::broken_promise, "cancelled future"); }
    }
    require(pool.claims() == 1, "a discarded callback was counted as running");
}

int main() {
    try {
        check_dispatch();
        check_cancel();
        check_worker_fallback_and_wakeup();
        check_worker_yield_preserves_claim_order();
        check_primary_arrives_during_fallback();
        check_worker_order_admission();
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
