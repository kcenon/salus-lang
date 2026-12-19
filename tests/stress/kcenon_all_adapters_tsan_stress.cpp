#include "salus_rt_bytes.h"
#include "salus_rt_db.h"
#include "salus_rt_net.h"
#include "salus_rt_observability.h"
#include "salus_rt_pacs.h"
#include "salus_rt_pool.h"
#include "../adapters/tls_test_cert_helper.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" {
int32_t salus_sqlite_open_wal(const char* path);
int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
const char* salus_sqlite_get(int32_t handle, const char* key);
int32_t salus_sqlite_close(int32_t handle);
}

namespace {

int32_t pool_work_cb(void* ctx) {
    auto* v = static_cast<std::atomic<int32_t>*>(ctx);
    return v->fetch_add(1, std::memory_order_relaxed);
}

void assert_all_kcenon_backends() {
    assert(std::string_view(salus_rt_pool_backend_name()).starts_with("kcenon::"));
    assert(std::string_view(salus_rt_bytes_backend_name()).starts_with("kcenon::"));
    assert(std::string_view(salus_rt_db_backend_name()).starts_with("kcenon::"));
    assert(std::string_view(salus_rt_obs_backend_name()).starts_with("kcenon::"));
    assert(std::string_view(salus_rt_pacs_backend_name()).starts_with("kcenon::"));
    assert(std::string_view(salus_rt_net_backend_name()).starts_with("kcenon::"));
}

} // namespace

int main() {
    assert_all_kcenon_backends();

    const std::string base = "/tmp/salus_kcenon_tsan_" + std::to_string(getpid());
    const std::string db_path = base + ".db";
    const std::string audit_path = base + ".audit.jsonl";
    const std::string log_path = base + ".ops.jsonl";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());

    salus::test_net::EphemeralTlsCert cert;
    assert(salus::test_net::EphemeralTlsCert::generate(base, cert));

    const int32_t listener = salus_rt_tls_listen(
        "127.0.0.1", 0, cert.cert_path.c_str(), cert.key_path.c_str(),
        cert.cert_path.c_str(), SALUS_TLS_PROFILE_TLS13);
    assert(listener >= 1);
    const int32_t port = salus_rt_tls_listener_port(listener);
    assert(port > 0);

    std::atomic<bool> stop_server{false};
    std::thread server_thread([&]() {
        while (!stop_server.load(std::memory_order_acquire)) {
            const int32_t conn = salus_rt_tls_accept(listener, 2000);
            if (conn == SALUS_NET_ERR_TIMEOUT) continue;
            if (conn < 1) break;
            const char* req = salus_rt_tls_read_str(conn, 4096, 3000);
            assert(req != nullptr && req[0] != '\0');
            const char* proto = salus_rt_tls_protocol_version(conn);
            assert(proto != nullptr && std::strstr(proto, "TLSv1.3") != nullptr);
            assert(salus_rt_http_send_response(
                       conn, 200, "application/json", "{\"kcenon\":true}", 3000) > 0);
            assert(salus_rt_tls_close(conn) == SALUS_NET_OK);
        }
    });

    const int32_t pool = salus_rt_pool_create(4);
    const int32_t db = salus_sqlite_open_wal(db_path.c_str());
    const int32_t audit = salus_rt_audit_open(audit_path.c_str());
    const int32_t log_h = salus_rt_log_open(log_path.c_str());
    assert(pool >= 1 && db >= 1 && audit >= 1 && log_h >= 1);

    std::atomic<int32_t> pool_counter{0};
    constexpr int kThreads = 4;
    constexpr int kIters = 15;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            const std::string orm =
                "MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M" + std::to_string(t) +
                "|P|2.5\rPID|1||P" + std::to_string(t) + "||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-" +
                std::to_string(t) + "|CT";
            for (int i = 0; i < kIters; ++i) {
                // 1. pool
                int64_t jid = 0;
                assert(salus_rt_pool_submit(pool, i % 3, &pool_work_cb, &pool_counter, &jid) == SALUS_RT_OK);
                int32_t jres = -1;
                assert(salus_rt_pool_wait(pool, jid, &jres) == SALUS_RT_OK);
                assert(jres >= 0);
                assert(salus_rt_pool_run_i32(pool, t % 3, i, 8) >= 0);

                // 2. container / framing
                const int32_t fh = salus_rt_bytes_new(1024);
                assert(fh >= 1);
                assert(salus_rt_bytes_mllp_encode(fh, orm.c_str()) > 0);
                assert(salus_rt_bytes_mllp_validate(fh) == SALUS_BYTES_OK);
                assert(salus_rt_bytes_dicom_pdu_encode(fh, SALUS_PDU_P_DATA_TF, "PDU-TSAN") > 0);
                assert(salus_rt_bytes_dicom_pdu_type(fh) == SALUS_PDU_P_DATA_TF);
                assert(salus_rt_bytes_free(fh) == SALUS_BYTES_OK);

                // 3. pacs + bridge + PS3.15
                const int32_t ds = salus_rt_dicom_new();
                assert(ds >= 1);
                assert(salus_rt_bridge_hl7_orm_to_mwl(orm.c_str(), ds) == SALUS_PACS_OK);
                assert(salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO") == SALUS_PACS_OK);
                assert(salus_rt_dicom_deidentify_ps315(ds) == SALUS_PACS_OK);
                assert(salus_rt_dicom_free(ds) == SALUS_PACS_OK);

                // 4. database (concurrent shared WAL + idempotent journal)
                const std::string key = "tsan-" + std::to_string(t) + "-" + std::to_string(i);
                const std::string val = "v-" + std::to_string(t) + "-" + std::to_string(i);
                assert(salus_sqlite_put(db, key.c_str(), val.c_str(), 1000 + i) == SALUS_DB_OK);
                assert(std::strcmp(salus_sqlite_get(db, key.c_str()), val.c_str()) == 0);
                assert(salus_rt_db_journal_append(db, key.c_str(), val.c_str(), 1000 + i) == 1);
                assert(salus_rt_db_journal_mark_done(db, key.c_str()) == SALUS_DB_OK);
                assert(salus_rt_db_journal_state(db, key.c_str()) == SALUS_JOURNAL_DONE);

                // 5. observability (shared audit + log redaction + metrics)
                const std::string actor = "kcenon-w" + std::to_string(t);
                assert(salus_rt_audit_append(audit, actor.c_str(), "INGEST", key.c_str(), 2000 + i) == SALUS_OBS_OK);
                assert(salus_rt_log_write(log_h, SALUS_LOG_INFO, actor.c_str(), "PHI:SecretName") == SALUS_OBS_OK);
                assert(salus_rt_metric_counter_inc("kcenon_tsan_req", 1) == SALUS_OBS_OK);
                assert(salus_rt_metric_hist_observe_ms("kcenon_tsan_lat", 3 + (i % 7)) == SALUS_OBS_OK);

                // 6. network (concurrent TLS 1.3 mTLS HTTPS + raw stream)
                const int32_t rh = salus_rt_https_request(
                    "POST", "127.0.0.1", port, "/kcenon-tsan", "application/json", "{\"ok\":1}",
                    cert.cert_path.c_str(), cert.cert_path.c_str(), cert.key_path.c_str(), 5000);
                assert(rh >= 1);
                assert(salus_rt_http_response_status(rh) == 200);
                const char* body = salus_rt_http_response_body(rh);
                assert(body != nullptr && std::strstr(body, "\"kcenon\":true") != nullptr);
                assert(salus_rt_http_response_close(rh) == SALUS_NET_OK);
            }
        });
    }
    for (auto& w : workers) w.join();

    stop_server.store(true, std::memory_order_release);
    server_thread.join();
    assert(salus_rt_tls_close(listener) == SALUS_NET_OK);

    assert(pool_counter.load() == kThreads * kIters);
    assert(salus_rt_pool_destroy(pool) == SALUS_RT_OK);
    assert(salus_rt_db_journal_done_count(db) == kThreads * kIters);
    assert(salus_sqlite_close(db) == SALUS_DB_OK);
    assert(salus_rt_log_redaction_count(log_h) == kThreads * kIters);
    assert(salus_rt_metric_counter_get("kcenon_tsan_req") == kThreads * kIters);
    assert(salus_rt_metric_hist_count("kcenon_tsan_lat") == kThreads * kIters);
    assert(salus_rt_audit_close(audit) == SALUS_OBS_OK);
    assert(salus_rt_log_close(log_h) == SALUS_OBS_OK);
    assert(salus_rt_audit_verify_chain(audit_path.c_str()) == SALUS_OBS_OK);

    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    cert.cleanup();

    std::cout << "SALUS_KCENON_TSAN_ALL_6_OK\n";
    return 0;
}
