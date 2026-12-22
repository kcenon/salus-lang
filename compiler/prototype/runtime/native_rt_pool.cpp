#include "../../../runtime/abi/salus_rt_pool.h"
#include "../../../runtime/abi/salus_rt_handle_table.hpp"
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
    salus::rt::GenSlotTable<std::shared_ptr<PoolSlot>, kMaxPools> table;

    ~PoolRegistry() {
        std::vector<std::shared_ptr<PoolSlot>> remaining;
        {
            std::lock_guard<std::mutex> lock(mu);
            remaining = table.drain_locked();
        }
        for (auto& slot : remaining) {
            if (slot && slot->pool) {
                slot->pool->cancel_pending();
                slot->pool.reset();
            }
        }
    }
};

PoolRegistry& registry() noexcept {
    static PoolRegistry state;
    return state;
}

std::shared_ptr<PoolSlot> lookup_slot(int32_t handle) noexcept {
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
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

template <typename Callback>
int32_t submit_impl(int32_t handle, int32_t priority, Callback make_body, int64_t* out_job_id) noexcept {
    if (!out_job_id || !valid_priority(priority)) return SALUS_RT_ERR_INVALID;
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
            make_body(),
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
        slot->pool = std::make_unique<salus::coop::CpuJobPool>(count, make_default_priorities(count), true);
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.table.alloc_locked(std::move(slot), SALUS_RT_ERR_FULL);
    } catch (const std::invalid_argument&) {
        return SALUS_RT_ERR_INVALID;
    } catch (const std::length_error&) {
        return SALUS_RT_ERR_FULL;
    } catch (...) {
        return SALUS_RT_ERR_PANIC;
    }
}

SALUS_RT_WEAK int32_t salus_rt_pool_create_ordered(
    int32_t workers,
    const int32_t* worker_priorities,
    const int32_t* worker_counts) {
    if (workers < 1 || workers > static_cast<int32_t>(salus::coop::CpuJobPool::max_workers) ||
        !worker_priorities || !worker_counts) {
        return SALUS_RT_ERR_INVALID;
    }
    try {
        salus::WorkerPriorities prefs;
        prefs.reserve(static_cast<std::size_t>(workers));
        std::size_t offset = 0;
        for (int32_t w = 0; w < workers; ++w) {
            const int32_t cnt = worker_counts[w];
            if (cnt < 1 || cnt > 3) return SALUS_RT_ERR_INVALID;
            std::vector<salus::JobPriority> list;
            list.reserve(static_cast<std::size_t>(cnt));
            unsigned seen = 0;
            for (int32_t k = 0; k < cnt; ++k) {
                const int32_t g = worker_priorities[offset++];
                if (!valid_priority(g)) return SALUS_RT_ERR_INVALID;
                const unsigned bit = 1u << static_cast<unsigned>(g);
                if (seen & bit) return SALUS_RT_ERR_INVALID;
                seen |= bit;
                list.push_back(to_job_priority(g));
            }
            prefs.push_back(std::move(list));
        }
        auto slot = std::make_shared<PoolSlot>();
        slot->pool = std::make_unique<salus::coop::CpuJobPool>(static_cast<unsigned>(workers), std::move(prefs), false);
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.table.alloc_locked(std::move(slot), SALUS_RT_ERR_FULL);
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
    if (!fn) return SALUS_RT_ERR_INVALID;
    return submit_impl(handle, priority, [&]() {
        return [fn, ctx](salus::coop::CpuJobPool::Claim) -> int {
            return static_cast<int>(fn(ctx));
        };
    }, out_job_id);
}

SALUS_RT_WEAK int32_t salus_rt_pool_submit_with_claim(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_claim_fn fn,
    void* ctx,
    int64_t* out_job_id) {
    if (!fn) return SALUS_RT_ERR_INVALID;
    return submit_impl(handle, priority, [&]() {
        return [fn, ctx](salus::coop::CpuJobPool::Claim claim) -> int {
            return static_cast<int>(fn(ctx, static_cast<uint32_t>(claim.worker), static_cast<uint64_t>(claim.order)));
        };
    }, out_job_id);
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

SALUS_RT_WEAK int32_t salus_rt_pool_cancel_job(int32_t handle, int64_t job_id) {
    if (job_id <= 0) return SALUS_RT_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    if (!slot->pool->cancel_queued_if_pending(static_cast<std::uint64_t>(job_id))) {
        return SALUS_RT_ERR_NOT_FOUND;
    }
    {
        std::lock_guard<std::mutex> lock(slot->jobs_mu);
        slot->futures.erase(job_id);
    }
    return SALUS_RT_OK;
}

SALUS_RT_WEAK int32_t salus_rt_pool_run_i32(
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

SALUS_RT_WEAK int32_t salus_rt_pool_queued_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->pool) return SALUS_RT_ERR_NOT_FOUND;
    return static_cast<int32_t>(slot->pool->queued_count());
}

SALUS_RT_WEAK int32_t salus_rt_pool_destroy(int32_t handle) {
    std::shared_ptr<PoolSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_RT_ERR_NOT_FOUND;
    }
    if (removed && removed->pool) removed->pool->cancel_pending();
    return SALUS_RT_OK;
}

} // extern "C"
