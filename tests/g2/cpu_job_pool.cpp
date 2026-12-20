#include "cpu_job_pool.hpp"
#include "task_runtime.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

using namespace std::chrono_literals;
using salus::coop::CpuJobPool;
using salus::coop::StackTasks;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static std::optional<int> settled(std::future<int>& result) {
    require(result.wait_for(5s) == std::future_status::ready, "an admitted job never settled");
    try { return result.get(); }
    catch (const std::future_error& error) {
        require(error.code() == std::future_errc::broken_promise, "unexpected future error");
        return std::nullopt;
    }
}

// 높은 우선순위 콜백 네 개가 모두 진입해야 어느 하나라도 반환할 수 있다. 낮은 우선순위 작업 네 개로
// 같은 관문을 반복해 동일한 물리 스레드 집합이 두 차례 모두를 처리함을 증명한다.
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

static void check_scope_aborts_busy_workers(const salus::WorkerPriorities& profiles) {
    using enum salus::JobPriority;
    std::mutex mutex;
    std::condition_variable ready;
    unsigned arrived = 0;
    std::atomic_bool missed_cancel{false};
    std::array<std::weak_ptr<int>, 4> captures;
    const salus::Position pos{37, 9};
    std::ostringstream stats;
    salus::RunOptions options;
    options.job_workers = captures.size();
    options.worker_priorities = profiles;
    options.job_stats = &stats;
    try {
        StackTasks::run(options, {}, pos, [&] {
            const auto scope = StackTasks::open(pos);
            for (unsigned i = 0; i < captures.size(); ++i) {
                auto value = std::make_shared<int>(i);
                captures[i] = value;
                StackTasks::spawn_job(scope, [&, value = std::move(value)]() -> int {
                    {
                        std::unique_lock lock(mutex);
                        ++arrived;
                        ready.notify_all();
                        require(ready.wait_for(lock, 5s, [&] { return arrived == captures.size(); }),
                                "scope did not occupy all workers before the panic");
                    }
                    if (*value == 0) throw salus::Diagnostic{pos, "E_RUNTIME", "busy batch failed"};
                    const auto deadline = std::chrono::steady_clock::now() + 5s;
                    while (std::chrono::steady_clock::now() < deadline) {
                        salus::coop::poll_pool_job(); // 컴파일된 순수 커널과 같은 안전 지점이다.
                        std::this_thread::yield();
                    }
                    missed_cancel = true;
                    return *value;
                }, pos, i == 0 ? High : Normal, sizeof(int), true);
            }
            StackTasks::join(scope, pos);
            return 0;
        });
        throw std::runtime_error("scope lost its first panic");
    } catch (const salus::Diagnostic& error) {
        require(error.pos == pos && error.code == "E_RUNTIME" && error.message == "busy batch failed",
                "wrong panic or source after cancelling occupied workers");
    }
    require(!missed_cancel && stats.str().find("workers=4 dispatched=4 peak-active=4") != std::string::npos,
            "scope did not cancel four occupied workers");
    for (const auto& capture : captures) require(capture.expired(), "scope retained an aborted job's input");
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
    finish.set_value(); // 이어지는 검사 중 하나가 실패해도 점유한 작업을 해제한다.
    require(full && life.expired(), "handoff limit or cancellation lifetime");
    try { (void)unclaimed.get(); throw std::runtime_error("a cancelled handoff ran"); }
    catch (const std::future_error& error) {
        require(error.code() == std::future_errc::broken_promise, "unexpected cancelled future");
    }
    bool closed = false;
    try { pool.submit([] { return 0; }); } catch (const std::logic_error&) { closed = true; }
    require(closed && active.get() == 9, "closed admission or in-flight result");
}

// 선호 큐가 비었을 때 차순위 작업을 가져오고, 다음 작업이 도착하면 올바른 워커가 깨어나는지 확인한다.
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
    // 이제 두 스레드 모두 대기할 수 있다. Normal을 받는 것은 하나뿐이므로 임의의 대기자를 깨우면
    // 다른 워커가 자기 목록을 확인할 때 새 작업이 방치될 수 있다.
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

// 워커가 일시 양보한 잡을 다시 큐에 넣기 전 취소되는 순서를 고정해 대기 중인 결과가 끝없이 남는 회귀를 잡는다.
static void check_cancel_before_requeue() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    auto input = std::make_shared<int>(42);
    std::weak_ptr<int> life = input;
    unsigned attempts = 0;
    CpuJobPool pool(1, {{Low, High}});
    auto work = pool.submit_prioritized(2, {
        {1, Low, [&, gate, input = std::move(input)](Claim claim) {
            if (++attempts == 1) entered.set_value();
            require(gate.wait_for(5s) == std::future_status::ready, "cancel-before-requeue gate timed out");
            pool.yield_for_awaited(claim.worker);
            return *input;
        }},
        {2, High, [](Claim) { return 7; }}});
    const bool claimed = entered.get_future().wait_for(5s) == std::future_status::ready;
    pool.cancel_queued(1); // 안전 지점에 이르기 전이라 워커가 아직 노드를 소유한다.
    release.set_value();
    require(claimed && !settled(work[0]) && life.expired(), "cancelled calculation was requeued or retained its input");
    require(settled(work[1]) == 7 && attempts == 1,
            "cancellation lost the awaited job or repeated the cancelled callback");
}

static void check_cancel_after_requeue() {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    std::array<unsigned, 3> runs{};
    CpuJobPool pool(1, {{Low, High}});
    auto work = pool.submit_prioritized(2, {
        {1, Low, [&](Claim claim) { ++runs[0]; pool.yield_for_awaited(claim.worker); return 1; }},
        {2, High, [&, gate](Claim) {
            ++runs[1];
            entered.set_value();
            require(gate.wait_for(5s) == std::future_status::ready, "deferred cancellation gate timed out");
            return 2;
        }},
        {3, High, [&](Claim) { ++runs[2]; return 3; }}});
    const bool held = entered.get_future().wait_for(5s) == std::future_status::ready;
    pool.cancel_queued(1); // 이미 안전 지점까지 실행했고 자기 레인으로 돌아왔다.
    pool.cancel_queued(2); // 더 이상 양보하지 않고 완료까지 실행한다.
    pool.cancel_queued(3); // 점유된 적이 없다.
    release.set_value();
    require(held && !settled(work[0]) && settled(work[1]) == 2 && !settled(work[2]), "wrong cancellation outcomes");
    require(runs == std::array<unsigned, 3>{1, 1, 0} && pool.claims() == 2, "discarded work ran again");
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
    // 잘못된 배치는 사용 가능한 큐 슬롯 두 개 중 어느 것도 소비하지 않았어야 한다.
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

// 풀 뮤텍스도 획득하는 해제 카운터이다. 그 뮤텍스를 잡은 채 소멸하면
// 교착 상태가 된다. G2 드라이버가 전체 테스트 프로세스의 시간을 제한한다.
struct TrackedInput {
    TrackedInput(std::atomic_uint& count, CpuJobPool& owner) : released(count), pool(owner) {}
    ~TrackedInput() {
        ++released;
        pool.cancel_queued(std::numeric_limits<std::uint64_t>::max());
    }
    std::atomic_uint& released;
    CpuJobPool& pool;
};

// 종료와 제출이 겹치는 경계에서 캡처된 입력과 결과 대기자가 모두 정리되어야 한다. 일반 배정과 등급별 배정 양쪽을 같은 조건에서 확인한다.
static void check_admission_during_shutdown(bool routed) {
    using enum salus::JobPriority;
    using Claim = CpuJobPool::Claim;
    constexpr unsigned held = 3, sentinel = held, first_racer = sentinel + 1, late = first_racer + 3;
    std::array<std::atomic_uint, late + 2> runs{}, releases{};
    std::array<std::promise<void>, held> entered;
    std::promise<void> release, start;
    auto hold = release.get_future().share();
    auto go = start.get_future().share();
    salus::WorkerPriorities profiles;
    if (routed) profiles = {{High}, {High}, {High}, {Normal}};
    CpuJobPool pool(routed ? 4 : held, profiles);
    auto callback = [&](unsigned id, salus::JobPriority grade) {
        return [&, id, grade, input = std::make_shared<TrackedInput>(releases[id], pool)](Claim claim) {
            ++runs[id];
            if (id < held) {
                entered[id].set_value();
                require(hold.wait_for(5s) == std::future_status::ready, "occupied worker was not released");
                if (id == 0) throw std::domain_error("in-flight calculation failed");
            } else if (routed && grade == Normal) {
                require(claim.worker == 3, "Normal job ran on a High-only worker");
            }
            return static_cast<int>(id);
        };
    };
    auto submit = [&](unsigned id, salus::JobPriority grade) -> std::future<int> {
        auto body = callback(id, grade);
        if (!routed) return pool.submit([fn = std::move(body)] { return fn({}); });
        auto results = pool.submit_prioritized(id, {{id, grade, std::move(body)}});
        return std::move(results.front());
    };
    auto try_submit = [&](unsigned id, bool pair) -> std::vector<std::future<int>> {
        try {
            std::vector<std::future<int>> results;
            if (pair) {
                // Normal 멤버만 사용 가능한 워커가 있다. 배치는 원자적으로 수락된다.
                results = pool.submit_prioritized(id, {{id, Normal, callback(id, Normal)},
                                                       {id + 1, High, callback(id + 1, High)}});
            } else {
                results.push_back(submit(id, Normal));
            }
            require(results.size() == (pair ? 2u : 1u), "partially admitted batch");
            for (const auto& result : results) require(result.valid(), "successful admission returned no future");
            return results;
        } catch (const std::logic_error& error) {
            if (std::string_view(error.what()).find("after cancel_pending") == std::string_view::npos) throw;
            require(releases[id] == 1 && (!pair || releases[id + 1] == 1), "refused admission retained its input");
            return {};
        }
    };
    std::array<std::future<int>, held> active;
    for (unsigned i = 0; i < held; ++i) active[i] = submit(i, High);
    for (auto& signal : entered)
        require(signal.get_future().wait_for(5s) == std::future_status::ready, "worker never reached the gate");
    auto queued = submit(sentinel, High); // 자격 있는 워커가 모두 아직 사용 중이다.

    std::array<std::vector<std::future<int>>, 2> attempts;
    std::array<std::promise<void>, 3> poised;
    auto race = [&](unsigned actor) {
        poised[actor].set_value();
        require(go.wait_for(5s) == std::future_status::ready, "shutdown race never began");
        if (actor == attempts.size()) pool.cancel_pending();
        else attempts[actor] = try_submit(first_racer + actor, routed && actor == 1);
    };
    std::array<std::future<void>, 3> actors;
    for (unsigned i = 0; i < actors.size(); ++i) actors[i] = std::async(std::launch::async, race, i);
    for (auto& signal : poised)
        require(signal.get_future().wait_for(5s) == std::future_status::ready, "contestant never reached the gate");
    start.set_value();
    for (auto& actor : actors) {
        require(actor.wait_for(5s) == std::future_status::ready, "shutdown blocked on an occupied worker");
        actor.get();
    }
    require(!settled(queued) && runs[sentinel] == 0 && releases[sentinel] == 1, "queued sentinel survived shutdown");
    require(try_submit(late, routed).empty() && runs[late] == 0 && runs[late + 1] == 0, "post-close admission succeeded");
    for (unsigned i = 0; i < attempts.size(); ++i) {
        const unsigned count = routed && i == 1 ? 2 : 1;
        for (unsigned j = 0; j < count; ++j) {
            const auto id = first_racer + i + j;
            const auto value = attempts[i].empty() ? std::nullopt : settled(attempts[i][j]);
            require(!value || (routed && j == 0 && *value == static_cast<int>(id)), "racing job returned an unexpected value");
            require(runs[id] == unsigned(value.has_value()) && releases[id] == 1, "racing callback or capture count");
        }
    }
    for (unsigned i = 0; i < held; ++i)
        require(active[i].wait_for(0s) == std::future_status::timeout && releases[i] == 0, "running job was discarded");
    release.set_value();
    try { (void)settled(active[0]); throw std::runtime_error("shutdown lost the in-flight exception"); }
    catch (const std::domain_error& error) {
        require(std::string_view(error.what()) == "in-flight calculation failed" && runs[0] == 1 && releases[0] == 1,
                "wrong exception or capture lifetime after close");
    }
    for (unsigned i = 1; i < held; ++i)
        require(settled(active[i]) == static_cast<int>(i) && runs[i] == 1 && releases[i] == 1, "running job lost on close");
}

void check_external_rollback_lifetime_and_cancel_pending() {
    using namespace std::chrono_literals;
    using enum salus::JobPriority;
    using salus::coop::CpuJobPool;

    struct MockExternalState {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<std::thread> workers;
        bool fail_second = false;
        bool wait_before_trampoline = false;
        bool release_trampoline = false;
        bool wait_in_cancel = false;
        int workers_spawned = 0;
        int workers_finished = 0;
        int submit_count = 0;
        int cancel_job_calls = 0;
        int cancel_pending_calls = 0;
    };
    static MockExternalState* g_state = nullptr;
    struct MockReset {
        ~MockReset() {
            CpuJobPool::set_external_backend(nullptr);
            g_state = nullptr;
        }
    };

    const CpuJobPool::ExternalPoolOps ops{
        +[]() -> const char* { return "mock::external"; },
        +[](std::int32_t) -> std::int32_t { return 1; },
        +[](std::int32_t, const std::int32_t*, const std::int32_t*) -> std::int32_t { return 1; },
        +[](std::int32_t, std::int32_t, void* ctx, std::int64_t* out_id) -> std::int32_t {
            MockExternalState& s = *g_state;
            int idx = 0;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                ++s.submit_count;
                idx = s.submit_count;
                if (s.fail_second && idx == 2) return -2; // SALUS_RT_ERR_FULL
                if (out_id) *out_id = idx;
                ++s.workers_spawned;
                s.workers.emplace_back([ctx, idx, &s] {
                    {
                        std::unique_lock<std::mutex> lk(s.mu);
                        if (s.wait_before_trampoline) {
                            s.cv.wait(lk, [&] { return s.release_trampoline; });
                        }
                    }
                    (void)CpuJobPool::external_trampoline(ctx, 0, static_cast<std::uint64_t>(idx));
                    std::lock_guard<std::mutex> lk(s.mu);
                    ++s.workers_finished;
                    s.cv.notify_all();
                });
                s.cv.notify_all();
            }
            return 0;
        },
        +[](std::int32_t, std::int64_t) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::lock_guard<std::mutex> lk(s.mu);
            ++s.cancel_job_calls;
            return 0;
        },
        +[](std::int32_t) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::unique_lock<std::mutex> lk(s.mu);
            ++s.cancel_pending_calls;
            if (s.wait_in_cancel) {
                s.release_trampoline = true;
                s.cv.notify_all();
                const int target = s.workers_spawned;
                require(s.cv.wait_for(lk, 5s, [&] { return s.workers_finished >= target; }),
                        "ext_ops::cancel_pending timed out waiting for trampoline (mutex deadlock)");
            }
            return 0;
        },
        +[](std::int32_t) -> std::int32_t { return 1; },
        +[](std::int32_t) -> std::int64_t { return 0; },
        +[](std::int32_t) -> std::int32_t { return 0; },
        +[](std::int32_t) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::vector<std::thread> to_join;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                s.release_trampoline = true;
                s.cv.notify_all();
                to_join.swap(s.workers);
            }
            for (std::thread& t : to_join) {
                if (t.joinable()) t.join();
            }
            return 0;
        },
    };

    // Subcase A: partial batch rollback keeps retired ExternalSubmit alive until delayed worker runs trampoline.
    {
        MockExternalState state;
        state.fail_second = true;
        state.wait_before_trampoline = true;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::atomic<int> body_runs{0};
        std::vector<CpuJobPool::Job> jobs;
        jobs.push_back({1, High, [&](CpuJobPool::Claim) { ++body_runs; return 11; }});
        jobs.push_back({2, Normal, [&](CpuJobPool::Claim) { ++body_runs; return 22; }});
        bool threw = false;
        try {
            (void)pool.submit_prioritized(0, std::move(jobs));
        } catch (const std::length_error&) {
            threw = true;
        }
        require(threw, "partial external batch failure must throw std::length_error");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cancel_job_calls == 1, "rolled-back job must invoke cancel_job outside mutex");
            state.release_trampoline = true;
            state.cv.notify_all();
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                    "delayed worker never drained after rollback");
        }
        require(body_runs.load() == 0, "rolled-back job body executed");
    }

    // Subcase B1: cancel_pending calls ext_ops::cancel_pending outside pool->mutex_ (queued worker waits for cancel).
    {
        MockExternalState state;
        state.wait_before_trampoline = true;
        state.wait_in_cancel = true;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::atomic<int> body_runs{0};
        std::vector<CpuJobPool::Job> jobs;
        jobs.push_back({10, High, [&](CpuJobPool::Claim) { ++body_runs; return 42; }});
        auto futs = pool.submit_prioritized(0, std::move(jobs));
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_spawned == 1; }),
                    "mock worker was not spawned");
        }
        pool.cancel_pending();
        require(state.cancel_pending_calls == 1, "cancel_pending must invoke external hook");
        require(body_runs.load() == 0, "cancelled external job executed body");
        (void)settled(futs[0]);
    }

    // Subcase B2: cancel_pending leaves running job intact and unlocks mutex_ so trampoline can finish.
    {
        struct B2State {
            std::mutex mu;
            std::condition_variable cv;
            bool entered = false;
            bool released = false;
            int workers_finished = 0;
        };
        static B2State* b2 = nullptr;
        B2State state;
        b2 = &state;
        struct B2Reset {
            ~B2Reset() { b2 = nullptr; }
        } b2_reset;

        MockExternalState mock;
        mock.wait_in_cancel = false;
        g_state = &mock;

        CpuJobPool::ExternalPoolOps b2_ops = ops;
        b2_ops.submit_with_claim = +[](std::int32_t, std::int32_t, void* ctx, std::int64_t* out_id) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::lock_guard<std::mutex> lk(s.mu);
            ++s.submit_count;
            if (out_id) *out_id = s.submit_count;
            ++s.workers_spawned;
            s.workers.emplace_back([ctx, id = s.submit_count] {
                (void)CpuJobPool::external_trampoline(ctx, 0, static_cast<std::uint64_t>(id));
                B2State& b = *b2;
                std::lock_guard<std::mutex> lk(b.mu);
                ++b.workers_finished;
                b.cv.notify_all();
            });
            return 0;
        };
        b2_ops.cancel_pending = +[](std::int32_t) -> std::int32_t {
            MockExternalState& s = *g_state;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                ++s.cancel_pending_calls;
            }
            B2State& b = *b2;
            std::unique_lock<std::mutex> lk(b.mu);
            b.released = true;
            b.cv.notify_all();
            require(b.cv.wait_for(lk, 5s, [&] { return b.workers_finished == 1; }),
                    "running external job blocked in cancel_pending (mutex deadlock)");
            return 0;
        };

        CpuJobPool::set_external_backend(&b2_ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::vector<CpuJobPool::Job> jobs;
        jobs.push_back({20, High, [&](CpuJobPool::Claim) {
            B2State& b = *b2;
            std::unique_lock<std::mutex> lk(b.mu);
            b.entered = true;
            b.cv.notify_all();
            require(b.cv.wait_for(lk, 5s, [&] { return b.released; }), "running job gate timed out");
            return 99;
        }});
        auto futs = pool.submit_prioritized(0, std::move(jobs));
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.entered; }), "running job never started");
        }
        pool.cancel_pending();
        require(mock.cancel_pending_calls == 1, "running cancel_pending must invoke hook");
        require(settled(futs[0]) == 99, "running external job lost result across cancel_pending");
    }
}

int main() {
    try {
        check_dispatch();
        check_scope_aborts_busy_workers({});
        using enum salus::JobPriority;
        check_scope_aborts_busy_workers({{High}, {Normal}, {Normal}, {Normal}});
        check_cancel();
        check_worker_fallback_and_wakeup();
        check_worker_yield_preserves_claim_order();
        check_cancel_before_requeue();
        check_cancel_after_requeue();
        check_primary_arrives_during_fallback();
        check_worker_order_admission();
        for (unsigned round = 0; round < 4; ++round) {
            check_admission_during_shutdown(false);
            check_admission_during_shutdown(true);
        }
        check_external_rollback_lifetime_and_cancel_pending();
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
