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

#include "../abi/salus_rt_exec.h"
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

struct WorkerBinding {
    std::uint32_t worker_index = 0;
    std::vector<kcenon::thread::job_types> order;
    bool custom_order = false;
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

struct JobState {
    int64_t job_id = 0;
    std::promise<int32_t> promise;
    std::uint32_t worker_index = 0;
    std::uint64_t claim_order = 0;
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
            if (stop_.load()) {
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
            if (stop_.load()) {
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
        std::vector<std::unique_ptr<SalusPrioritizedJob>> discarded;
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            discarded.reserve(queued_count_locked());
            for (auto& lane : lanes_) {
                for (auto& item : lane) discarded.push_back(std::move(item));
                lane.clear();
            }
            condition_.notify_all();
        }
        discarded.clear();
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

    const bool custom_order_ = false;
    const std::array<bool, 3> eligible_{true, true, true};
    std::atomic<int64_t>& claims_counter_;
    std::array<std::deque<std::unique_ptr<SalusPrioritizedJob>>, 3> lanes_;
    std::uint64_t next_seq_ = 0;
    std::uint64_t dispatches_ = 0;
};

class SalusPriorityWorker final : public kcenon::thread::thread_worker {
public:
    SalusPriorityWorker(std::uint32_t index, std::vector<kcenon::thread::job_types> order, bool custom_order)
        : thread_worker(true), binding_{index, std::move(order), custom_order} {}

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

struct KcenonPoolRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<KcenonPoolSlot>, kMaxPools> table;
};

KcenonPoolRegistry& registry() noexcept {
    static auto* const state = new KcenonPoolRegistry();
    return *state;
}

std::shared_ptr<KcenonPoolSlot> lookup_slot(int32_t handle) noexcept {
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

int32_t create_pool_impl(
    int32_t workers,
    std::vector<std::vector<kcenon::thread::job_types>> orders,
    bool custom_order,
    std::array<bool, 3> eligible) noexcept {
    try {
        auto slot = std::make_shared<KcenonPoolSlot>();
        slot->queue = std::make_shared<SalusPrioritizedQueue>(custom_order, eligible, slot->claims);
        slot->pool = std::make_shared<kcenon::thread::thread_pool>("salus_rt_pool", slot->queue);
        for (int32_t i = 0; i < workers; ++i) {
            auto worker = std::make_unique<SalusPriorityWorker>(
                static_cast<std::uint32_t>(i),
                std::move(orders[static_cast<std::size_t>(i)]),
                custom_order);
            auto add_res = slot->pool->enqueue(std::move(worker));
            if (add_res.is_err()) return SALUS_RT_ERR_PANIC;
        }
        auto start_res = slot->pool->start();
        if (start_res.is_err()) return SALUS_RT_ERR_PANIC;

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.table.alloc_locked(std::move(slot), SALUS_RT_ERR_FULL);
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

    try {
        auto state = std::make_shared<JobState>();
        auto fut = state->promise.get_future();
        int64_t job_id = 0;
        {
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            if (slot->closed.load(std::memory_order_acquire)) return SALUS_RT_ERR_CLOSED;
            job_id = slot->next_job_id++;
            state->job_id = job_id;
            slot->futures.emplace(job_id, std::move(fut));
        }

        const auto cancel_tok = slot->cancel_token;
        auto job = std::make_unique<SalusPrioritizedJob>(
            [slot, state, cancel_tok, invoke_fn]() -> kcenon::common::VoidResult {
                ActiveScope active_guard(*slot);
                if (cancel_tok.is_cancelled()) {
                    try {
                        throw std::runtime_error("salus pool job cancelled");
                    } catch (...) {
                        state->promise.set_exception(std::current_exception());
                    }
                    return kcenon::common::ok();
                }
                try {
                    const int32_t value = invoke_fn(state->worker_index, state->claim_order);
                    state->promise.set_value(value);
                } catch (...) {
                    state->promise.set_exception(std::current_exception());
                }
                return kcenon::common::ok();
            },
            job_id,
            to_kcenon_job_type(priority),
            state);

        auto enqueue_res = slot->pool->enqueue(std::move(job));
        if (enqueue_res.is_err()) {
            {
                std::lock_guard<std::mutex> lock(slot->jobs_mu);
                slot->futures.erase(job_id);
            }
            const int code = enqueue_res.error().code;
            if (code == static_cast<int>(kcenon::thread::error_code::queue_stopped)) return SALUS_RT_ERR_CLOSED;
            if (code == static_cast<int>(kcenon::thread::error_code::invalid_argument)) return SALUS_RT_ERR_INVALID;
            return SALUS_RT_ERR_FULL;
        }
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
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    slot->closed.store(true, std::memory_order_release);
    slot->cancel_token.cancel();
    slot->pool->stop(true);
    return SALUS_RT_OK;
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
    std::shared_ptr<KcenonPoolSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_RT_ERR_NOT_FOUND;
    }
    if (removed && removed->pool) {
        removed->closed.store(true, std::memory_order_release);
        removed->cancel_token.cancel();
        removed->pool->stop(true);
    }
    return SALUS_RT_OK;
}

} // extern "C"

namespace {

constexpr std::size_t kMaxExecSlots = 64;
constexpr std::int32_t kMaxExecWorkers = 64;
constexpr std::size_t kMaxExecQueued = 65536;

thread_local std::int32_t g_exec_worker_idx = -1;

enum class ExecTaskState : std::uint8_t {
    Idle = 0,
    Queued = 1,
    Polling = 2,
    Notified = 3,
    Done = 4,
};

struct KcenonExecSlot;
struct KcenonExecTask;

} // namespace

struct salus_rt_waker {
    std::weak_ptr<KcenonExecTask> task;
    std::weak_ptr<KcenonExecSlot> slot;
};

namespace {

struct KcenonExecTask {
    std::uint64_t id = 0;
    salus_rt_poll_fn poll = nullptr;
    salus_rt_drop_fn drop = nullptr;
    void* frame = nullptr;
    bool is_send = false;
    std::atomic<std::uint8_t> state{static_cast<std::uint8_t>(ExecTaskState::Queued)};
    salus_rt_waker inline_waker{};

    ~KcenonExecTask() {
        const auto prev = state.exchange(static_cast<std::uint8_t>(ExecTaskState::Done), std::memory_order_acq_rel);
        if (prev != static_cast<std::uint8_t>(ExecTaskState::Done) && drop) {
            drop(frame);
        }
        drop = nullptr;
        frame = nullptr;
    }
};

class SalusExecWorkStealingQueue final : public kcenon::thread::job_queue {
public:
    explicit SalusExecWorkStealingQueue(std::size_t workers)
        : job_queue(std::optional<std::size_t>(kMaxExecQueued)),
          deques_(workers) {
        steal_cfg_.enabled = workers > 1;
        steal_cfg_.policy = kcenon::thread::enhanced_steal_policy::adaptive;
        steal_cfg_.max_steal_attempts = workers;
    }

    auto enqueue(std::unique_ptr<kcenon::thread::job>&& value) -> kcenon::common::VoidResult override {
        if (stop_.load(std::memory_order_acquire)) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        if (!value) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::invalid_argument),
                "cannot enqueue null job",
                "thread_system"};
        }
        const std::int32_t widx = g_exec_worker_idx;
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            if (stop_.load(std::memory_order_acquire)) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_stopped),
                    "Job queue is stopped",
                    "thread_system"};
            }
            if (queued_locked() >= kMaxExecQueued) {
                return kcenon::common::error_info{
                    static_cast<int>(kcenon::thread::error_code::queue_full),
                    "Exec queue is full",
                    "thread_system"};
            }
            if (widx >= 0 && static_cast<std::size_t>(widx) < deques_.size()) {
                deques_[static_cast<std::size_t>(widx)].push_front(std::move(value));
            } else if (!deques_.empty()) {
                const std::size_t dst = rr_++ % deques_.size();
                deques_[dst].push_back(std::move(value));
            } else {
                global_.push_back(std::move(value));
            }
        }
        condition_.notify_one();
        return kcenon::common::ok();
    }

    auto dequeue(void) -> kcenon::common::Result<std::unique_ptr<kcenon::thread::job>> override {
        const std::int32_t widx = g_exec_worker_idx;
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [&]() {
            return stop_.load(std::memory_order_acquire) || has_any_locked();
        });
        if (stop_.load(std::memory_order_acquire)) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        auto job_ptr = pop_for_locked(widx);
        if (!job_ptr) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_empty),
                "there are no jobs to dequeue",
                "thread_system"};
        }
        return job_ptr;
    }

    auto try_dequeue(void) -> kcenon::common::Result<std::unique_ptr<kcenon::thread::job>> override {
        if (stop_.load(std::memory_order_acquire)) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        const std::int32_t widx = g_exec_worker_idx;
        std::scoped_lock<std::mutex> lock(mutex_);
        if (stop_.load(std::memory_order_acquire)) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_stopped),
                "Job queue is stopped",
                "thread_system"};
        }
        auto job_ptr = pop_for_locked(widx);
        if (!job_ptr) {
            return kcenon::common::error_info{
                static_cast<int>(kcenon::thread::error_code::queue_empty),
                "there are no jobs to dequeue",
                "thread_system"};
        }
        return job_ptr;
    }

    auto clear(void) -> void override {
        std::vector<std::unique_ptr<kcenon::thread::job>> discarded;
        {
            std::scoped_lock<std::mutex> lock(mutex_);
            for (auto& dq : deques_) {
                for (auto& item : dq) discarded.push_back(std::move(item));
                dq.clear();
            }
            for (auto& item : global_) discarded.push_back(std::move(item));
            global_.clear();
            condition_.notify_all();
        }
        discarded.clear();
    }

private:
    std::size_t queued_locked() const noexcept {
        std::size_t total = global_.size();
        for (const auto& dq : deques_) total += dq.size();
        return total;
    }

    bool has_any_locked() const noexcept {
        if (!global_.empty()) return true;
        for (const auto& dq : deques_) {
            if (!dq.empty()) return true;
        }
        return false;
    }

    std::unique_ptr<kcenon::thread::job> pop_for_locked(std::int32_t widx) noexcept {
        if (widx >= 0 && static_cast<std::size_t>(widx) < deques_.size()) {
            auto& own = deques_[static_cast<std::size_t>(widx)];
            if (!own.empty()) {
                auto j = std::move(own.front());
                own.pop_front();
                return j;
            }
        }
        if (!global_.empty()) {
            auto j = std::move(global_.front());
            global_.pop_front();
            return j;
        }
        const std::size_t n = deques_.size();
        if (n > 0) {
            const std::size_t start = (widx >= 0) ? static_cast<std::size_t>(widx) : 0u;
            const std::size_t limit = steal_cfg_.enabled ? n : 1u;
            for (std::size_t off = 1; off <= limit && off <= n; ++off) {
                const std::size_t victim = (start + off) % n;
                if (!deques_[victim].empty()) {
                    auto j = std::move(deques_[victim].back());
                    deques_[victim].pop_back();
                    return j;
                }
            }
        }
        return nullptr;
    }

    kcenon::thread::enhanced_work_stealing_config steal_cfg_{};
    std::vector<std::deque<std::unique_ptr<kcenon::thread::job>>> deques_;
    std::deque<std::unique_ptr<kcenon::thread::job>> global_;
    std::size_t rr_ = 0;
};

class SalusExecWorker final : public kcenon::thread::thread_worker {
public:
    explicit SalusExecWorker(std::int32_t index) : thread_worker(false), index_(index) {
        auto policy = kcenon::thread::worker_policy::default_policy();
        policy.scheduling = kcenon::thread::scheduling_policy::work_stealing;
        policy.enable_work_stealing = false; // Handled via CV-blocking SalusExecWorkStealingQueue::dequeue.
        set_policy(policy);
    }

protected:
    auto before_start(void) -> kcenon::common::VoidResult override {
        g_exec_worker_idx = index_;
        return kcenon::common::ok();
    }

    auto after_stop(void) -> kcenon::common::VoidResult override {
        g_exec_worker_idx = -1;
        return kcenon::common::ok();
    }

private:
    std::int32_t index_ = 0;
};

struct KcenonExecSlot : std::enable_shared_from_this<KcenonExecSlot> {
    std::int32_t handle_id = 0;
    std::int32_t worker_count = 0;
    std::atomic<bool> stopping{false};
    std::atomic<bool> has_panic{false};
    std::atomic<std::uint64_t> next_task_id{1};
    std::atomic<std::uint64_t> batch_completed{0};
    std::atomic<std::size_t> live_tasks{0};
    std::atomic<std::size_t> inflight_send{0};

    std::mutex local_mu;
    std::condition_variable local_cv;
    std::deque<std::shared_ptr<KcenonExecTask>> local_ready;

    std::shared_ptr<SalusExecWorkStealingQueue> queue;
    std::shared_ptr<kcenon::thread::thread_pool> pool;

    std::mutex track_mu;
    std::vector<std::shared_ptr<KcenonExecTask>> tracked_tasks;
    std::size_t track_compact_threshold = 1024;

    bool try_reserve_task() noexcept {
        std::size_t cur = live_tasks.load(std::memory_order_relaxed);
        while (cur < kMaxExecQueued) {
            if (live_tasks.compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    }

    void track(const std::shared_ptr<KcenonExecTask>& task) {
        std::lock_guard<std::mutex> lock(track_mu);
        tracked_tasks.push_back(task);
        if (tracked_tasks.size() >= track_compact_threshold) {
            tracked_tasks.erase(
                std::remove_if(tracked_tasks.begin(), tracked_tasks.end(),
                               [](const std::shared_ptr<KcenonExecTask>& t) {
                                   return t->state.load(std::memory_order_relaxed) ==
                                          static_cast<std::uint8_t>(ExecTaskState::Done);
                               }),
                tracked_tasks.end());
            track_compact_threshold = std::max<std::size_t>(1024, tracked_tasks.size() * 2);
        }
    }

    void push_local(std::shared_ptr<KcenonExecTask> task) {
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_ready.push_back(std::move(task));
        }
        local_cv.notify_all();
    }

    void finish_send_step() noexcept {
        if (inflight_send.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
    }

    void finish_task(KcenonExecTask& task, std::int32_t status) noexcept {
        const auto prev = task.state.exchange(static_cast<std::uint8_t>(ExecTaskState::Done), std::memory_order_acq_rel);
        if (prev == static_cast<std::uint8_t>(ExecTaskState::Done)) return;
        if (status == SALUS_RT_POLL_PANIC) {
            has_panic.store(true, std::memory_order_release);
        }
        if (auto drop = std::exchange(task.drop, nullptr)) {
            drop(std::exchange(task.frame, nullptr));
        }
        batch_completed.fetch_add(1, std::memory_order_relaxed);
        if (live_tasks.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
    }

    void poll_task(const std::shared_ptr<KcenonExecTask>& task) noexcept {
        std::uint8_t expected = static_cast<std::uint8_t>(ExecTaskState::Queued);
        if (!task->state.compare_exchange_strong(
                expected, static_cast<std::uint8_t>(ExecTaskState::Polling), std::memory_order_acq_rel)) {
            return;
        }
        salus_rt_poll_context cx{&task->inline_waker, task->id, handle_id};
        std::int32_t status = SALUS_RT_POLL_PANIC;
        try {
            status = task->poll(task->frame, &cx);
        } catch (...) {
            status = SALUS_RT_POLL_PANIC;
        }
        if (status != SALUS_RT_POLL_PENDING) {
            finish_task(*task, status);
            return;
        }
        expected = static_cast<std::uint8_t>(ExecTaskState::Polling);
        if (task->state.compare_exchange_strong(
                expected, static_cast<std::uint8_t>(ExecTaskState::Idle), std::memory_order_acq_rel)) {
            return;
        }
        if (expected == static_cast<std::uint8_t>(ExecTaskState::Notified) && !stopping.load(std::memory_order_acquire)) {
            std::uint8_t notif = static_cast<std::uint8_t>(ExecTaskState::Notified);
            if (task->state.compare_exchange_strong(
                    notif, static_cast<std::uint8_t>(ExecTaskState::Queued), std::memory_order_acq_rel)) {
                if (task->is_send) push_send(task);
                else push_local(task);
            }
        }
    }

    bool push_send(const std::shared_ptr<KcenonExecTask>& task) noexcept {
        if (worker_count <= 0 || !pool) {
            push_local(task);
            return true;
        }
        if (stopping.load(std::memory_order_acquire)) return false;
        inflight_send.fetch_add(1, std::memory_order_acq_rel);
        try {
            std::weak_ptr<KcenonExecSlot> weak_slot = weak_from_this();
            auto job = std::make_unique<kcenon::thread::callback_job>(
                [weak_slot, task]() -> kcenon::common::VoidResult {
                    if (auto self = weak_slot.lock()) {
                        self->poll_task(task);
                        self->finish_send_step();
                    }
                    return kcenon::common::ok();
                },
                "salus_exec_step");
            auto res = pool->enqueue(std::move(job));
            if (res.is_err()) {
                finish_send_step();
                return false;
            }
            return true;
        } catch (...) {
            finish_send_step();
            return false;
        }
    }

    void stop_and_cleanup() noexcept {
        stopping.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
        if (pool) {
            pool->stop(true);
        }
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_ready.clear();
        }
        if (queue) {
            queue->clear();
        }
        inflight_send.store(0, std::memory_order_release);
        std::vector<std::shared_ptr<KcenonExecTask>> remaining;
        {
            std::lock_guard<std::mutex> lock(track_mu);
            remaining.swap(tracked_tasks);
        }
        for (auto& t : remaining) {
            if (!t) continue;
            const auto prev = t->state.exchange(static_cast<std::uint8_t>(ExecTaskState::Done), std::memory_order_acq_rel);
            if (prev != static_cast<std::uint8_t>(ExecTaskState::Done)) {
                if (auto drop = std::exchange(t->drop, nullptr)) {
                    drop(std::exchange(t->frame, nullptr));
                }
                live_tasks.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
    }
};

struct KcenonExecRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<KcenonExecSlot>, kMaxExecSlots> table;
};

KcenonExecRegistry& exec_registry() noexcept {
    static auto* const state = new KcenonExecRegistry();
    return *state;
}

std::shared_ptr<KcenonExecSlot> lookup_exec(std::int32_t handle) noexcept {
    auto& reg = exec_registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

void wake_exec_task(const std::shared_ptr<KcenonExecTask>& task, const std::shared_ptr<KcenonExecSlot>& slot) noexcept {
    if (!task || !slot || slot->stopping.load(std::memory_order_acquire)) return;
    std::uint8_t cur = task->state.load(std::memory_order_acquire);
    for (;;) {
        if (cur == static_cast<std::uint8_t>(ExecTaskState::Queued) ||
            cur == static_cast<std::uint8_t>(ExecTaskState::Notified) ||
            cur == static_cast<std::uint8_t>(ExecTaskState::Done)) {
            return;
        }
        if (cur == static_cast<std::uint8_t>(ExecTaskState::Idle)) {
            if (task->state.compare_exchange_weak(
                    cur, static_cast<std::uint8_t>(ExecTaskState::Queued),
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                if (task->is_send) (void)slot->push_send(task);
                else slot->push_local(task);
                return;
            }
            continue;
        }
        if (cur == static_cast<std::uint8_t>(ExecTaskState::Polling)) {
            if (task->state.compare_exchange_weak(
                    cur, static_cast<std::uint8_t>(ExecTaskState::Notified),
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }
}

std::int32_t spawn_exec_impl(
    std::int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    bool is_send,
    std::uint64_t* out_task_id) noexcept {
    if (!poll) return SALUS_RT_EXEC_ERR_INVALID;
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    if (slot->stopping.load(std::memory_order_acquire)) return SALUS_RT_EXEC_ERR_CLOSED;
    if (!slot->try_reserve_task()) return SALUS_RT_EXEC_ERR_FULL;

    try {
        auto task = std::make_shared<KcenonExecTask>();
        task->id = slot->next_task_id.fetch_add(1, std::memory_order_relaxed);
        task->poll = poll;
        task->drop = drop;
        task->frame = frame;
        task->is_send = is_send;
        task->inline_waker.task = task;
        task->inline_waker.slot = slot;
        slot->track(task);
        if (out_task_id) *out_task_id = task->id;
        if (is_send) {
            if (!slot->push_send(task)) {
                task->drop = nullptr;
                task->frame = nullptr;
                task->state.store(static_cast<std::uint8_t>(ExecTaskState::Done), std::memory_order_release);
                slot->live_tasks.fetch_sub(1, std::memory_order_acq_rel);
                return slot->stopping.load(std::memory_order_acquire) ? SALUS_RT_EXEC_ERR_CLOSED : SALUS_RT_EXEC_ERR_FULL;
            }
        } else {
            slot->push_local(std::move(task));
        }
        return SALUS_RT_EXEC_OK;
    } catch (...) {
        slot->live_tasks.fetch_sub(1, std::memory_order_acq_rel);
        return SALUS_RT_EXEC_ERR_PANIC;
    }
}

} // namespace

extern "C" {

const char* salus_rt_exec_backend_name(void) {
    return "kcenon::thread";
}

int32_t salus_rt_exec_create(int32_t workers) {
    if (workers < 0 || workers > kMaxExecWorkers) return SALUS_RT_EXEC_ERR_INVALID;
    try {
        auto slot = std::make_shared<KcenonExecSlot>();
        slot->worker_count = workers;
        if (workers > 0) {
            slot->queue = std::make_shared<SalusExecWorkStealingQueue>(static_cast<std::size_t>(workers));
            slot->pool = std::make_shared<kcenon::thread::thread_pool>("salus_rt_exec", slot->queue);
            for (std::int32_t i = 0; i < workers; ++i) {
                auto add_res = slot->pool->enqueue(std::make_unique<SalusExecWorker>(i));
                if (add_res.is_err()) return SALUS_RT_EXEC_ERR_PANIC;
            }
            auto start_res = slot->pool->start();
            if (start_res.is_err()) return SALUS_RT_EXEC_ERR_PANIC;
        }
        std::int32_t handle = SALUS_RT_EXEC_ERR_FULL;
        {
            auto& reg = exec_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            handle = reg.table.alloc_locked(std::shared_ptr<KcenonExecSlot>(slot), SALUS_RT_EXEC_ERR_FULL);
        }
        if (handle < 1) {
            slot->stop_and_cleanup();
            return handle;
        }
        slot->handle_id = handle;
        return handle;
    } catch (...) {
        return SALUS_RT_EXEC_ERR_PANIC;
    }
}

int32_t salus_rt_exec_spawn_local(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id) {
    return spawn_exec_impl(handle, poll, drop, frame, false, out_task_id);
}

int32_t salus_rt_exec_spawn_send(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id) {
    return spawn_exec_impl(handle, poll, drop, frame, true, out_task_id);
}

void salus_rt_waker_wake(salus_rt_waker* waker) {
    if (!waker) return;
    auto task = waker->task.lock();
    auto slot = waker->slot.lock();
    wake_exec_task(task, slot);
}

salus_rt_waker* salus_rt_waker_clone(const salus_rt_waker* waker) {
    if (!waker) return nullptr;
    return new (std::nothrow) salus_rt_waker{*waker};
}

void salus_rt_waker_drop(salus_rt_waker* waker) {
    delete waker;
}

int32_t salus_rt_exec_run_until_idle(int32_t handle, uint64_t* out_completed) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;

    for (;;) {
        std::shared_ptr<KcenonExecTask> next;
        {
            std::unique_lock<std::mutex> lock(slot->local_mu);
            if (!slot->local_ready.empty()) {
                next = std::move(slot->local_ready.front());
                slot->local_ready.pop_front();
            } else {
                if (slot->stopping.load(std::memory_order_acquire)) break;
                if (slot->inflight_send.load(std::memory_order_acquire) == 0) break;
                slot->local_cv.wait(lock, [&]() {
                    return slot->stopping.load(std::memory_order_acquire) ||
                           !slot->local_ready.empty() ||
                           slot->inflight_send.load(std::memory_order_acquire) == 0;
                });
                continue;
            }
        }
        if (next) {
            slot->poll_task(next);
        }
    }

    if (out_completed) {
        *out_completed = slot->batch_completed.exchange(0, std::memory_order_acq_rel);
    }
    return slot->has_panic.exchange(false, std::memory_order_acq_rel) ? SALUS_RT_EXEC_ERR_PANIC : SALUS_RT_EXEC_OK;
}

int32_t salus_rt_exec_worker_count(int32_t handle) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    return slot->worker_count;
}

int32_t salus_rt_exec_live_tasks(int32_t handle) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    return static_cast<int32_t>(slot->live_tasks.load(std::memory_order_acquire));
}

int32_t salus_rt_exec_destroy(int32_t handle) {
    std::shared_ptr<KcenonExecSlot> removed;
    {
        auto& reg = exec_registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    }
    if (removed) {
        removed->stop_and_cleanup();
    }
    return SALUS_RT_EXEC_OK;
}

} // extern "C"

#else

extern "C" {

const char* salus_rt_exec_backend_name(void) {
    return "kcenon::thread-stub";
}

int32_t salus_rt_exec_create(int32_t) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

int32_t salus_rt_exec_spawn_local(int32_t, salus_rt_poll_fn, salus_rt_drop_fn, void*, uint64_t*) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

int32_t salus_rt_exec_spawn_send(int32_t, salus_rt_poll_fn, salus_rt_drop_fn, void*, uint64_t*) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

void salus_rt_waker_wake(salus_rt_waker*) {}
salus_rt_waker* salus_rt_waker_clone(const salus_rt_waker*) { return nullptr; }
void salus_rt_waker_drop(salus_rt_waker*) {}

int32_t salus_rt_exec_run_until_idle(int32_t, uint64_t*) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

int32_t salus_rt_exec_worker_count(int32_t) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

int32_t salus_rt_exec_live_tasks(int32_t) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

int32_t salus_rt_exec_destroy(int32_t) {
    return SALUS_RT_EXEC_ERR_NOT_FOUND;
}

} // extern "C"

#endif /* SALUS_USE_KCENON_THREAD */
