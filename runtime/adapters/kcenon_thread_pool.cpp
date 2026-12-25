/* Opt-in kcenon::thread backend for runtime/abi/salus_rt_pool.h.
 *
 * Build with:
 *   clang++ -std=c++20 -DSALUS_USE_KCENON_THREAD=1 \
 *     -I<KCENON_THREAD_DIR>/include -Iruntime/abi \
 *     -c runtime/adapters/kcenon_thread_pool.cpp
 *
 * Design note (pinned thread_system @ faf71e7a):
 * We pair kcenon::thread::thread_pool + kcenon::thread::thread_worker +
 * kcenon::thread::cancellation_token with a custom bounded SalusPrioritizedQueue
 * (derived from kcenon::thread::job_queue). We intentionally avoid
 * typed_thread_worker_t (whose condition wait lacks enqueue notification without a
 * polling wake_interval) and aging_typed_job_queue_t::enable_priority_aging()
 * (whose upstream aging loop suffers raw-pointer UAF when unregister_aging_job
 * is omitted).
 */

#include "../abi/salus_rt_pool.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_THREAD) && SALUS_USE_KCENON_THREAD

#include <kcenon/thread/core/callback_job.h>
#include <kcenon/thread/core/cancellation_token.h>
#include <kcenon/thread/core/error_handling.h>
#include <kcenon/thread/core/job_queue.h>
#include <kcenon/thread/core/thread_worker.h>
#include <kcenon/thread/core/worker_policy.h>
#include <kcenon/thread/impl/typed_pool/job_types.h>
#include <kcenon/thread/stealing/enhanced_work_stealing_config.h>
#include <kcenon/thread/thread_pool.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kMaxPools = 64;
constexpr int32_t kMaxWorkers = 64;
constexpr std::size_t kMaxQueued = 256;
constexpr int32_t kMaxWorkIters = 1000000;
std::atomic<bool> g_kcenon_pool_registry_destroyed{false};
std::atomic<bool> g_kcenon_pool_admission_closed{false};

void stop_all_pools_atexit() noexcept;

struct KcenonPoolSlot;

struct WorkerBinding {
    std::uint32_t worker_index = 0;
    std::vector<kcenon::thread::job_types> order;
    bool custom_order = false;
    const KcenonPoolSlot* owner = nullptr;
};

thread_local const WorkerBinding* g_worker_binding = nullptr;

bool valid_priority(int32_t priority) noexcept {
    return priority == SALUS_RT_PRIO_HIGH ||
           priority == SALUS_RT_PRIO_NORMAL ||
           priority == SALUS_RT_PRIO_LOW;
}

kcenon::thread::job_types to_kcenon_job_type(int32_t priority) noexcept {
    if (priority == SALUS_RT_PRIO_HIGH) return kcenon::thread::job_types::RealTime;
    if (priority == SALUS_RT_PRIO_LOW) return kcenon::thread::job_types::Background;
    return kcenon::thread::job_types::Batch;
}

const std::exception_ptr& cancelled_job_exception() {
    alignas(std::exception_ptr) static unsigned char buf[sizeof(std::exception_ptr)];
    static const std::exception_ptr* ptr = ::new (buf) std::exception_ptr(
        std::make_exception_ptr(std::runtime_error("salus pool job cancelled")));
    return *ptr;
}

struct JobState {
    int64_t job_id = 0;
    std::atomic<bool> settled{false};
    std::promise<int32_t> promise;
    std::uint32_t worker_index = 0;
    std::uint64_t claim_order = 0;

    void abandon_noalloc() noexcept {
        if (!settled.exchange(true, std::memory_order_acq_rel)) {
            try {
                promise.set_exception(cancelled_job_exception());
            } catch (...) {
            }
        }
    }
};

class SalusPrioritizedJob final : public kcenon::thread::callback_job {
public:
    SalusPrioritizedJob(
        std::function<kcenon::common::VoidResult(void)> cb,
        int64_t job_id,
        kcenon::thread::job_types priority,
        std::shared_ptr<JobState> state)
        : callback_job(std::move(cb), "salus_prioritized_job"),
          job_id_(job_id),
          priority_(priority),
          state_(std::move(state)) {}

    int64_t salus_job_id() const noexcept { return job_id_; }
    kcenon::thread::job_types salus_priority() const noexcept { return priority_; }
    std::uint64_t enqueue_seq() const noexcept { return enqueue_seq_; }
    std::uint64_t enqueued_at_dispatch() const noexcept { return enqueued_at_dispatch_; }

    void set_queue_stamps(std::uint64_t seq, std::uint64_t dispatch) noexcept {
        enqueue_seq_ = seq;
        enqueued_at_dispatch_ = dispatch;
    }

    void stamp_claim(std::uint32_t worker, std::uint64_t order) noexcept {
        if (state_) {
            state_->worker_index = worker;
            state_->claim_order = order;
        }
    }

    void abandon_state_noalloc() noexcept {
        if (state_) state_->abandon_noalloc();
    }

private:
    int64_t job_id_ = 0;
    kcenon::thread::job_types priority_ = kcenon::thread::job_types::Batch;
    std::uint64_t enqueue_seq_ = 0;
    std::uint64_t enqueued_at_dispatch_ = 0;
    std::shared_ptr<JobState> state_;
};

class SalusPrioritizedQueue final : public kcenon::thread::job_queue {
public:
    SalusPrioritizedQueue(
        bool custom_order,
        std::array<bool, 3> eligible,
        std::atomic<int64_t>& claims_counter)
        : job_queue(std::optional<std::size_t>(kMaxQueued)),
          custom_order_(custom_order),
          eligible_(eligible),
          claims_counter_(claims_counter) {}

    bool is_grade_eligible(int32_t priority) const noexcept {
        const auto idx = static_cast<std::size_t>(to_kcenon_job_type(priority));
        return idx < eligible_.size() && eligible_[idx];
    }

    auto enqueue(std::unique_ptr<kcenon::thread::job>&& value) -> kcenon::common::VoidResult override {
        if (stop_.load()) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        auto* raw = dynamic_cast<SalusPrioritizedJob*>(value.get());
        if (!raw) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::invalid_argument),
                "expected SalusPrioritizedJob",
                "thread_system"};
        }
        const auto prio = static_cast<std::size_t>(raw->salus_priority());
        if (prio >= lanes_.size() || !eligible_[prio]) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::invalid_argument),
                "job priority has no eligible worker",
                "thread_system"};
        }
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            if (stop_.load() || admission_closed_) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_stopped),
                    "Job queue is stopped",
                    "thread_system"};
            }
            if (queued_count_locked() >= kMaxQueued) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_full),
                    "Job queue is full",
                    "thread_system"};
            }
            value.release();
            std::unique_ptr<SalusPrioritizedJob> typed(raw);
            typed->set_queue_stamps(++next_seq_, dispatches_);
            lanes_[prio].push_back(std::move(typed));
        }
        condition_.notify_all();
        return kcenon::common::ok();
    }

    auto enqueue_batch(std::vector<std::unique_ptr<kcenon::thread::job>>&& jobs)
        -> kcenon::common::VoidResult override {
        if (stop_.load()) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        std::vector<std::unique_ptr<SalusPrioritizedJob>> checked;
        checked.reserve(jobs.size());
        for (const auto& j : jobs) {
            auto* raw = dynamic_cast<SalusPrioritizedJob*>(j.get());
            if (!raw) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::invalid_argument),
                    "expected SalusPrioritizedJob",
                    "thread_system"};
            }
            const auto prio = static_cast<std::size_t>(raw->salus_priority());
            if (prio >= lanes_.size() || !eligible_[prio]) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::invalid_argument),
                    "job priority has no eligible worker",
                    "thread_system"};
            }
        }
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            if (stop_.load() || admission_closed_) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_stopped),
                    "Job queue is stopped",
                    "thread_system"};
            }
            if (queued_count_locked() + jobs.size() > kMaxQueued) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_full),
                    "Job queue is full",
                    "thread_system"};
            }
            for (auto& j : jobs) {
                auto* raw = static_cast<SalusPrioritizedJob*>(j.release());
                std::unique_ptr<SalusPrioritizedJob> typed(raw);
                typed->set_queue_stamps(++next_seq_, dispatches_);
                lanes_[static_cast<std::size_t>(typed->salus_priority())].push_back(std::move(typed));
            }
        }
        condition_.notify_all();
        return kcenon::common::ok();
    }

    auto dequeue(void) -> kcenon::common::Result<std::unique_ptr<kcenon::thread::job>> override {
        const WorkerBinding* binding = g_worker_binding;
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [&]() {
            return stop_.load() || has_eligible_locked(binding);
        });
        if (stop_.load()) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        auto popped = pop_for_binding_locked(binding);
        if (!popped) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_empty),
                "there are no jobs to dequeue",
                "thread_system"};
        }
        return std::unique_ptr<kcenon::thread::job>(std::move(popped));
    }

    auto try_dequeue(void) -> kcenon::common::Result<std::unique_ptr<kcenon::thread::job>> override {
        if (stop_.load()) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        const WorkerBinding* binding = g_worker_binding;
        std::scoped_lock<std::mutex> lock(mutex_);
        if (stop_.load()) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        auto popped = pop_for_binding_locked(binding);
        if (!popped) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_empty),
                "there are no jobs to dequeue",
                "thread_system"};
        }
        return std::unique_ptr<kcenon::thread::job>(std::move(popped));
    }

    auto clear(void) -> void override {
        drain_lanes_noexcept(false);
    }

    void close_and_clear() noexcept {
        drain_lanes_noexcept(true);
    }

    bool cancel_job(int64_t job_id) {
        std::unique_ptr<SalusPrioritizedJob> discarded;
        bool removed = false;
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            for (auto& lane : lanes_) {
                for (auto it = lane.begin(); it != lane.end(); ++it) {
                    if ((*it)->salus_job_id() == job_id) {
                        discarded = std::move(*it);
                        lane.erase(it);
                        removed = true;
                        break;
                    }
                }
                if (removed) break;
            }
        }
        if (discarded) discarded->abandon_state_noalloc();
        discarded.reset();
        return removed;
    }

    int32_t queued_count() const noexcept {
        std::scoped_lock<std::mutex> lock(mutex_);
        return static_cast<int32_t>(queued_count_locked());
    }

private:
    static constexpr std::array<kcenon::thread::job_types, 3> kDefaultOrder{
        kcenon::thread::job_types::RealTime,
        kcenon::thread::job_types::Batch,
        kcenon::thread::job_types::Background,
    };

    std::size_t queued_count_locked() const noexcept {
        return lanes_[0].size() + lanes_[1].size() + lanes_[2].size();
    }

    bool has_eligible_locked(const WorkerBinding* binding) const noexcept {
        if (binding && !binding->order.empty()) {
            for (const auto p : binding->order) {
                if (!lanes_[static_cast<std::size_t>(p)].empty()) return true;
            }
            return false;
        }
        return !lanes_[0].empty() || !lanes_[1].empty() || !lanes_[2].empty();
    }

    std::unique_ptr<SalusPrioritizedJob> pop_for_binding_locked(const WorkerBinding* binding) noexcept {
        const std::size_t count = (binding && !binding->order.empty()) ? binding->order.size() : kDefaultOrder.size();
        auto order_at = [&](std::size_t i) -> kcenon::thread::job_types {
            return (binding && !binding->order.empty()) ? binding->order[i] : kDefaultOrder[i];
        };

        std::optional<std::size_t> chosen_lane;
        if (custom_order_) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto idx = static_cast<std::size_t>(order_at(i));
                if (!lanes_[idx].empty()) {
                    chosen_lane = idx;
                    break;
                }
            }
        } else {
            int best_eff = 1000;
            std::uint64_t best_seq = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const auto idx = static_cast<std::size_t>(order_at(i));
                if (lanes_[idx].empty()) continue;
                const auto& front = lanes_[idx].front();
                const std::uint64_t age =
                    dispatches_ > front->enqueued_at_dispatch() ? (dispatches_ - front->enqueued_at_dispatch()) : 0;
                const int boost = static_cast<int>(age / 8);
                const int eff = std::max(0, static_cast<int>(i) - boost);
                if (!chosen_lane || eff < best_eff || (eff == best_eff && front->enqueue_seq() < best_seq)) {
                    chosen_lane = idx;
                    best_eff = eff;
                    best_seq = front->enqueue_seq();
                }
            }
        }

        if (!chosen_lane) return nullptr;
        auto popped = std::move(lanes_[*chosen_lane].front());
        lanes_[*chosen_lane].pop_front();
        ++dispatches_;
        const std::uint64_t order_num = static_cast<std::uint64_t>(
            claims_counter_.fetch_add(1, std::memory_order_relaxed) + 1);
        const std::uint32_t w_idx = binding ? binding->worker_index : 0u;
        popped->stamp_claim(w_idx, order_num);
        return popped;
    }

    void drain_lanes_noexcept(bool close_admission) noexcept {
        for (;;) {
            std::array<std::unique_ptr<SalusPrioritizedJob>, kMaxQueued> batch{};
            std::size_t count = 0;
            bool more = false;
            {
                std::scoped_lock<std::mutex> lock(mutex_);
                if (close_admission) admission_closed_ = true;
                for (auto& lane : lanes_) {
                    while (!lane.empty()) {
                        if (count == batch.size()) {
                            more = true;
                            break;
                        }
                        batch[count++] = std::move(lane.front());
                        lane.pop_front();
                    }
                    if (more) break;
                }
                if (!more) condition_.notify_all();
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (batch[i]) batch[i]->abandon_state_noalloc();
            }
            if (!more) break;
        }
    }

    const bool custom_order_ = false;
    const std::array<bool, 3> eligible_{true, true, true};
    std::atomic<int64_t>& claims_counter_;
    std::array<std::deque<std::unique_ptr<SalusPrioritizedJob>>, 3> lanes_;
    std::uint64_t next_seq_ = 0;
    std::uint64_t dispatches_ = 0;
    bool admission_closed_ = false;
};

class SalusPriorityWorker final : public kcenon::thread::thread_worker {
public:
    SalusPriorityWorker(std::uint32_t index, std::vector<kcenon::thread::job_types> order,
                        bool custom_order, const KcenonPoolSlot* owner)
        : thread_worker(true), binding_{index, std::move(order), custom_order, owner} {}

protected:
    auto before_start(void) -> kcenon::common::VoidResult override {
        g_worker_binding = &binding_;
        return kcenon::common::ok();
    }

    auto after_stop(void) -> kcenon::common::VoidResult override {
        g_worker_binding = nullptr;
        return kcenon::common::ok();
    }

private:
    WorkerBinding binding_;
};

struct KcenonPoolSlot {
    std::atomic<int64_t> claims{0};
    kcenon::thread::cancellation_token cancel_token = kcenon::thread::cancellation_token::create();
    std::shared_ptr<SalusPrioritizedQueue> queue;
    std::shared_ptr<kcenon::thread::thread_pool> pool;
    std::mutex jobs_mu;
    std::unordered_map<int64_t, std::future<int32_t>> futures;
    int64_t next_job_id = 1;
    std::atomic<bool> closed{false};
    std::atomic<int32_t> active{0};
    std::atomic<int32_t> peak_active{0};
};

struct ActiveScope {
    KcenonPoolSlot& slot;
    explicit ActiveScope(KcenonPoolSlot& s) noexcept : slot(s) {
        const int32_t cur = slot.active.fetch_add(1, std::memory_order_relaxed) + 1;
        int32_t prev = slot.peak_active.load(std::memory_order_relaxed);
        while (cur > prev && !slot.peak_active.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {}
    }
    ~ActiveScope() { slot.active.fetch_sub(1, std::memory_order_relaxed); }
};

void stop_and_drain_slots(std::array<std::shared_ptr<KcenonPoolSlot>, kMaxPools>& remaining) noexcept {
    for (auto& slot : remaining) {
        if (!slot) continue;
        slot->closed.store(true, std::memory_order_release);
        slot->cancel_token.cancel();
    }
    for (auto& slot : remaining) {
        if (slot && slot->pool) slot->pool->stop(true);
    }
    for (auto& slot : remaining) {
        if (!slot) continue;
        {
            std::lock_guard<std::mutex> jlock(slot->jobs_mu);
            slot->futures.clear();
        }
        slot.reset();
    }
}

struct KcenonPoolRegistry {
    struct Inner {
        std::mutex mu;
        bool admission_closed = false;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<KcenonPoolSlot>, kMaxPools> table;
    };
    union Storage {
        Inner inner;
        Storage() : inner() {}
        ~Storage() {}
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
    } storage;

    std::mutex& mu() noexcept { return storage.inner.mu; }
    bool& admission_closed() noexcept { return storage.inner.admission_closed; }
    auto& table() noexcept { return storage.inner.table; }

    ~KcenonPoolRegistry() {
        salus::rt::exit_quiesce_registry().unregister_pool_quiesce(stop_all_pools_atexit);
        g_kcenon_pool_admission_closed.store(true, std::memory_order_release);
        if (g_kcenon_pool_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
        if (g_worker_binding != nullptr ||
            salus::rt::exit_quiesce_registry().is_any_pool_worker()) {
            // Worker-initiated std::exit (e.g., double panic on a pool worker):
            // admission/destroyed flags are published above, while stop() and Inner
            // destruction are skipped so ~thread_pool cannot self-join the exiting worker thread.
            return;
        }
        std::array<std::shared_ptr<KcenonPoolSlot>, kMaxPools> remaining{};
        {
            std::lock_guard<std::mutex> lock(storage.inner.mu);
            storage.inner.admission_closed = true;
            remaining = storage.inner.table.drain_locked();
        }
        stop_and_drain_slots(remaining);
        storage.inner.~Inner();
    }
};

KcenonPoolRegistry& registry() noexcept {
    static KcenonPoolRegistry state;
    return state;
}

bool is_kcenon_pool_worker() noexcept {
    return g_worker_binding != nullptr;
}

void stop_all_pools_atexit() noexcept {
    if (g_kcenon_pool_registry_destroyed.load(std::memory_order_acquire) ||
        g_worker_binding != nullptr ||
        salus::rt::exit_quiesce_registry().is_any_pool_worker()) {
        return;
    }
    g_kcenon_pool_admission_closed.store(true, std::memory_order_release);
    std::array<std::shared_ptr<KcenonPoolSlot>, kMaxPools> remaining{};
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu());
        reg.admission_closed() = true;
        remaining = reg.table().drain_locked();
    }
    stop_and_drain_slots(remaining);
}

std::shared_ptr<KcenonPoolSlot> lookup_slot(int32_t handle) noexcept {
    if (g_kcenon_pool_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu());
    return reg.table().get_locked(handle);
}

int32_t create_pool_impl(
    int32_t workers,
    std::vector<std::vector<kcenon::thread::job_types>> orders,
    bool custom_order,
    std::array<bool, 3> eligible) noexcept {
    if (g_kcenon_pool_registry_destroyed.load(std::memory_order_acquire) ||
        g_kcenon_pool_admission_closed.load(std::memory_order_acquire)) {
        return SALUS_RT_ERR_CLOSED;
    }
    try {
        (void)cancelled_job_exception();
        auto slot = std::make_shared<KcenonPoolSlot>();
        slot->queue = std::make_shared<SalusPrioritizedQueue>(custom_order, eligible, slot->claims);
        slot->pool = std::make_shared<kcenon::thread::thread_pool>("salus_rt_pool", slot->queue);
        for (int32_t i = 0; i < workers; ++i) {
            auto worker = std::make_unique<SalusPriorityWorker>(
                static_cast<std::uint32_t>(i),
                std::move(orders[static_cast<std::size_t>(i)]),
                custom_order,
                slot.get());
            auto add_res = slot->pool->enqueue(std::move(worker));
            if (add_res.is_err()) return SALUS_RT_ERR_PANIC;
        }
        auto start_res = slot->pool->start();
        if (start_res.is_err()) return SALUS_RT_ERR_PANIC;

        auto& reg = registry();
        int32_t handle = 0;
        {
            std::lock_guard<std::mutex> lock(reg.mu());
            if (reg.admission_closed()) {
                handle = SALUS_RT_ERR_CLOSED;
            } else {
                handle = reg.table().alloc_locked(std::move(slot), SALUS_RT_ERR_FULL);
            }
        }
        if (handle <= 0) {
            if (slot) {
                slot->closed.store(true, std::memory_order_release);
                slot->cancel_token.cancel();
                if (slot->pool) slot->pool->stop(true);
            }
            return handle;
        }
        static std::once_flag s_pool_atexit_once;
        std::call_once(s_pool_atexit_once, []() noexcept {
            salus::rt::exit_quiesce_registry().register_worker_check(is_kcenon_pool_worker);
            salus::rt::exit_quiesce_registry().register_pool_quiesce(stop_all_pools_atexit);
            (void)std::atexit(stop_all_pools_atexit);
        });
        return handle;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

template <typename InvokeFn>
int32_t submit_impl(
    int32_t handle,
    int32_t priority,
    InvokeFn invoke_fn,
    int64_t* out_job_id) noexcept {
    if (!out_job_id || !valid_priority(priority)) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool || !slot->queue) return SALUS_RT_ERR_NOT_FOUND;
    if (!slot->queue->is_grade_eligible(priority)) return SALUS_RT_ERR_INVALID;
    if (slot->closed.load(std::memory_order_acquire)) return SALUS_RT_ERR_CLOSED;

    struct FutureEraseGuard {
        std::shared_ptr<KcenonPoolSlot> slot;
        int64_t job_id = 0;
        bool armed = false;
        ~FutureEraseGuard() noexcept {
            if (!armed || !slot) return;
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            slot->futures.erase(job_id);
        }
    };

    try {
        auto state = std::make_shared<JobState>();
        auto fut = state->promise.get_future();
        int64_t job_id = 0;
        FutureEraseGuard future_guard{slot, 0, false};
        {
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            if (slot->closed.load(std::memory_order_acquire)) return SALUS_RT_ERR_CLOSED;
            job_id = slot->next_job_id++;
            state->job_id = job_id;
            slot->futures.emplace(job_id, std::move(fut));
            future_guard.job_id = job_id;
            future_guard.armed = true;
        }

        const auto cancel_tok = slot->cancel_token;
        auto job = std::make_unique<SalusPrioritizedJob>(
            [slot, state, cancel_tok, invoke_fn]() -> kcenon::common::VoidResult {
                ActiveScope active_guard(*slot);
                if (cancel_tok.is_cancelled()) {
                    state->abandon_noalloc();
                    return kcenon::common::ok();
                }
                try {
                    const int32_t value = invoke_fn(state->worker_index, state->claim_order);
                    if (!state->settled.exchange(true, std::memory_order_acq_rel)) {
                        state->promise.set_value(value);
                    }
                } catch (...) {
                    if (!state->settled.exchange(true, std::memory_order_acq_rel)) {
                        state->promise.set_exception(std::current_exception());
                    }
                }
                return kcenon::common::ok();
            },
            job_id,
            to_kcenon_job_type(priority),
            state);

        auto enqueue_res = slot->pool->enqueue(std::move(job));
        if (enqueue_res.is_err()) {
            const int code = enqueue_res.error().code;
            if (code == static_cast<int>(kcenon::thread::error_code::queue_stopped)) return SALUS_RT_ERR_CLOSED;
            if (code == static_cast<int>(kcenon::thread::error_code::invalid_argument)) return SALUS_RT_ERR_INVALID;
            return SALUS_RT_ERR_FULL;
        }
        future_guard.armed = false;
        *out_job_id = job_id;
        return SALUS_RT_OK;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

int32_t compute_mix_i32(int32_t payload, int32_t work_iters) noexcept {
    std::uint32_t acc = static_cast<std::uint32_t>(payload) ^ 0x811c9dc5u;
    for (int32_t i = 0; i < work_iters; ++i) {
        acc ^= static_cast<std::uint32_t>(i) + 0x9e3779b9u;
        acc *= 0x01000193u;
        acc ^= (acc >> 13);
    }
    return static_cast<int32_t>(acc & 0x7fffffffu);
}

} // namespace

extern "C" {

const char* salus_rt_pool_backend_name(void) {
    return "kcenon::thread";
}

int32_t salus_rt_pool_create(int32_t workers) {
    if (workers < 1 || workers > kMaxWorkers) return SALUS_RT_ERR_INVALID;
    try {
        std::vector<std::vector<kcenon::thread::job_types>> orders;
        orders.reserve(static_cast<std::size_t>(workers));
        for (int32_t i = 0; i < workers; ++i) {
            orders.push_back(kcenon::thread::get_all_job_types());
        }
        return create_pool_impl(workers, std::move(orders), false, {true, true, true});
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

int32_t salus_rt_pool_create_ordered(
    int32_t workers,
    const int32_t* worker_priorities,
    const int32_t* worker_counts) {
    if (workers < 1 || workers > kMaxWorkers || !worker_priorities || !worker_counts) {
        return SALUS_RT_ERR_INVALID;
    }
    try {
        std::vector<std::vector<kcenon::thread::job_types>> orders;
        orders.reserve(static_cast<std::size_t>(workers));
        std::array<bool, 3> eligible{false, false, false};
        std::size_t offset = 0;
        for (int32_t w = 0; w < workers; ++w) {
            const int32_t cnt = worker_counts[w];
            if (cnt < 1 || cnt > 3) return SALUS_RT_ERR_INVALID;
            std::vector<kcenon::thread::job_types> list;
            list.reserve(static_cast<std::size_t>(cnt));
            unsigned seen = 0;
            for (int32_t k = 0; k < cnt; ++k) {
                const int32_t g = worker_priorities[offset++];
                if (!valid_priority(g)) return SALUS_RT_ERR_INVALID;
                const unsigned bit = 1u << static_cast<unsigned>(g);
                if (seen & bit) return SALUS_RT_ERR_INVALID;
                seen |= bit;
                const auto kt = to_kcenon_job_type(g);
                eligible[static_cast<std::size_t>(kt)] = true;
                list.push_back(kt);
            }
            orders.push_back(std::move(list));
        }
        return create_pool_impl(workers, std::move(orders), true, eligible);
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

int32_t salus_rt_pool_submit(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_fn fn,
    void* ctx,
    int64_t* out_job_id) {
    if (!fn) return SALUS_RT_ERR_INVALID;
    return submit_impl(handle, priority, [fn, ctx](std::uint32_t, std::uint64_t) -> int32_t {
        return fn(ctx);
    }, out_job_id);
}

int32_t salus_rt_pool_submit_with_claim(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_claim_fn fn,
    void* ctx,
    int64_t* out_job_id) {
    if (!fn) return SALUS_RT_ERR_INVALID;
    return submit_impl(handle, priority, [fn, ctx](std::uint32_t worker, std::uint64_t order) -> int32_t {
        return fn(ctx, worker, order);
    }, out_job_id);
}

int32_t salus_rt_pool_wait(int32_t handle, int64_t job_id, int32_t* out_result) {
    if (!out_result || job_id <= 0) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_RT_ERR_NOT_FOUND;

    std::future<int32_t> fut;
    {
        std::lock_guard<std::mutex> lock(slot->jobs_mu);
        auto it = slot->futures.find(job_id);
        if (it == slot->futures.end()) return SALUS_RT_ERR_NOT_FOUND;
        fut = std::move(it->second);
        slot->futures.erase(it);
    }
    try {
        *out_result = fut.get();
        return SALUS_RT_OK;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

int32_t salus_rt_pool_cancel_job(int32_t handle, int64_t job_id) {
    if (job_id <= 0) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->queue) return SALUS_RT_ERR_NOT_FOUND;
    if (!slot->queue->cancel_job(job_id)) return SALUS_RT_ERR_NOT_FOUND;
    {
        std::lock_guard<std::mutex> lock(slot->jobs_mu);
        slot->futures.erase(job_id);
    }
    return SALUS_RT_OK;
}

int32_t salus_rt_pool_run_i32(
    int32_t handle,
    int32_t priority,
    int32_t payload,
    int32_t work_iters) {
    if (!valid_priority(priority) || work_iters < 0 || work_iters > kMaxWorkIters) {
        return SALUS_RT_ERR_INVALID;
    }
    static_assert(sizeof(std::uintptr_t) >= 8, "Salus requires 64-bit uintptr_t");
    const std::uintptr_t packed =
        static_cast<std::uintptr_t>(static_cast<std::uint32_t>(payload)) |
        (static_cast<std::uintptr_t>(static_cast<std::uint32_t>(work_iters)) << 32u);
    int64_t job_id = 0;
    const int32_t submit_rc = salus_rt_pool_submit(
        handle,
        priority,
        [](void* raw) -> int32_t {
            const auto v = reinterpret_cast<std::uintptr_t>(raw);
            const auto p = static_cast<int32_t>(static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
            const auto iters = static_cast<int32_t>(static_cast<std::uint32_t>(v >> 32u));
            return compute_mix_i32(p, iters);
        },
        reinterpret_cast<void*>(packed),
        &job_id);
    if (submit_rc != SALUS_RT_OK) return submit_rc;
    int32_t result = 0;
    const int32_t wait_rc = salus_rt_pool_wait(handle, job_id, &result);
    if (wait_rc != SALUS_RT_OK) return wait_rc;
    return result;
}

int32_t salus_rt_pool_cancel_pending(int32_t handle) {
    try {
        auto slot = lookup_slot(handle);
        if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
        slot->closed.store(true, std::memory_order_release);
        if (slot->queue) slot->queue->close_and_clear();
        return SALUS_RT_OK;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

int32_t salus_rt_pool_peak_active(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_RT_ERR_NOT_FOUND;
    return slot->peak_active.load(std::memory_order_relaxed);
}

int64_t salus_rt_pool_claims(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return static_cast<int64_t>(SALUS_RT_ERR_NOT_FOUND);
    return slot->claims.load(std::memory_order_relaxed);
}

int32_t salus_rt_pool_queued_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->queue) return SALUS_RT_ERR_NOT_FOUND;
    return slot->queue->queued_count();
}

int32_t salus_rt_pool_destroy(int32_t handle) {
    if (g_kcenon_pool_registry_destroyed.load(std::memory_order_acquire)) {
        return SALUS_RT_ERR_NOT_FOUND;
    }
    std::shared_ptr<KcenonPoolSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu());
        auto slot = reg.table().get_locked(handle);
        if (!slot) return SALUS_RT_ERR_NOT_FOUND;
        if (g_worker_binding != nullptr && g_worker_binding->owner == slot.get()) {
            return SALUS_RT_ERR_INVALID;
        }
        if (!reg.table().take_locked(handle, removed)) return SALUS_RT_ERR_NOT_FOUND;
    }
    if (removed) {
        removed->closed.store(true, std::memory_order_release);
        removed->cancel_token.cancel();
        if (removed->pool) removed->pool->stop(true);
        std::lock_guard<std::mutex> lock(removed->jobs_mu);
        removed->futures.clear();
    }
    return SALUS_RT_OK;
}

} // extern "C"

#endif /* SALUS_USE_KCENON_THREAD */
