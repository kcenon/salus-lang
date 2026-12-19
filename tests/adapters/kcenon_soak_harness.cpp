#include "salus_rt_bytes.h"
#include "salus_rt_db.h"
#include "salus_rt_observability.h"
#include "salus_rt_pacs.h"
#include "salus_rt_pool.h"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <unistd.h>

extern "C" {
int32_t salus_sqlite_open_wal(const char* path);
int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
const char* salus_sqlite_get(int32_t handle, const char* key);
int32_t salus_sqlite_close(int32_t handle);
}

int main(int argc, char** argv) {
    int duration_sec = 10;
    if (argc >= 2) {
        int parsed = std::atoi(argv[1]);
        if (parsed > 0) duration_sec = parsed;
    }

    const std::string base = "/tmp/salus_soak_" + std::to_string(getpid());
    const std::string audit_path = base + ".audit.jsonl";
    const std::string log_path = base + ".ops.jsonl";
    const std::string dcm_path = base + ".dcm";
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    std::remove(dcm_path.c_str());

    int32_t pool = salus_rt_pool_create(2);
    assert(pool >= 1);
    int32_t db = salus_sqlite_open_wal(":memory:");
    assert(db >= 1);

    auto start = std::chrono::steady_clock::now();
    int64_t iters = 0;
    while (std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now() - start)
               .count() < duration_sec) {
        // 1. Pool
        int32_t r = salus_rt_pool_run_i32(pool, SALUS_RT_PRIO_NORMAL, static_cast<int32_t>(iters & 0xff), 4);
        assert(r >= 0);

        // 2. Framing / Container
        int32_t fh = salus_rt_bytes_new(512);
        assert(fh >= 1);
        assert(salus_rt_bytes_mllp_encode(fh, "MSH|^~\\&|A|B|C|D|2026||ADT^A01|1|P|2.5") > 0);
        assert(salus_rt_bytes_mllp_validate(fh) == SALUS_BYTES_OK);
        assert(salus_rt_bytes_free(fh) == SALUS_BYTES_OK);

        // 3. Database
        std::string key = "k-" + std::to_string(iters);
        assert(salus_rt_db_begin(db) == SALUS_DB_OK);
        assert(salus_sqlite_put(db, key.c_str(), "val", iters) == SALUS_DB_OK);
        assert(salus_rt_db_journal_append(db, key.c_str(), "payload", iters) == 1);
        assert(salus_rt_db_journal_mark_done(db, key.c_str()) == SALUS_DB_OK);
        assert(salus_rt_db_commit(db) == SALUS_DB_OK);

        // 4. PACS / Bridge
        int32_t ds = salus_rt_dicom_new();
        assert(ds >= 1);
        assert(salus_rt_bridge_hl7_orm_to_mwl(
                   "MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M1|P|2.5\r"
                   "PID|1||P1||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-1|CT",
                   ds) == SALUS_PACS_OK);
        assert(salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO") == SALUS_PACS_OK);
        assert(salus_rt_dicom_write_part10(ds, dcm_path.c_str()) == SALUS_PACS_OK);
        int32_t ds2 = salus_rt_dicom_read_part10(dcm_path.c_str());
        assert(ds2 >= 1);
        assert(salus_rt_dicom_deidentify_ps315(ds2) == SALUS_PACS_OK);
        assert(salus_rt_dicom_free(ds2) == SALUS_PACS_OK);
        assert(salus_rt_dicom_free(ds) == SALUS_PACS_OK);

        // 5. Observability
        if ((iters % 50) == 0) {
            std::remove(audit_path.c_str());
            std::remove(log_path.c_str());
            int32_t ah = salus_rt_audit_open(audit_path.c_str());
            assert(ah >= 1);
            assert(salus_rt_audit_append(ah, "soak", "TICK", key.c_str(), 1700000000000LL + iters) == SALUS_OBS_OK);
            assert(salus_rt_audit_close(ah) == SALUS_OBS_OK);
            assert(salus_rt_audit_verify_chain(audit_path.c_str()) == SALUS_OBS_OK);

            int32_t lh = salus_rt_log_open(log_path.c_str());
            assert(lh >= 1);
            assert(salus_rt_log_write(lh, SALUS_LOG_INFO, "soak", "patient=123456-1234567") == SALUS_OBS_OK);
            assert(salus_rt_log_close(lh) == SALUS_OBS_OK);
        }
        ++iters;
    }

    assert(salus_sqlite_close(db) == SALUS_DB_OK);
    assert(salus_rt_pool_destroy(pool) == SALUS_RT_OK);
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    std::remove(dcm_path.c_str());

    std::cout << "SALUS_SOAK_OK iters=" << iters << " duration_sec=" << duration_sec << "\n";
    return 0;
}
