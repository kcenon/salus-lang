/* Opt-in kcenon::thread backend for runtime/abi/salus_rt_pool.h.
 *
 * Build with:
 *   clang++ -std=c++20 -DSALUS_USE_KCENON_THREAD=1 \
 *     -I<KCENON_THREAD_DIR>/include -Iruntime/abi \
 *     -c runtime/adapters/kcenon_thread_pool.cpp
 *
 * Link alongside libthread_system.a (replacing native_rt_pool.o) when building
 * native production binaries that opt into the kcenon::thread worker pool.
 */

#include "../abi/salus_rt_pool.h"

#if defined(SALUS_USE_KCENON_THREAD) && SALUS_USE_KCENON_THREAD

#include <kcenon/thread/thread_pool.h>

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kMaxPools = 64;
constexpr int32_t kMaxWorkers = 64;
constexpr int32_t kMaxInFlight = 4096;
constexpr int32_t kMaxWorkIters = 1000000;

struct KcenonPoolSlot {
    std::shared_ptr<kcenon::thread::thread_pool> pool;
    std::mutex jobs_mu;
    std::unordered_map<int64_t, std::future<int32_t>> futures;
    int64_t next_job_id = 1;
    std::atomic<bool> closed{false};
    std::atomic<int32_t> active{0};
    std::atomic<int32_t> peak_active{0};
    std::atomic<int32_t> in_flight{0};
    std::atomic<int64_t> claims{0};
};

struct KcenonPoolRegistry {
    std::mutex mu;
    std::vector<std::shared_ptr<KcenonPoolSlot>> slots{kMaxPools};
};

KcenonPoolRegistry& registry() noexcept {
    static auto* const state = new KcenonPoolRegistry();
    return *state;
}

std::shared_ptr<KcenonPoolSlot> lookup_slot(int32_t handle) noexcept {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxPools) return nullptr;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.slots[static_cast<std::size_t>(handle - 1)];
}

bool valid_priority(int32_t priority) noexcept {
    return priority == SALUS_RT_PRIO_HIGH ||
           priority == SALUS_RT_PRIO_NORMAL ||
           priority == SALUS_RT_PRIO_LOW;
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

void record_active_enter(KcenonPoolSlot& slot) noexcept {
    const int32_t cur = slot.active.fetch_add(1, std::memory_order_relaxed) + 1;
    int32_t prev = slot.peak_active.load(std::memory_order_relaxed);
    while (cur > prev && !slot.peak_active.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {}
    slot.claims.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

extern "C" {

const char* salus_rt_pool_backend_name(void) {
    return "kcenon::thread";
}

int32_t salus_rt_pool_create(int32_t workers) {
    if (workers < 1 || workers > kMaxWorkers) return SALUS_RT_ERR_INVALID;
    try {
        auto slot = std::make_shared<KcenonPoolSlot>();
        slot->pool = std::make_shared<kcenon::thread::thread_pool>("salus_rt_pool");
        for (int32_t i = 0; i < workers; ++i) {
            auto worker = std::make_unique<kcenon::thread::thread_worker>();
            auto add_res = slot->pool->enqueue(std::move(worker));
            if (add_res.is_err()) return SALUS_RT_ERR_PANIC;
        }
        auto start_res = slot->pool->start();
        if (start_res.is_err()) return SALUS_RT_ERR_PANIC;

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                reg.slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_RT_ERR_FULL;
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
    if (!fn || !out_job_id || !valid_priority(priority)) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    if (slot->closed.load(std::memory_order_acquire)) return SALUS_RT_ERR_CLOSED;

    if (slot->in_flight.fetch_add(1, std::memory_order_acq_rel) >= kMaxInFlight) {
        slot->in_flight.fetch_sub(1, std::memory_order_release);
        return SALUS_RT_ERR_FULL;
    }

    try {
        auto promise = std::make_shared<std::promise<int32_t>>();
        auto fut = promise->get_future();
        int64_t job_id = 0;
        {
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            if (slot->closed.load(std::memory_order_acquire)) {
                slot->in_flight.fetch_sub(1, std::memory_order_release);
                return SALUS_RT_ERR_CLOSED;
            }
            job_id = slot->next_job_id++;
            slot->futures.emplace(job_id, std::move(fut));
        }

        auto job = std::make_unique<kcenon::thread::callback_job>(
            [slot, promise, fn, ctx]() -> kcenon::common::VoidResult {
                record_active_enter(*slot);
                try {
                    const int32_t value = fn(ctx);
                    promise->set_value(value);
                } catch (...) {
                    promise->set_exception(std::current_exception());
                }
                slot->active.fetch_sub(1, std::memory_order_relaxed);
                slot->in_flight.fetch_sub(1, std::memory_order_release);
                return kcenon::common::ok();
            });
        auto enqueue_res = slot->pool->enqueue(std::move(job));
        if (enqueue_res.is_err()) {
            slot->in_flight.fetch_sub(1, std::memory_order_release);
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            slot->futures.erase(job_id);
            return SALUS_RT_ERR_FULL;
        }
        *out_job_id = job_id;
        return SALUS_RT_OK;
    } catch (...) {
        slot->in_flight.fetch_sub(1, std::memory_order_release);
        return SALUS_RT_ERR_PANIC;
    }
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

int32_t salus_rt_pool_run_i32(
    int32_t handle,
    int32_t priority,
    int32_t payload,
    int32_t work_iters) {
    if (!valid_priority(priority) || work_iters < 0 || work_iters > kMaxWorkIters) {
        return SALUS_RT_ERR_INVALID;
    }
    struct ComputeArgs {
        int32_t payload;
        int32_t work_iters;
    };
    ComputeArgs args{payload, work_iters};
    int64_t job_id = 0;
    const int32_t submit_rc = salus_rt_pool_submit(
        handle,
        priority,
        [](void* raw) -> int32_t {
            const auto* a = static_cast<const ComputeArgs*>(raw);
            return compute_mix_i32(a->payload, a->work_iters);
        },
        &args,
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

int32_t salus_rt_pool_destroy(int32_t handle) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxPools) {
        return SALUS_RT_ERR_NOT_FOUND;
    }
    std::shared_ptr<KcenonPoolSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        const auto idx = static_cast<std::size_t>(handle - 1);
        if (!reg.slots[idx]) return SALUS_RT_ERR_NOT_FOUND;
        removed = std::move(reg.slots[idx]);
    }
    if (removed && removed->pool) {
        removed->closed.store(true, std::memory_order_release);
        removed->pool->stop(true);
    }
    return SALUS_RT_OK;
}

} // extern "C"

#endif /* SALUS_USE_KCENON_THREAD */
