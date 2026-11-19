// Exercise the configured worker and its actual typed queue against a known backlog.
#include <kcenon/thread/core/typed_thread_pool.h>
#include <kcenon/thread/core/typed_thread_worker.h>
#include <kcenon/thread/impl/typed_pool/callback_typed_job.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace kcenon::thread;
using enum job_types;
using namespace std::chrono_literals;

static void check(const kcenon::common::VoidResult& result) {
    if (result.is_err()) throw std::runtime_error(result.error().message);
}

static void exercise(std::vector<job_types> preferences, const std::vector<int>& expected) {
    const std::array jobs{Background, Batch, RealTime, Batch, RealTime, Background};
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<int> ran;
    auto pool = std::make_shared<typed_thread_pool>();
    auto queue = pool->get_job_queue();
    for (int i = 0; i < static_cast<int>(jobs.size()); ++i) {
        check(queue->enqueue(std::make_unique<callback_typed_job>([&, i] {
            std::lock_guard lock(mutex);
            ran.push_back(i);
            changed.notify_one();
            return kcenon::common::ok();
        }, jobs[i])));
    }
    auto await_order = [&](const std::vector<int>& order) {
        std::unique_lock lock(mutex);
        if (!changed.wait_for(lock, std::chrono::seconds(5), [&] { return ran.size() >= order.size(); })
            || ran != order) throw std::runtime_error("unexpected worker priority order");
    };
    check(pool->enqueue(std::make_unique<typed_thread_worker>(std::move(preferences))));
    check(pool->start());
    await_order(expected);
    if (expected.size() < jobs.size()) {
        if (queue->empty(std::vector<job_types>{Background}))
            throw std::runtime_error("excluded Background jobs disappeared");
        check(pool->enqueue(std::make_unique<typed_thread_worker>(std::vector<job_types>{Background})));
        auto all = expected;
        all.insert(all.end(), {0, 5});
        await_order(all);
    }
    check(pool->stop(false));
}

// Signal after the original predicate has seen all permitted queues empty.
class ObservedWorker final : public typed_thread_worker {
public:
    explicit ObservedWorker(std::promise<void>& idle) : typed_thread_worker({RealTime, Batch}), idle_(idle) {}
private:
    bool should_continue_work() const override {
        const bool ready = typed_thread_worker::should_continue_work();
        if (!ready) std::call_once(once_, [&] { idle_.set_value(); });
        return ready;
    }
    std::promise<void>& idle_;
    mutable std::once_flag once_;
};

static bool fallback_after_idle(bool periodic_wake) {
    std::promise<void> idle, ran;
    auto finished = ran.get_future();
    auto pool = std::make_shared<typed_thread_pool>();
    auto worker = std::make_unique<ObservedWorker>(idle);
    if (periodic_wake) worker->set_wake_interval(5ms);
    check(pool->enqueue(std::move(worker)));
    check(pool->start());
    if (idle.get_future().wait_for(5s) != std::future_status::ready)
        throw std::runtime_error("worker never checked its empty queues");
    check(pool->enqueue(std::make_unique<callback_typed_job>([&] {
        ran.set_value();
        return kcenon::common::ok();
    }, Batch)));
    const bool completed = finished.wait_for(periodic_wake ? 2s : 500ms) == std::future_status::ready;
    if (!completed && pool->get_job_queue()->empty(std::vector<job_types>{Batch}) &&
        finished.wait_for(2s) != std::future_status::ready)
        throw std::runtime_error("fallback job disappeared");
    check(pool->stop(false));
    if (finished.wait_for(0ms) != std::future_status::ready)
        throw std::runtime_error("fallback job was not drained on shutdown");
    return completed;
}

int main() {
    try {
        exercise({RealTime, Batch, Background}, {2, 4, 1, 3, 0, 5});
        exercise({Batch, RealTime}, {1, 3, 2, 4});
        std::cout << "RealTime -> Batch -> Background: R1 R2 B1 B2 G1 G2\n"
                     "Batch -> RealTime: B1 B2 R1 R2; Background worker: G1 G2\n";
        std::cout << "Batch submitted to an idle worker: "
                  << (fallback_after_idle(false) ? "completed within 500 ms" : "still pending after 500 ms") << '\n';
        if (!fallback_after_idle(true)) throw std::runtime_error("periodic worker missed fallback job");
        std::cout << "Batch submitted with a 5 ms wake interval: completed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
