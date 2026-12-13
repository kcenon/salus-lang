#include "salus_rt_pool.h"

#include <cstddef>
#include <cstdint>

namespace {
int32_t fuzz_job_cb(void* ctx) {
    auto* v = static_cast<int32_t*>(ctx);
    return v ? (*v + 1) : 0;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;

    int32_t workers = static_cast<int32_t>((data[0] % 4) + 1);
    int32_t pool = salus_rt_pool_create(workers);
    if (pool < 1) return 0;

    int32_t prio = static_cast<int32_t>(data[1] % 3);
    int32_t arg = static_cast<int32_t>(data[0]);
    int64_t jid = 0;
    if (salus_rt_pool_submit(pool, prio, &fuzz_job_cb, &arg, &jid) == SALUS_RT_OK) {
        int32_t out = 0;
        (void)salus_rt_pool_wait(pool, jid, &out);
    }

    (void)salus_rt_pool_run_i32(pool, prio, arg, static_cast<int32_t>(data[1] % 16));
    (void)salus_rt_pool_peak_active(pool);
    (void)salus_rt_pool_claims(pool);
    (void)salus_rt_pool_cancel_pending(pool);
    (void)salus_rt_pool_destroy(pool);

    // Stale handle must fail closed.
    (void)salus_rt_pool_claims(pool);
    return 0;
}
