#include "salus_rt_bytes.h"
#include "salus_rt_pacs.h"
#include "salus_rt_pool.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int32_t pool_work_cb(void* ctx) {
    auto* v = static_cast<std::atomic<int32_t>*>(ctx);
    return v->fetch_add(1, std::memory_order_relaxed);
}

int32_t pool_claim_cb(void* ctx, uint32_t worker, uint64_t order) {
    auto* v = static_cast<std::atomic<int32_t>*>(ctx);
    if (order == 0 || worker >= 2) return -1;
    return v->fetch_add(1, std::memory_order_relaxed);
}

void stress_thread_pool() {
    int32_t pool = salus_rt_pool_create(4);
    assert(pool >= 1);

    std::atomic<int32_t> counter{0};
    constexpr int kThreads = 4;
    constexpr int kJobsPerThread = 200;

    std::vector<std::thread> submitters;
    submitters.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        submitters.emplace_back([&, t]() {
            for (int i = 0; i < kJobsPerThread; ++i) {
                int64_t jid = 0;
                int32_t rc = salus_rt_pool_submit(pool, i % 3, &pool_work_cb, &counter, &jid);
                assert(rc == SALUS_RT_OK || rc == SALUS_RT_ERR_FULL);
                if (rc == SALUS_RT_OK) {
                    int32_t res = -1;
                    assert(salus_rt_pool_wait(pool, jid, &res) == SALUS_RT_OK);
                    assert(res >= 0);
                }

                int32_t r2 = salus_rt_pool_run_i32(pool, t % 3, i, 8);
                assert(r2 >= 0);
            }
        });
    }
    for (auto& th : submitters) th.join();

    assert(salus_rt_pool_queued_count(pool) >= 0);
    assert(counter.load() >= 0);
    assert(salus_rt_pool_claims(pool) >= counter.load());
    assert(salus_rt_pool_destroy(pool) == SALUS_RT_OK);
    assert(salus_rt_pool_claims(pool) < 0);

    const int32_t ord_prios[] = {SALUS_RT_PRIO_LOW, SALUS_RT_PRIO_HIGH, SALUS_RT_PRIO_HIGH, SALUS_RT_PRIO_NORMAL};
    const int32_t ord_cnts[] = {2, 2};
    int32_t ord = salus_rt_pool_create_ordered(2, ord_prios, ord_cnts);
    assert(ord >= 1);
    std::atomic<int32_t> ord_cnt{0};
    for (int i = 0; i < 16; ++i) {
        int64_t jid = 0;
        assert(salus_rt_pool_submit_with_claim(ord, i % 3, &pool_claim_cb, &ord_cnt, &jid) == SALUS_RT_OK);
        if ((i % 4) == 3) (void)salus_rt_pool_cancel_job(ord, jid);
        int32_t out = -1;
        int32_t wr = salus_rt_pool_wait(ord, jid, &out);
        assert(wr == SALUS_RT_OK || wr == SALUS_RT_ERR_NOT_FOUND);
        if (wr == SALUS_RT_OK) assert(out >= 0);
    }
    assert(salus_rt_pool_destroy(ord) == SALUS_RT_OK);
}

void stress_c99_framing_and_pacs() {
    constexpr int kThreads = 6;
    constexpr int kIters = 150;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t]() {
            const std::string orm =
                "MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M" + std::to_string(t) +
                "|P|2.5\rPID|1||P" + std::to_string(t) + "||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-" +
                std::to_string(t) + "|CT";
            for (int i = 0; i < kIters; ++i) {
                int32_t fh = salus_rt_bytes_new(1024);
                assert(fh >= 1);
                assert(salus_rt_bytes_mllp_encode(fh, orm.c_str()) > 0);
                assert(salus_rt_bytes_mllp_validate(fh) == SALUS_BYTES_OK);
                const char* dec = salus_rt_bytes_mllp_decode(fh);
                assert(dec && std::strcmp(dec, orm.c_str()) == 0);

                assert(salus_rt_bytes_dicom_pdu_encode(fh, SALUS_PDU_P_DATA_TF, "PDU-DATA") > 0);
                assert(salus_rt_bytes_dicom_pdu_type(fh) == SALUS_PDU_P_DATA_TF);
                assert(salus_rt_bytes_free(fh) == SALUS_BYTES_OK);

                int32_t ds = salus_rt_dicom_new();
                assert(ds >= 1);
                assert(salus_rt_bridge_hl7_orm_to_mwl(orm.c_str(), ds) == SALUS_PACS_OK);
                assert(salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO") == SALUS_PACS_OK);
                assert(salus_rt_dicom_deidentify_ps315(ds) == SALUS_PACS_OK);
                assert(salus_rt_dicom_free(ds) == SALUS_PACS_OK);
            }
        });
    }
    for (auto& w : workers) w.join();
}

} // namespace

int main() {
    stress_thread_pool();
    stress_c99_framing_and_pacs();
    std::cout << "SALUS_STRESS_OK\n";
    return 0;
}
