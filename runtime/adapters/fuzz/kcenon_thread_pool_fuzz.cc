#include "salus_rt_pool.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

int32_t fuzz_job_cb(void* ctx) {
    auto* v = static_cast<std::atomic<int32_t>*>(ctx);
    return v ? v->fetch_add(1, std::memory_order_relaxed) : 0;
}

struct PersistentFuzzPools {
    int32_t pool2 = SALUS_RT_ERR_INVALID;
    int32_t pool4 = SALUS_RT_ERR_INVALID;
    std::atomic<int32_t> counter{0};

    PersistentFuzzPools() {
        pool2 = salus_rt_pool_create(2);
        pool4 = salus_rt_pool_create(4);
    }

    ~PersistentFuzzPools() {
        if (pool2 >= 1) (void)salus_rt_pool_destroy(pool2);
        if (pool4 >= 1) (void)salus_rt_pool_destroy(pool4);
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 3) return 0;

    static PersistentFuzzPools pools;
    // Also exercise invalid worker bounds fail-closed without spawning OS threads.
    (void)salus_rt_pool_create(0);
    (void)salus_rt_pool_create(-1);
    (void)salus_rt_pool_create(65);

    const int32_t pool = (data[0] & 1u) ? pools.pool4 : pools.pool2;
    if (pool < 1) return 0;

    const int32_t prio = static_cast<int32_t>(data[1] % 4); // includes invalid priority 3
    const int32_t batch = static_cast<int32_t>((data[2] % 4) + 1);
    std::vector<int64_t> job_ids;
    job_ids.reserve(static_cast<size_t>(batch));
    for (int32_t i = 0; i < batch; ++i) {
        const int32_t p = (prio + i) % 4;
        int64_t jid = 0;
        if (salus_rt_pool_submit(pool, p, &fuzz_job_cb, &pools.counter, &jid) == SALUS_RT_OK) {
            job_ids.push_back(jid);
        }
    }

    // Drain jobs in either forward or reverse order depending on fuzz byte.
    if (data[0] & 2u) {
        for (auto it = job_ids.rbegin(); it != job_ids.rend(); ++it) {
            int32_t out = 0;
            (void)salus_rt_pool_wait(pool, *it, &out);
        }
    } else {
        for (int64_t jid : job_ids) {
            int32_t out = 0;
            (void)salus_rt_pool_wait(pool, jid, &out);
        }
    }

    const int32_t work_iters = (size >= 4 && (data[3] & 0x80u))
        ? -1
        : ((size >= 4 && (data[3] & 0x40u)) ? 1000001 : static_cast<int32_t>(data[2] % 32));
    (void)salus_rt_pool_run_i32(pool, prio, static_cast<int32_t>(data[0]), work_iters);
    (void)salus_rt_pool_queued_count(pool);
    (void)salus_rt_pool_peak_active(pool);
    (void)salus_rt_pool_claims(pool);
    if (!job_ids.empty()) (void)salus_rt_pool_cancel_job(pool, job_ids.front());

    // Invalid handles and job IDs must fail closed.
    int32_t tmp_out = 0;
    (void)salus_rt_pool_wait(pool, 0, &tmp_out);
    (void)salus_rt_pool_wait(pool, -1, &tmp_out);
    (void)salus_rt_pool_wait(pool, 99999999, &tmp_out);
    (void)salus_rt_pool_cancel_job(pool, 0);
    (void)salus_rt_pool_queued_count(static_cast<int32_t>(data[1]) + 1000);
    (void)salus_rt_pool_claims(static_cast<int32_t>(data[1]) + 1000);

    // Bounded lifecycle churn avoids ASan ThreadRegistry OOM over millions of iterations.
    static std::atomic<int> lifecycle_budget{48};
    if ((data[0] & 0x1Fu) == 0u) {
        int prev = lifecycle_budget.load(std::memory_order_relaxed);
        while (prev > 0 && !lifecycle_budget.compare_exchange_weak(prev, prev - 1)) {}
        if (prev > 0) {
            const int32_t workers = static_cast<int32_t>((data[1] % 2) + 1);
            const int32_t ord_prios[] = {SALUS_RT_PRIO_LOW, SALUS_RT_PRIO_HIGH, SALUS_RT_PRIO_NORMAL};
            const int32_t ord_cnts[] = {2, 1};
            const int32_t tmp_pool = (data[2] & 1u)
                ? salus_rt_pool_create_ordered(workers, ord_prios, ord_cnts)
                : salus_rt_pool_create(workers);
            if (tmp_pool >= 1) {
                int64_t jid = 0;
                if (salus_rt_pool_submit(tmp_pool, SALUS_RT_PRIO_HIGH, &fuzz_job_cb, &pools.counter, &jid) == SALUS_RT_OK) {
                    int32_t out = 0;
                    (void)salus_rt_pool_wait(tmp_pool, jid, &out);
                }
                (void)salus_rt_pool_cancel_pending(tmp_pool);
                (void)salus_rt_pool_destroy(tmp_pool);
                (void)salus_rt_pool_claims(tmp_pool);
            }
        }
    }
    return 0;
}
