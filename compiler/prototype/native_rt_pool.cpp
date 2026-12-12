#include "../../runtime/abi/salus_rt_pool.h"
#include "cpu_job_pool.hpp"

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kMaxPools = 64;
constexpr int32_t kMaxWorkIters = 1000000;

struct PoolSlot {
    std::unique_ptr<salus::coop::CpuJobPool> pool;
    std::mutex jobs_mu;
    std::unordered_map<int64_t, std::future<int>> futures;
    int64_t next_job_id = 1;
};

struct PoolRegistry {
    std::mutex mu;
    std::vector<std::shared_ptr<PoolSlot>> slots{kMaxPools};
};

PoolRegistry& registry() noexcept {
    static auto* const state = new PoolRegistry();
    return *state;
}

std::shared_ptr<PoolSlot> lookup_slot(int32_t handle) noexcept {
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

salus::JobPriority to_job_priority(int32_t priority) noexcept {
    if (priority == SALUS_RT_PRIO_HIGH) return salus::JobPriority::High;
    if (priority == SALUS_RT_PRIO_LOW) return salus::JobPriority::Low;
    return salus::JobPriority::Normal;
}

salus::WorkerPriorities make_default_priorities(unsigned workers) {
    salus::WorkerPriorities prefs;
    prefs.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) {
        prefs.push_back({
            salus::JobPriority::High,
            salus::JobPriority::Normal,
            salus::JobPriority::Low,
        });
    }
    return prefs;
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

#if defined(__clang__) || defined(__GNUC__)
#define SALUS_RT_WEAK __attribute__((weak))
#else
#define SALUS_RT_WEAK
#endif

extern "C" {

SALUS_RT_WEAK const char* salus_rt_pool_backend_name(void) {
    return "standalone";
}

SALUS_RT_WEAK int32_t salus_rt_pool_create(int32_t workers) {
    if (workers < 1 || workers > static_cast<int32_t>(salus::coop::CpuJobPool::max_workers)) {
        return SALUS_RT_ERR_INVALID;
    }
    try {
        auto slot = std::make_shared<PoolSlot>();
        const auto count = static_cast<unsigned>(workers);
        slot->pool = std::make_unique<salus::coop::CpuJobPool>(count, make_default_priorities(count));
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                reg.slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_RT_ERR_FULL;
    } catch (const std::invalid_argument&) {
        return SALUS_RT_ERR_INVALID;
    } catch (const std::length_error&) {
        return SALUS_RT_ERR_FULL;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

SALUS_RT_WEAK int32_t salus_rt_pool_submit(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_fn fn,
    void* ctx,
    int64_t* out_job_id) {
    if (!fn || !out_job_id || !valid_priority(priority)) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;

    try {
        int64_t job_id = 0;
        {
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            job_id = slot->next_job_id++;
        }
        std::vector<salus::coop::CpuJobPool::Job> batch;
        batch.push_back(salus::coop::CpuJobPool::Job{
            static_cast<std::uint64_t>(job_id),
            to_job_priority(priority),
            [fn, ctx](salus::coop::CpuJobPool::Claim) -> int {
                return static_cast<int>(fn(ctx));
            },
        });
        auto futures = slot->pool->submit_prioritized(0, std::move(batch));
        if (futures.empty()) return SALUS_RT_ERR_PANIC;
        {
            std::lock_guard<std::mutex> lock(slot->jobs_mu);
            slot->futures.emplace(job_id, std::move(futures.front()));
        }
        *out_job_id = job_id;
        return SALUS_RT_OK;
    } catch (const std::invalid_argument&) {
        return SALUS_RT_ERR_INVALID;
    } catch (const std::length_error&) {
        return SALUS_RT_ERR_FULL;
    } catch (const std::logic_error&) {
        return SALUS_RT_ERR_CLOSED;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

SALUS_RT_WEAK int32_t salus_rt_pool_wait(int32_t handle, int64_t job_id, int32_t* out_result) {
    if (!out_result || job_id <= 0) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_RT_ERR_NOT_FOUND;

    std::future<int> fut;
    {
        std::lock_guard<std::mutex> lock(slot->jobs_mu);
        auto it = slot->futures.find(job_id);
        if (it == slot->futures.end()) return SALUS_RT_ERR_NOT_FOUND;
        fut = std::move(it->second);
        slot->futures.erase(it);
    }
    try {
        *out_result = static_cast<int32_t>(fut.get());
        return SALUS_RT_OK;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

SALUS_RT_WEAK int32_t salus_rt_pool_run_i32(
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
    auto* args = new ComputeArgs{payload, work_iters};
    int64_t job_id = 0;
    const int32_t submit_rc = salus_rt_pool_submit(
        handle,
        priority,
        [](void* raw) -> int32_t {
            std::unique_ptr<ComputeArgs> a(static_cast<ComputeArgs*>(raw));
            return compute_mix_i32(a->payload, a->work_iters);
        },
        args,
        &job_id);
    if (submit_rc != SALUS_RT_OK) {
        delete args;
        return submit_rc;
    }
    int32_t result = 0;
    const int32_t wait_rc = salus_rt_pool_wait(handle, job_id, &result);
    if (wait_rc != SALUS_RT_OK) return wait_rc;
    return result;
}

SALUS_RT_WEAK int32_t salus_rt_pool_cancel_pending(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    slot->pool->cancel_pending();
    return SALUS_RT_OK;
}

SALUS_RT_WEAK int32_t salus_rt_pool_peak_active(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    return static_cast<int32_t>(slot->pool->peak_active());
}

SALUS_RT_WEAK int64_t salus_rt_pool_claims(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return static_cast<int64_t>(SALUS_RT_ERR_NOT_FOUND);
    return static_cast<int64_t>(slot->pool->claims());
}

SALUS_RT_WEAK int32_t salus_rt_pool_destroy(int32_t handle) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxPools) {
        return SALUS_RT_ERR_NOT_FOUND;
    }
    std::shared_ptr<PoolSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        const auto idx = static_cast<std::size_t>(handle - 1);
        if (!reg.slots[idx]) return SALUS_RT_ERR_NOT_FOUND;
        removed = std::move(reg.slots[idx]);
    }
    if (removed && removed->pool) removed->pool->cancel_pending();
    return SALUS_RT_OK;
}

} // extern "C"
