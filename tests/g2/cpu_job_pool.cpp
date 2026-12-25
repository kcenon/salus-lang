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
#include <unordered_map>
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
        std::vector<std::int64_t> completed_ids;
        std::vector<std::int64_t> waited_ids;
        std::set<std::int64_t> cancelled_ids;
        std::unordered_map<int, std::uint32_t> worker_override;
        std::unordered_map<std::int64_t, std::thread::id> in_trampoline_ids;
        bool fail_second = false;
        int fail_on_submit = 0;
        int hold_submit_id = 0;
        bool release_held = false;
        bool wait_before_trampoline = false;
        bool release_trampoline = false;
        bool wait_in_cancel = false;
        bool allow_cancel_job = false;
        bool skip_worker_spawn = false;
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
                if ((s.fail_second && idx == 2) ||
                    (s.fail_on_submit > 0 && idx == s.fail_on_submit)) return -2; // SALUS_RT_ERR_FULL
                if (out_id) *out_id = idx;
                if (!s.skip_worker_spawn) {
                    const auto w_it = s.worker_override.find(idx);
                    const std::uint32_t w_id = (w_it != s.worker_override.end()) ? w_it->second : 0u;
                    ++s.workers_spawned;
                    s.workers.emplace_back([ctx, idx, w_id, &s] {
                        {
                            std::unique_lock<std::mutex> lk(s.mu);
                            if (s.wait_before_trampoline) {
                                s.cv.wait(lk, [&] {
                                    return s.release_trampoline || s.cancelled_ids.count(idx) > 0;
                                });
                            }
                            if (s.hold_submit_id == idx) {
                                s.cv.wait(lk, [&] {
                                    return s.release_held || s.cancelled_ids.count(idx) > 0;
                                });
                            }
                            if (s.cancelled_ids.count(idx) > 0) {
                                ++s.workers_finished;
                                s.cv.notify_all();
                                return;
                            }
                            s.in_trampoline_ids[idx] = std::this_thread::get_id();
                        }
                        (void)CpuJobPool::external_trampoline(ctx, w_id, static_cast<std::uint64_t>(idx));
                        std::lock_guard<std::mutex> lk(s.mu);
                        s.in_trampoline_ids.erase(idx);
                        s.completed_ids.push_back(idx);
                        ++s.workers_finished;
                        s.cv.notify_all();
                    });
                }
                s.cv.notify_all();
            }
            return 0;
        },
        +[](std::int32_t, std::int64_t jid) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::lock_guard<std::mutex> lk(s.mu);
            ++s.cancel_job_calls;
            if (!s.allow_cancel_job) return -5;
            if (s.in_trampoline_ids.count(jid) > 0 ||
                std::find(s.completed_ids.begin(), s.completed_ids.end(), jid) != s.completed_ids.end()) {
                return -4; // SALUS_RT_ERR_NOT_FOUND: already claimed or completed
            }
            s.cancelled_ids.insert(jid);
            s.cv.notify_all();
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
                s.release_held = true;
                s.cv.notify_all();
                to_join.swap(s.workers);
            }
            for (std::thread& t : to_join) {
                if (t.joinable()) t.join();
            }
            return 0;
        },
        +[](std::int32_t, std::int64_t jid, std::int32_t* out_res) -> std::int32_t {
            MockExternalState& s = *g_state;
            std::unique_lock<std::mutex> lk(s.mu);
            const auto it = s.in_trampoline_ids.find(jid);
            if (it != s.in_trampoline_ids.end()) {
                require(it->second != std::this_thread::get_id(),
                        "reentrant capture destructor self-waited on active trampoline job");
                require(s.cv.wait_for(lk, 5s, [&] {
                    return s.in_trampoline_ids.count(jid) == 0 &&
                           std::find(s.completed_ids.begin(), s.completed_ids.end(), jid) != s.completed_ids.end();
                }), "mock wait timed out waiting for external job completion");
            }
            s.waited_ids.push_back(jid);
            if (std::find(s.completed_ids.begin(), s.completed_ids.end(), jid) == s.completed_ids.end()) {
                return -5;
            }
            if (out_res) *out_res = 0;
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
        require(pool.external_retired_count() == 1,
                "rollback before trampoline must retain one retired entry");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cancel_job_calls == 1, "rolled-back job must invoke cancel_job outside mutex");
            state.release_trampoline = true;
            state.cv.notify_all();
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                    "delayed worker never drained after rollback");
        }
        require(pool.external_retired_count() == 0,
                "delayed rollback trampoline completion must retire entry cleanly");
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
                {
                    MockExternalState& st = *g_state;
                    std::lock_guard<std::mutex> lk(st.mu);
                    st.completed_ids.push_back(id);
                    st.cv.notify_all();
                }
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

    // Subcase C1: normal completion reaping across separate pool & state (no worker-bookkeeping race).
    {
        MockExternalState state;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::vector<CpuJobPool::Job> batch1;
        batch1.push_back({30, High, [](CpuJobPool::Claim) { return 30; }});
        auto f1 = pool.submit_prioritized(0, std::move(batch1));
        require(settled(f1[0]) == 30, "first external job did not complete");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                    "normal worker did not finish before reap");
        }
        std::vector<CpuJobPool::Job> batch2;
        batch2.push_back({31, Normal, [](CpuJobPool::Claim) { return 31; }});
        auto f2 = pool.submit_prioritized(0, std::move(batch2));
        require(settled(f2[0]) == 31, "second external job did not complete");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                    "second C1 worker did not finish cleanly");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 1) != state.waited_ids.end(),
                    "subsequent submit must reap completed external job id via ops->wait");
        }
    }

    // Subcase C2: retired rollback trampoline reaping using an isolated MockExternalState.
    {
        MockExternalState state;
        state.fail_second = true;
        state.wait_before_trampoline = true;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::vector<CpuJobPool::Job> fail_batch;
        fail_batch.push_back({32, High, [](CpuJobPool::Claim) { return 32; }});
        fail_batch.push_back({33, Normal, [](CpuJobPool::Claim) { return 33; }});
        bool threw = false;
        try {
            (void)pool.submit_prioritized(0, std::move(fail_batch));
        } catch (const std::length_error&) {
            threw = true;
        }
        require(threw, "rollback reap setup must fail second job");
        require(pool.external_retired_count() == 1, "C2 rollback must retire job 1 before trampoline");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            state.release_trampoline = true;
            state.cv.notify_all();
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                    "retired rollback trampoline did not finish");
            state.fail_second = false;
        }
        require(pool.external_retired_count() == 0, "C2 delayed trampoline must clear ext_retired_");
        std::vector<CpuJobPool::Job> batch3;
        batch3.push_back({34, High, [](CpuJobPool::Claim) { return 34; }});
        auto f3 = pool.submit_prioritized(0, std::move(batch3));
        require(settled(f3[0]) == 34, "post-rollback submission failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                    "C2 post-rollback worker did not finish cleanly");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 1) != state.waited_ids.end(),
                    "retired rollback job must be reaped via ops->wait");
        }
    }

    // Subcase C3: cancel_job == SALUS_RT_OK removes retired ExternalSubmit entry immediately before pool destruction.
    {
        struct TrackedCapture {
            std::atomic<int>* destroyed;
            TrackedCapture(std::atomic<int>* d) : destroyed(d) {}
            TrackedCapture(const TrackedCapture&) = delete;
            TrackedCapture(TrackedCapture&& o) noexcept : destroyed(std::exchange(o.destroyed, nullptr)) {}
            ~TrackedCapture() {
                if (destroyed) destroyed->fetch_add(1, std::memory_order_relaxed);
            }
        };
        MockExternalState state;
        state.fail_second = true;
        state.allow_cancel_job = true;
        state.skip_worker_spawn = true;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::atomic<int> destroyed{0};
        auto cap = std::make_shared<TrackedCapture>(&destroyed);
        std::vector<CpuJobPool::Job> jobs;
        jobs.push_back({40, High, [cap](CpuJobPool::Claim) { return cap ? 40 : 0; }});
        cap.reset();
        jobs.push_back({41, Normal, [](CpuJobPool::Claim) { return 41; }});
        bool threw = false;
        try {
            (void)pool.submit_prioritized(0, std::move(jobs));
        } catch (const std::length_error&) {
            threw = true;
        }
        require(threw, "C3 partial failure must throw");
        require(state.cancel_job_calls == 1, "C3 cancel_job must be invoked");
        require(pool.external_retired_count() == 0,
                "C3 successful cancel_job must erase ExternalSubmit from ext_retired_ immediately");
        require(destroyed.load(std::memory_order_relaxed) == 1,
                "successfully cancelled rollback entry must not stay pinned in ext_retired_");
    }

    // Subcase C4: reentrant capture destructor inside cancelled delayed trampoline never self-waits on active job id.
    {
        struct ReentrantCapture {
            CpuJobPool* pool;
            std::atomic<int>* dtor_runs;
            std::atomic<bool>* reentered_ok;
            ReentrantCapture(CpuJobPool* p, std::atomic<int>* d, std::atomic<bool>* r)
                : pool(p), dtor_runs(d), reentered_ok(r) {}
            ReentrantCapture(const ReentrantCapture&) = delete;
            ReentrantCapture(ReentrantCapture&& o) noexcept
                : pool(std::exchange(o.pool, nullptr)),
                  dtor_runs(std::exchange(o.dtor_runs, nullptr)),
                  reentered_ok(std::exchange(o.reentered_ok, nullptr)) {}
            ~ReentrantCapture() {
                if (!dtor_runs) return;
                dtor_runs->fetch_add(1, std::memory_order_relaxed);
                if (pool) {
                    std::vector<CpuJobPool::Job> nested;
                    nested.push_back({99, High, [](CpuJobPool::Claim) { return 99; }});
                    try {
                        auto nf = pool->submit_prioritized(0, std::move(nested));
                        if (!nf.empty() && nf[0].wait_for(5s) == std::future_status::ready && nf[0].get() == 99 &&
                            reentered_ok) {
                            reentered_ok->store(true, std::memory_order_relaxed);
                        }
                    } catch (...) {
                    }
                }
            }
        };
        MockExternalState state;
        state.wait_before_trampoline = true;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(2, {{High}, {Normal}}, false);
        std::atomic<int> dtor_runs{0};
        std::atomic<bool> reentered_ok{false};
        auto cap = std::make_shared<ReentrantCapture>(&pool, &dtor_runs, &reentered_ok);
        std::vector<CpuJobPool::Job> jobs;
        jobs.push_back({50, High, [cap](CpuJobPool::Claim) { return cap ? 50 : 0; }});
        cap.reset();
        auto f1 = pool.submit_prioritized(0, std::move(jobs));
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_spawned == 1; }),
                    "C4 worker never spawned");
        }
        pool.cancel_queued(50);
        {
            std::unique_lock<std::mutex> lk(state.mu);
            state.release_trampoline = true;
            state.cv.notify_all();
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                    "C4 cancelled + reentrant workers did not finish");
        }
        require(dtor_runs.load(std::memory_order_relaxed) == 1, "C4 capture destructor did not run");
        require(reentered_ok.load(std::memory_order_relaxed), "C4 reentrant submit_prioritized did not succeed");
        std::vector<CpuJobPool::Job> tail;
        tail.push_back({51, Normal, [](CpuJobPool::Claim) { return 51; }});
        auto f2 = pool.submit_prioritized(0, std::move(tail));
        require(settled(f2[0]) == 51, "C4 tail job did not complete");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 3; }),
                    "C4 tail worker did not finish");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 1) != state.waited_ids.end(),
                    "C4 cancelled job id must be reaped after capture destructor finishes");
        }
    }

    // Subcase C5 (Astra M2): failed deferred resubmission destroys captures outside mutex_ without deadlocking or self-waiting.
    {
        struct DeferredCap {
            CpuJobPool* pool;
            std::atomic<int>* dtor_runs;
            std::atomic<bool>* reentered_ok;
            DeferredCap(CpuJobPool* p, std::atomic<int>* d, std::atomic<bool>* r)
                : pool(p), dtor_runs(d), reentered_ok(r) {}
            DeferredCap(const DeferredCap&) = delete;
            DeferredCap(DeferredCap&& o) noexcept
                : pool(std::exchange(o.pool, nullptr)),
                  dtor_runs(std::exchange(o.dtor_runs, nullptr)),
                  reentered_ok(std::exchange(o.reentered_ok, nullptr)) {}
            ~DeferredCap() {
                if (!dtor_runs) return;
                dtor_runs->fetch_add(1, std::memory_order_relaxed);
                if (pool) {
                    std::vector<CpuJobPool::Job> nested;
                    nested.push_back({199, High, [](CpuJobPool::Claim) { return 199; }});
                    try {
                        auto nf = pool->submit_prioritized(0, std::move(nested));
                        if (!nf.empty() && nf[0].wait_for(5s) == std::future_status::ready && nf[0].get() == 199 &&
                            reentered_ok) {
                            reentered_ok->store(true, std::memory_order_relaxed);
                        }
                    } catch (...) {
                    }
                }
            }
        };
        MockExternalState state;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(1, {{High, Normal}}, false);
        std::atomic<int> dtor_runs{0};
        std::atomic<bool> reentered_ok{false};
        std::mutex gate_mu;
        std::condition_variable gate_cv;
        bool j1_running = false;
        bool j1_go_yield = false;
        auto cap = std::make_shared<DeferredCap>(&pool, &dtor_runs, &reentered_ok);
        std::vector<CpuJobPool::Job> j1;
        j1.push_back({60, Normal, [&, cap](CpuJobPool::Claim c) {
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                j1_running = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return j1_go_yield; });
            }
            pool.yield_for_awaited(c.worker);
            return cap ? 60 : 0;
        }});
        cap.reset();
        auto f1 = pool.submit_prioritized(0, std::move(j1));
        {
            std::unique_lock<std::mutex> lk(gate_mu);
            require(gate_cv.wait_for(lk, 5s, [&] { return j1_running; }), "C5 worker 1 never entered");
        }
        {
            std::lock_guard<std::mutex> lk(state.mu);
            state.hold_submit_id = 2;
            state.fail_on_submit = 3;
        }
        std::vector<CpuJobPool::Job> j2;
        j2.push_back({61, High, [](CpuJobPool::Claim) { return 61; }});
        auto f2 = pool.submit_prioritized(61, std::move(j2));
        {
            std::lock_guard<std::mutex> lk(gate_mu);
            j1_go_yield = true;
            gate_cv.notify_all();
        }
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                    "C5 yielded job 1 did not finish trampoline");
            state.release_held = true;
            state.cv.notify_all();
        }
        require(settled(f2[0]) == 61, "C5 awaited job failed");
        bool broke = false;
        try {
            (void)f1[0].get();
        } catch (const std::future_error& e) {
            broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
        }
        require(broke, "C5 failed deferred resubmit must break future with broken_promise");
        require(dtor_runs.load(std::memory_order_relaxed) == 1, "C5 capture dtor did not run");
        require(reentered_ok.load(std::memory_order_relaxed), "C5 reentrant submit_prioritized failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 3; }),
                    "C5 workers before tail did not finish");
        }
        std::vector<CpuJobPool::Job> tail;
        tail.push_back({62, Normal, [](CpuJobPool::Claim) { return 62; }});
        auto f3 = pool.submit_prioritized(0, std::move(tail));
        require(settled(f3[0]) == 62, "C5 tail job failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 4; }),
                    "C5 tail worker did not finish");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 2) != state.waited_ids.end(),
                    "C5 awaited job id must be reaped after failed deferred cleanup finishes");
        }
    }

    // Subcase C6 (Astra M3): failed immediate yield resubmission destroys capture outside mutex_ before recording jid.
    {
        struct ImmediateCap {
            CpuJobPool* pool;
            std::atomic<int>* dtor_runs;
            std::atomic<bool>* reentered_ok;
            ImmediateCap(CpuJobPool* p, std::atomic<int>* d, std::atomic<bool>* r)
                : pool(p), dtor_runs(d), reentered_ok(r) {}
            ImmediateCap(const ImmediateCap&) = delete;
            ImmediateCap(ImmediateCap&& o) noexcept
                : pool(std::exchange(o.pool, nullptr)),
                  dtor_runs(std::exchange(o.dtor_runs, nullptr)),
                  reentered_ok(std::exchange(o.reentered_ok, nullptr)) {}
            ~ImmediateCap() {
                if (!dtor_runs) return;
                dtor_runs->fetch_add(1, std::memory_order_relaxed);
                if (pool) {
                    std::vector<CpuJobPool::Job> nested;
                    nested.push_back({299, High, [](CpuJobPool::Claim) { return 299; }});
                    try {
                        auto nf = pool->submit_prioritized(0, std::move(nested));
                        if (!nf.empty() && nf[0].wait_for(5s) == std::future_status::ready && nf[0].get() == 299 &&
                            reentered_ok) {
                            reentered_ok->store(true, std::memory_order_relaxed);
                        }
                    } catch (...) {
                    }
                }
            }
        };
        MockExternalState state;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(1, {{High, Normal}}, false);
        std::atomic<int> dtor_runs{0};
        std::atomic<bool> reentered_ok{false};
        std::mutex gate_mu;
        std::condition_variable gate_cv;
        bool j1_running = false;
        bool j1_go_yield = false;
        auto cap = std::make_shared<ImmediateCap>(&pool, &dtor_runs, &reentered_ok);
        std::vector<CpuJobPool::Job> j1;
        j1.push_back({70, Normal, [&, cap](CpuJobPool::Claim c) {
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                j1_running = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return j1_go_yield; });
            }
            pool.yield_for_awaited(c.worker);
            return cap ? 70 : 0;
        }});
        cap.reset();
        auto f1 = pool.submit_prioritized(0, std::move(j1));
        {
            std::unique_lock<std::mutex> lk(gate_mu);
            require(gate_cv.wait_for(lk, 5s, [&] { return j1_running; }), "C6 worker 1 never entered");
        }
        {
            std::lock_guard<std::mutex> lk(state.mu);
            state.hold_submit_id = 2;
            state.fail_on_submit = 3;
        }
        std::vector<CpuJobPool::Job> j2;
        j2.push_back({70, High, [](CpuJobPool::Claim) { return 71; }});
        auto f2 = pool.submit_prioritized(70, std::move(j2));
        {
            std::lock_guard<std::mutex> lk(gate_mu);
            j1_go_yield = true;
            gate_cv.notify_all();
        }
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                    "C6 yielded + reentrant workers did not finish");
            state.release_held = true;
            state.cv.notify_all();
        }
        bool broke = false;
        try {
            (void)f1[0].get();
        } catch (const std::future_error& e) {
            broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
        }
        require(broke, "C6 failed immediate yield resubmit must break future with broken_promise");
        require(settled(f2[0]) == 71, "C6 second job failed");
        require(dtor_runs.load(std::memory_order_relaxed) == 1, "C6 capture dtor did not run");
        require(reentered_ok.load(std::memory_order_relaxed), "C6 reentrant submit_prioritized failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 3; }),
                    "C6 workers before tail did not finish");
        }
        std::vector<CpuJobPool::Job> tail;
        tail.push_back({72, Normal, [](CpuJobPool::Claim) { return 72; }});
        auto f3 = pool.submit_prioritized(0, std::move(tail));
        require(settled(f3[0]) == 72, "C6 tail job failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 4; }),
                    "C6 tail worker did not finish");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 1) != state.waited_ids.end(),
                    "C6 failed yield job id must still be reaped after capture destructor finishes");
        }
    }

    // Subcase C7 (Astra M1): normal completion with small SBO-eligible capture releases capture cleanly before done_jid is reapable.
    {
        struct NormalCap {
            CpuJobPool* pool;
            std::atomic<int>* dtor_runs;
            std::atomic<bool>* reentered_ok;
            NormalCap(CpuJobPool* p, std::atomic<int>* d, std::atomic<bool>* r)
                : pool(p), dtor_runs(d), reentered_ok(r) {}
            ~NormalCap() {
                dtor_runs->fetch_add(1, std::memory_order_relaxed);
                if (pool) {
                    std::vector<CpuJobPool::Job> nested;
                    nested.push_back({399, High, [](CpuJobPool::Claim) { return 399; }});
                    try {
                        auto nf = pool->submit_prioritized(0, std::move(nested));
                        if (!nf.empty() && nf[0].wait_for(5s) == std::future_status::ready && nf[0].get() == 399 &&
                            reentered_ok) {
                            reentered_ok->store(true, std::memory_order_relaxed);
                        }
                    } catch (...) {
                    }
                }
            }
        };
        MockExternalState state;
        g_state = &state;
        CpuJobPool::set_external_backend(&ops);
        MockReset reset;

        CpuJobPool pool(1, {{High, Normal}}, false);
        std::atomic<int> dtor_runs{0};
        std::atomic<bool> reentered_ok{false};
        auto cap = std::make_shared<NormalCap>(&pool, &dtor_runs, &reentered_ok);
        static_assert(sizeof(std::shared_ptr<NormalCap>) <= 16);
        std::vector<CpuJobPool::Job> j1;
        j1.push_back({80, Normal, [cap](CpuJobPool::Claim) { return cap ? 80 : 0; }});
        cap.reset();
        auto f1 = pool.submit_prioritized(0, std::move(j1));
        require(settled(f1[0]) == 80, "C7 job failed");
        require(dtor_runs.load(std::memory_order_relaxed) == 1, "C7 capture dtor did not run");
        require(reentered_ok.load(std::memory_order_relaxed), "C7 reentrant submit_prioritized failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 2; }),
                    "C7 workers before tail did not finish");
        }
        std::vector<CpuJobPool::Job> tail;
        tail.push_back({81, Normal, [](CpuJobPool::Claim) { return 81; }});
        auto f2 = pool.submit_prioritized(0, std::move(tail));
        require(settled(f2[0]) == 81, "C7 tail job failed");
        {
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 3; }),
                    "C7 tail worker did not finish");
            require(std::find(state.waited_ids.begin(), state.waited_ids.end(), 1) != state.waited_ids.end(),
                    "C7 job 1 id must be reaped cleanly");
        }
    }

    // Subcase C8 (Astra M1): directly captured, SBO-eligible, nothrow-copyable object whose destructor locks pool->mutex_
    // and submits follow-up work runs outside mutex_ across normal completion, individual cancel_queued, and cancel_pending.
    {
        struct SboState {
            CpuJobPool* pool = nullptr;
            std::atomic<int> live{0};
            std::atomic<int> dtor_runs{0};
            std::atomic<std::size_t> queued_seen{std::numeric_limits<std::size_t>::max()};
            std::atomic<bool> reentered_ok{false};
        };
        struct DirectSboCap {
            SboState* st = nullptr;
            bool reenter = false;
            DirectSboCap(SboState* s, bool r) noexcept : st(s), reenter(r) {
                if (st) st->live.fetch_add(1, std::memory_order_relaxed);
            }
            DirectSboCap(const DirectSboCap& o) noexcept : st(o.st), reenter(o.reenter) {
                if (st) st->live.fetch_add(1, std::memory_order_relaxed);
            }
            DirectSboCap(DirectSboCap&& o) noexcept : st(std::exchange(o.st, nullptr)), reenter(o.reenter) {}
            ~DirectSboCap() {
                if (!st) return;
                if (st->live.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    st->dtor_runs.fetch_add(1, std::memory_order_relaxed);
                    if (st->pool) {
                        st->queued_seen.store(st->pool->queued_count(), std::memory_order_relaxed);
                        if (reenter) {
                            std::vector<CpuJobPool::Job> nested;
                            nested.push_back({499, High, [](CpuJobPool::Claim) { return 499; }});
                            try {
                                auto nf = st->pool->submit_prioritized(0, std::move(nested));
                                if (!nf.empty() && nf[0].wait_for(5s) == std::future_status::ready &&
                                    nf[0].get() == 499) {
                                    st->reentered_ok.store(true, std::memory_order_relaxed);
                                }
                            } catch (...) {
                            }
                        }
                    }
                }
            }
        };
        static_assert(sizeof(DirectSboCap) <= 16);
        static_assert(std::is_nothrow_copy_constructible_v<DirectSboCap>);
        static_assert(!std::is_trivially_copyable_v<DirectSboCap>);

        // C8a: normal completion with direct SBO capture
        {
            MockExternalState state;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            SboState sbo_st{&pool};
            std::vector<CpuJobPool::Job> j1;
            {
                DirectSboCap cap(&sbo_st, true);
                j1.push_back({85, Normal, [cap](CpuJobPool::Claim) { return cap.st ? 85 : 0; }});
            }
            auto f1 = pool.submit_prioritized(0, std::move(j1));
            require(settled(f1[0]) == 85, "C8a job failed");
            require(sbo_st.dtor_runs.load(std::memory_order_relaxed) == 1, "C8a direct SBO dtor did not run");
            require(sbo_st.queued_seen.load(std::memory_order_relaxed) == 0,
                    "C8a queued_count inside SBO dtor deadlocked or read stale state");
            require(sbo_st.reentered_ok.load(std::memory_order_relaxed), "C8a reentrant submit failed");
            std::unique_lock<std::mutex> lk(state.mu);
            require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 2; }),
                    "C8a workers did not finish");
        }

        // C8b: individual cancel_queued with direct SBO capture
        {
            MockExternalState state;
            state.allow_cancel_job = true;
            state.skip_worker_spawn = true;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            SboState sbo_st{&pool};
            std::vector<CpuJobPool::Job> j1;
            {
                DirectSboCap cap(&sbo_st, true);
                j1.push_back({86, Normal, [cap](CpuJobPool::Claim) { return cap.st ? 86 : 0; }});
            }
            auto f1 = pool.submit_prioritized(0, std::move(j1));
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.skip_worker_spawn = false;
            }
            pool.cancel_queued(86);
            require(sbo_st.dtor_runs.load(std::memory_order_relaxed) == 1, "C8b cancel_queued dtor did not run");
            require(sbo_st.queued_seen.load(std::memory_order_relaxed) == 0, "C8b queued_count inside dtor failed");
            require(sbo_st.reentered_ok.load(std::memory_order_relaxed), "C8b reentrant submit failed");
            bool broke = false;
            try {
                (void)f1[0].get();
            } catch (const std::future_error& e) {
                broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(broke, "C8b cancelled future must settle with broken_promise");
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= 1; }),
                        "C8b reentered worker did not finish");
            }
        }

        // C8c: cancel_pending with direct SBO capture
        {
            MockExternalState state;
            state.skip_worker_spawn = true;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            SboState sbo_st{&pool};
            std::vector<CpuJobPool::Job> j1;
            {
                DirectSboCap cap(&sbo_st, false);
                j1.push_back({87, Normal, [cap](CpuJobPool::Claim) { return cap.st ? 87 : 0; }});
            }
            auto f1 = pool.submit_prioritized(0, std::move(j1));
            pool.cancel_pending();
            require(sbo_st.dtor_runs.load(std::memory_order_relaxed) == 1, "C8c cancel_pending dtor did not run");
            require(sbo_st.queued_seen.load(std::memory_order_relaxed) == 0, "C8c queued_count inside dtor failed");
            bool broke = false;
            try {
                (void)f1[0].get();
            } catch (const std::future_error& e) {
                broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(broke, "C8c cancel_pending future must settle with broken_promise");
        }

        // C9 (Astra R8 M1): concurrent retired trampoline during partial batch rollback with no gate delay.
        for (int iter = 0; iter < 16; ++iter) {
            MockExternalState state;
            state.fail_on_submit = 3;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(2, {{High}, {Normal}}, false);
            std::atomic<int> body_runs{0};
            std::vector<CpuJobPool::Job> jobs;
            jobs.push_back({101, High, [&](CpuJobPool::Claim) { ++body_runs; return 1; }});
            jobs.push_back({102, Normal, [&](CpuJobPool::Claim) { ++body_runs; return 2; }});
            jobs.push_back({103, Normal, [&](CpuJobPool::Claim) { ++body_runs; return 3; }});
            bool threw = false;
            try {
                (void)pool.submit_prioritized(0, std::move(jobs));
            } catch (const std::length_error&) {
                threw = true;
            }
            require(threw, "C9 partial batch failure must throw std::length_error");
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished >= state.workers_spawned; }),
                        "C9 workers did not finish");
            }
            require(pool.external_retired_count() == 0, "C9 retired entries must drain cleanly");
            pool.cancel_pending();
        }

        // C10 (Astra R8 M4): failed batch admission must preserve prior awaited job ID and worker mask.
        {
            MockExternalState state;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::atomic<bool> j1_resumed_after_b{false};
            std::atomic<bool> b_finished{false};

            std::vector<CpuJobPool::Job> b1;
            b1.push_back({201, Normal, [&](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                j1_resumed_after_b.store(b_finished.load(std::memory_order_acquire), std::memory_order_relaxed);
                return 201;
            }});
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C10 j1 never entered");
            }

            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({202, High, [&](CpuJobPool::Claim) {
                b_finished.store(true, std::memory_order_release);
                return 202;
            }});
            auto f2 = pool.submit_prioritized(202, std::move(b2));

            // Fail a new batch trying to overwrite awaited with 999 while 202 is awaited.
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.fail_on_submit = 3;
            }
            std::vector<CpuJobPool::Job> b3;
            b3.push_back({999, High, [](CpuJobPool::Claim) { return 999; }});
            bool b3_threw = false;
            try {
                (void)pool.submit_prioritized(999, std::move(b3));
            } catch (const std::length_error&) {
                b3_threw = true;
            }
            require(b3_threw, "C10 failing batch must throw");

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C10 j1 yield never finished");
                state.fail_on_submit = 0;
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f2[0]) == 202, "C10 awaited job 202 failed");
            require(settled(f1[0]) == 201, "C10 deferred job 201 did not complete after awaited 202");
            require(j1_resumed_after_b.load(std::memory_order_relaxed),
                    "C10 deferred job resumed before prior awaited job 202 finished");
        }

        // C11a/b/c (Astra R8 M3): cancelling or skipping awaited job B flushes deferred job A.
        {
            // C11a: cancel_queued_if_pending(B) with allow_cancel_job=true flushes A to completion.
            MockExternalState state;
            state.allow_cancel_job = true;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back({301, Normal, [&](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                return 301;
            }});
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C11a j1 never entered");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.wait_before_trampoline = true;
                state.release_trampoline = false;
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({302, High, [](CpuJobPool::Claim) { return 302; }});
            auto f2 = pool.submit_prioritized(302, std::move(b2));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C11a j1 yield never finished");
                state.wait_before_trampoline = false;
                state.release_trampoline = true;
                state.cv.notify_all();
            }
            require(pool.cancel_queued_if_pending(302), "C11a cancel_queued_if_pending(302) must return true");
            bool b_broke = false;
            try { (void)f2[0].get(); } catch (const std::future_error& e) {
                b_broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(b_broke, "C11a cancelled B future must break");
            require(settled(f1[0]) == 301, "C11a deferred A stayed stranded after B cancellation");
            {
                std::unique_lock<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
        }
        {
            // C11b: cancel_queued(B) with allow_cancel_job=false leaves B skipped in trampoline; skipped trampoline flushes A.
            MockExternalState state;
            state.allow_cancel_job = false;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back({311, Normal, [&](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                return 311;
            }});
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C11b j1 never entered");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({312, High, [](CpuJobPool::Claim) { return 312; }});
            auto f2 = pool.submit_prioritized(312, std::move(b2));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C11b j1 yield never finished");
            }
            pool.cancel_queued(312);
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
            bool b_broke = false;
            try { (void)f2[0].get(); } catch (const std::future_error& e) {
                b_broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(b_broke, "C11b cancelled B future must break");
            require(settled(f1[0]) == 311, "C11b skipped trampoline of B failed to flush deferred A");
        }
        {
            // C11c: flushed deferred job A failing re-enqueue when awaited B is cancelled settles cleanly.
            MockExternalState state;
            state.allow_cancel_job = true;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::atomic<int> dtor_runs{0};
            struct ReenterCap {
                CpuJobPool* pool;
                std::atomic<int>* runs;
                ReenterCap(CpuJobPool* p, std::atomic<int>* r) : pool(p), runs(r) {}
                ReenterCap(const ReenterCap&) = delete;
                ~ReenterCap() {
                    runs->fetch_add(1, std::memory_order_relaxed);
                    (void)pool->queued_count();
                }
            };
            auto cap = std::make_shared<ReenterCap>(&pool, &dtor_runs);
            std::vector<CpuJobPool::Job> b1;
            b1.push_back({321, Normal, [&, cap](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                return cap ? 321 : 0;
            }});
            cap.reset();
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C11c j1 never entered");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
                state.fail_on_submit = 3;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({322, High, [](CpuJobPool::Claim) { return 322; }});
            auto f2 = pool.submit_prioritized(322, std::move(b2));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C11c j1 yield never finished");
            }
            require(pool.cancel_queued_if_pending(322), "C11c cancel B must return true");
            bool a_broke = false;
            try { (void)f1[0].get(); } catch (const std::future_error& e) {
                a_broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(a_broke, "C11c failed deferred flush must break future A");
            require(dtor_runs.load(std::memory_order_relaxed) == 1, "C11c capture dtor did not run");
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
        }

        // C12a (Astra M3 / Opus m2): retargeting awaited_ to an already-deferred job promotes and runs it.
        {
            MockExternalState state;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::vector<CpuJobPool::Job> b1;
            b1.push_back({401, Normal, [&](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                return 401;
            }});
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C12a j1 never entered");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({402, High, [](CpuJobPool::Claim) { return 402; }});
            auto f2 = pool.submit_prioritized(402, std::move(b2));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C12a j1 yield never finished");
            }
            // Retarget awaited_ to deferred job 401 while 402 is still held.
            (void)pool.submit_prioritized(401, {});
            require(settled(f1[0]) == 401, "C12a retargeted deferred job 401 did not promote and finish");
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f2[0]) == 402, "C12a held job 402 did not finish");
        }

        // C12b (Astra M3 / Opus m2): failed promotion of deferred awaited job destroys capture outside mutex and flushes peers.
        {
            MockExternalState state;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool j1_entered = false;
            bool j1_go_yield = false;
            std::atomic<int> dtor_runs{0};
            struct PromoteCap {
                CpuJobPool* pool;
                std::atomic<int>* runs;
                PromoteCap(CpuJobPool* p, std::atomic<int>* r) : pool(p), runs(r) {}
                PromoteCap(const PromoteCap&) = delete;
                ~PromoteCap() {
                    runs->fetch_add(1, std::memory_order_relaxed);
                    (void)pool->queued_count();
                }
            };
            auto cap = std::make_shared<PromoteCap>(&pool, &dtor_runs);
            std::vector<CpuJobPool::Job> b1;
            b1.push_back({411, Normal, [&, cap](CpuJobPool::Claim c) {
                {
                    std::unique_lock<std::mutex> lk(gate_mu);
                    if (!j1_entered) {
                        j1_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return j1_go_yield; });
                        pool.yield_for_awaited(c.worker);
                    }
                }
                return cap ? 411 : 0;
            }});
            cap.reset();
            auto f1 = pool.submit_prioritized(0, std::move(b1));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return j1_entered; }), "C12b j1 never entered");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> b2;
            b2.push_back({412, High, [](CpuJobPool::Claim) { return 412; }});
            auto f2 = pool.submit_prioritized(412, std::move(b2));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                j1_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C12b j1 yield never finished");
            }
            std::vector<CpuJobPool::Job> bc;
            bc.push_back({413, Normal, [&](CpuJobPool::Claim c) {
                if (state.fail_on_submit == 0) pool.yield_for_awaited(c.worker);
                return 413;
            }});
            auto fc = pool.submit_prioritized(412, std::move(bc));
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                        "C12b peer job 413 yield never finished");
                state.fail_on_submit = 4;
            }
            (void)pool.submit_prioritized(411, {});
            bool a_broke = false;
            try { (void)f1[0].get(); } catch (const std::future_error& e) {
                a_broke = (e.code() == std::make_error_code(std::future_errc::broken_promise));
            }
            require(a_broke, "C12b failed promotion must break future A");
            require(dtor_runs.load(std::memory_order_relaxed) == 1, "C12b capture dtor did not run");
            require(settled(fc[0]) == 413, "C12b peer deferred job 413 stayed stranded after failed A promotion");
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f2[0]) == 412, "C12b held job 412 did not finish");
        }

        // C13 (Astra M4): heterogeneous 2-worker promotion across workers uses current worker for yield while keeping first order.
        {
            MockExternalState state;
            state.worker_override[1] = 1u; // High blocker holding Worker 1
            state.worker_override[2] = 0u; // Normal job A initial claim on Worker 0
            state.worker_override[3] = 0u; // Held Normal job 504
            state.worker_override[4] = 1u; // Promoted job A migrated to Worker 1
            state.worker_override[5] = 1u; // Awaited High job B eligible only on Worker 1
            state.worker_override[6] = 1u; // Job A final resume after B
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(2, {{Normal}, {High, Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool blk_entered = false, blk_go = false;
            bool a_entered1 = false, a_go_yield1 = false;
            bool a_entered2 = false, a_go_yield2 = false;
            std::atomic<int> a_runs{0};
            std::atomic<unsigned> migrated_worker{99};
            std::atomic<std::uint64_t> migrated_order{0};
            std::atomic<bool> b_done{false};
            std::atomic<bool> b_ran_before_a_finished{false};

            std::vector<CpuJobPool::Job> blk;
            blk.push_back({503, High, [&](CpuJobPool::Claim) {
                std::unique_lock<std::mutex> lk(gate_mu);
                blk_entered = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return blk_go; });
                return 503;
            }});
            auto f_blk = pool.submit_prioritized(0, std::move(blk));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return blk_entered; }), "C13 blocker did not enter Worker 1");
            }

            std::vector<CpuJobPool::Job> ba;
            ba.push_back({501, Normal, [&](CpuJobPool::Claim c) {
                const int run = ++a_runs;
                if (run == 1) {
                    {
                        std::unique_lock<std::mutex> lk(gate_mu);
                        a_entered1 = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return a_go_yield1; });
                    }
                    pool.yield_for_awaited(c.worker);
                } else if (run == 2) {
                    migrated_worker.store(c.worker, std::memory_order_relaxed);
                    migrated_order.store(c.order, std::memory_order_relaxed);
                    {
                        std::unique_lock<std::mutex> lk(gate_mu);
                        a_entered2 = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return a_go_yield2; });
                    }
                    pool.yield_for_awaited(c.worker);
                }
                b_ran_before_a_finished.store(b_done.load(std::memory_order_acquire), std::memory_order_relaxed);
                return 501;
            }});
            auto f_a = pool.submit_prioritized(0, std::move(ba));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return a_entered1; }), "C13 job A run 1 never entered");
            }

            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 3;
            }
            std::vector<CpuJobPool::Job> b_hold;
            b_hold.push_back({504, Normal, [](CpuJobPool::Claim) { return 504; }});
            auto f_hold = pool.submit_prioritized(504, std::move(b_hold));

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                a_go_yield1 = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C13 job A yield 1 never finished");
            }
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                blk_go = true;
                gate_cv.notify_all();
            }
            require(settled(f_blk[0]) == 503, "C13 blocker failed");

            // Promote deferred job A (501) while 504 is still held; mock migrates A from Worker 0 to Worker 1.
            (void)pool.submit_prioritized(501, {});
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return a_entered2; }), "C13 promoted job A never entered Worker 1");
            }

            // Hold queued High job B before its mock worker enters Worker 1 while A currently occupies Worker 1.
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.wait_before_trampoline = true;
            }
            // Submit High awaited job B (502, eligible only on Worker 1) while Worker 0 is idle.
            std::vector<CpuJobPool::Job> bb;
            bb.push_back({502, High, [&](CpuJobPool::Claim c) {
                require(c.worker == 1u, "C13 High job B ran on wrong worker");
                b_done.store(true, std::memory_order_release);
                return 502;
            }});
            auto f_b = pool.submit_prioritized(502, std::move(bb));
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                a_go_yield2 = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 3; }),
                        "C13 migrated job A yield never finished");
                state.release_trampoline = true;
                state.cv.notify_all();
            }
            require(settled(f_b[0]) == 502, "C13 High job B deadlocked behind migrated job A");
            require(settled(f_a[0]) == 501, "C13 migrated job A did not complete");
            require(migrated_worker.load(std::memory_order_relaxed) == 1u,
                    "C13 trampoline did not pass actual migrating physical worker");
            require(migrated_order.load(std::memory_order_relaxed) == 2u,
                    "C13 trampoline lost original first claim order");
            require(b_ran_before_a_finished.load(std::memory_order_relaxed),
                    "C13 High job B did not finish before job A completed");
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f_hold[0]) == 504, "C13 held job 504 failed");
        }

        // C14 (Astra R11 m2): held promoted A (queued on external backend) unblocks yield on another eligible worker.
        {
            MockExternalState state;
            state.worker_override[1] = 1u; // Blocker B1 occupying Worker 1 while A yields on Worker 0
            state.worker_override[2] = 0u; // Normal job A initially claimed on Worker 0 (first.worker=0)
            state.worker_override[3] = 0u; // Held blocker Z (602) keeping A deferred
            state.worker_override[4] = 0u; // High job Y occupying Worker 0
            state.worker_override[5] = 1u; // Normal job X on Worker 1 (another eligible worker for Normal)
            state.worker_override[6] = 0u; // Promoted job A (601)
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(2, {{High, Normal}, {Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool b1_entered = false, b1_go = false;
            bool a_entered1 = false, a_go_yield = false;
            bool y_entered = false, y_go = false;
            bool x_entered = false, x_go_yield = false;
            std::atomic<int> a_runs{0};
            std::atomic<int> x_runs{0};
            std::atomic<bool> a_done{false};
            std::atomic<bool> a_ran_before_x_finished{false};

            std::vector<CpuJobPool::Job> bb1;
            bb1.push_back({600, Normal, [&](CpuJobPool::Claim) {
                std::unique_lock<std::mutex> lk(gate_mu);
                b1_entered = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return b1_go; });
                return 600;
            }});
            auto f_b1 = pool.submit_prioritized(0, std::move(bb1));

            std::vector<CpuJobPool::Job> ba;
            ba.push_back({601, Normal, [&](CpuJobPool::Claim c) {
                const int run = ++a_runs;
                if (run == 1) {
                    {
                        std::unique_lock<std::mutex> lk(gate_mu);
                        a_entered1 = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return a_go_yield; });
                    }
                    pool.yield_for_awaited(c.worker);
                }
                a_done.store(true, std::memory_order_release);
                return 601;
            }});
            auto f_a = pool.submit_prioritized(0, std::move(ba));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return b1_entered && a_entered1; }),
                        "C14 blocker B1 or job A run 1 never entered");
            }

            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 3;
            }
            std::vector<CpuJobPool::Job> bz;
            bz.push_back({602, Normal, [](CpuJobPool::Claim) { return 602; }});
            auto f_hold = pool.submit_prioritized(602, std::move(bz));

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                a_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C14 job A yield never finished");
            }
            {
                std::lock_guard<std::mutex> lk(gate_mu);
                b1_go = true;
                gate_cv.notify_all();
            }
            require(settled(f_b1[0]) == 600, "C14 blocker B1 failed");
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                        "C14 blocker B1 teardown never finished");
            }

            std::vector<CpuJobPool::Job> by;
            by.push_back({605, High, [&](CpuJobPool::Claim) {
                std::unique_lock<std::mutex> lk(gate_mu);
                y_entered = true;
                gate_cv.notify_all();
                gate_cv.wait(lk, [&] { return y_go; });
                return 605;
            }});
            auto f_y = pool.submit_prioritized(602, std::move(by));

            std::vector<CpuJobPool::Job> bx;
            bx.push_back({603, Normal, [&](CpuJobPool::Claim c) {
                const int run = ++x_runs;
                if (run == 1) {
                    {
                        std::unique_lock<std::mutex> lk(gate_mu);
                        x_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return x_go_yield; });
                    }
                    pool.yield_for_awaited(c.worker);
                }
                a_ran_before_x_finished.store(a_done.load(std::memory_order_acquire), std::memory_order_relaxed);
                return 603;
            }});
            auto f_x = pool.submit_prioritized(602, std::move(bx));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return y_entered && x_entered; }),
                        "C14 workers 0 and 1 never occupied");
            }

            // Hold promoted A before trampoline entry so A stays queued while X tests eligible mask on Worker 1.
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.wait_before_trampoline = true;
            }
            (void)pool.submit_prioritized(601, {});

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                x_go_yield = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 3; }),
                        "C14 job X on Worker 1 did not yield for queued promoted A");
            }

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                y_go = true;
                gate_cv.notify_all();
            }
            require(settled(f_y[0]) == 605, "C14 blocker Y failed");
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 4; }),
                        "C14 blocker Y teardown never finished");
            }
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_trampoline = true;
                state.cv.notify_all();
            }
            require(settled(f_a[0]) == 601, "C14 promoted A failed");
            require(settled(f_x[0]) == 603, "C14 yielded X failed");
            require(x_runs.load(std::memory_order_relaxed) == 2, "C14 X did not yield to promoted queued A");
            require(a_ran_before_x_finished.load(std::memory_order_relaxed),
                    "C14 job X resumed before promoted A completed");
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f_hold[0]) == 602, "C14 held job 602 failed");
        }

        // C15 (Opus R11 n2): immediate re-queue of yielded job refreshes awaited_workers_ if it became awaited_.
        {
            MockExternalState state;
            g_state = &state;
            CpuJobPool::set_external_backend(&ops);
            MockReset reset;

            CpuJobPool pool(1, {{Normal}}, false);
            std::mutex gate_mu;
            std::condition_variable gate_cv;
            bool a_entered = false, a_go_yield = false;
            bool a_unwound = false, hook_go = false;
            std::atomic<int> x_runs{0};
            std::atomic<bool> a_done{false};
            std::atomic<bool> a_ran_before_x_finished{false};

            std::vector<CpuJobPool::Job> ba;
            ba.push_back({701, Normal, [&](CpuJobPool::Claim c) {
                if (!a_done.load(std::memory_order_relaxed)) {
                    struct UnwindHook {
                        std::mutex& mu;
                        std::condition_variable& cv;
                        bool& unwound;
                        bool& go;
                        bool armed = true;
                        ~UnwindHook() {
                            if (!armed) return;
                            std::unique_lock<std::mutex> lk(mu);
                            unwound = true;
                            cv.notify_all();
                            cv.wait(lk, [&] { return go; });
                        }
                    } hook{gate_mu, gate_cv, a_unwound, hook_go};
                    {
                        std::unique_lock<std::mutex> lk(gate_mu);
                        a_entered = true;
                        gate_cv.notify_all();
                        gate_cv.wait(lk, [&] { return a_go_yield; });
                    }
                    pool.yield_for_awaited(c.worker);
                    hook.armed = false;
                }
                a_done.store(true, std::memory_order_release);
                return 701;
            }});
            auto f_a = pool.submit_prioritized(0, std::move(ba));
            {
                std::unique_lock<std::mutex> lk(gate_mu);
                require(gate_cv.wait_for(lk, 5s, [&] { return a_entered; }), "C15 job A never entered");
            }

            // Hold temporary awaited blocker Z (submit #2) so job A throws YieldForAwaited.
            {
                std::lock_guard<std::mutex> lk(state.mu);
                state.hold_submit_id = 2;
            }
            std::vector<CpuJobPool::Job> bz;
            bz.push_back({702, Normal, [](CpuJobPool::Claim) { return 702; }});
            auto f_hold = pool.submit_prioritized(702, std::move(bz));

            {
                std::unique_lock<std::mutex> lk(gate_mu);
                a_go_yield = true;
                gate_cv.notify_all();
                require(gate_cv.wait_for(lk, 5s, [&] { return a_unwound; }), "C15 unwind hook never fired");
            }

            // Finish blocker Z (submit #2), hold X (submit #3) on wait_before_trampoline while
            // submit_prioritized(701, {X}) runs while 701 is still running (awaited_workers_ == 0),
            // and hold A's direct re-queue (submit #4) on hold_submit_id=4.
            {
                std::unique_lock<std::mutex> lk(state.mu);
                state.release_held = true;
                state.cv.notify_all();
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 1; }),
                        "C15 blocker Z did not finish");
                state.release_held = false;
                state.hold_submit_id = 4;
                state.wait_before_trampoline = true;
            }
            require(settled(f_hold[0]) == 702, "C15 blocker Z failed");

            std::vector<CpuJobPool::Job> bx;
            bx.push_back({703, Normal, [&](CpuJobPool::Claim c) {
                if (++x_runs == 1) pool.yield_for_awaited(c.worker);
                a_ran_before_x_finished.store(a_done.load(std::memory_order_acquire), std::memory_order_relaxed);
                return 703;
            }});
            auto f_x = pool.submit_prioritized(701, std::move(bx));

            {
                std::lock_guard<std::mutex> lk(gate_mu);
                hook_go = true;
                gate_cv.notify_all();
            }
            {
                std::unique_lock<std::mutex> lk(state.mu);
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 2; }),
                        "C15 yielded A re-queue never finished");
                state.release_trampoline = true;
                state.cv.notify_all();
                require(state.cv.wait_for(lk, 5s, [&] { return state.workers_finished == 3; }),
                        "C15 X did not yield for re-queued awaited 701");
                state.release_held = true;
                state.cv.notify_all();
            }
            require(settled(f_a[0]) == 701, "C15 re-queued A failed");
            require(settled(f_x[0]) == 703, "C15 yielded X failed");
            require(x_runs.load(std::memory_order_relaxed) == 2, "C15 X failed to yield on refreshed mask");
            require(a_ran_before_x_finished.load(std::memory_order_relaxed),
                    "C15 X completed before re-queued awaited A");
        }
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
