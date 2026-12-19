#include "salus_rt_bytes.h"
#include "salus_rt_db.h"
#include "salus_rt_net.h"
#include "salus_rt_observability.h"
#include "salus_rt_pacs.h"
#include "salus_rt_pool.h"
#include "tls_test_cert_helper.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

extern "C" {
int32_t salus_sqlite_open_wal(const char* path);
int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
const char* salus_sqlite_get(int32_t handle, const char* key);
int32_t salus_sqlite_close(int32_t handle);
}

namespace {

void verify_backend_names(std::string_view expected_mode) {
    const std::string_view pool_b = salus_rt_pool_backend_name();
    const std::string_view bytes_b = salus_rt_bytes_backend_name();
    const std::string_view db_b = salus_rt_db_backend_name();
    const std::string_view obs_b = salus_rt_obs_backend_name();
    const std::string_view pacs_b = salus_rt_pacs_backend_name();
    const std::string_view net_b = salus_rt_net_backend_name();

    if (expected_mode == "kcenon") {
        assert(pool_b.starts_with("kcenon::"));
        assert(bytes_b.starts_with("kcenon::"));
        assert(db_b.starts_with("kcenon::"));
        assert(obs_b.starts_with("kcenon::"));
        assert(pacs_b.starts_with("kcenon::"));
        assert(net_b.starts_with("kcenon::"));
    } else if (expected_mode == "standalone") {
        assert(pool_b.starts_with("standalone"));
        assert(bytes_b.starts_with("standalone"));
        assert(db_b.starts_with("standalone"));
        assert(obs_b.starts_with("standalone"));
        assert(pacs_b.starts_with("standalone"));
        assert(net_b.starts_with("standalone"));
    }
}

void exercise_tls_http_roundtrip(
    int32_t port,
    const std::string& cert_path,
    const std::string& key_path) {
    const int32_t rh = salus_rt_https_request(
        "POST", "127.0.0.1", port, "/soak", "application/json", "{\"tick\":1}",
        cert_path.c_str(), cert_path.c_str(), key_path.c_str(), 30000);
    if (rh < 1) {
        std::fprintf(stderr, "salus_rt_https_request failed during soak: rc=%d\n", rh);
    }
    assert(rh >= 1);
    assert(salus_rt_http_response_status(rh) == 200);
    const char* body = salus_rt_http_response_body(rh);
    assert(body != nullptr && std::strstr(body, "\"ok\":true") != nullptr);
    assert(salus_rt_http_response_close(rh) == SALUS_NET_OK);
}

int run_soak(int duration_sec) {
    const std::string base = "/tmp/salus_soak_" + std::to_string(getpid());
    const std::string audit_path = base + ".audit.jsonl";
    const std::string log_path = base + ".ops.jsonl";
    const std::string dcm_path = base + ".dcm";
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    std::remove(dcm_path.c_str());

    salus::test_net::EphemeralTlsCert tls_cert;
    assert(salus::test_net::EphemeralTlsCert::generate(base, tls_cert));

    const int32_t listener = salus_rt_tls_listen(
        "127.0.0.1", 0, tls_cert.cert_path.c_str(), tls_cert.key_path.c_str(),
        tls_cert.cert_path.c_str(), SALUS_TLS_PROFILE_TLS13);
    assert(listener >= 1);
    const int32_t listen_port = salus_rt_tls_listener_port(listener);
    assert(listen_port > 0);

    std::atomic<bool> stop_server{false};
    std::thread server_thread([&]() {
        while (!stop_server.load(std::memory_order_acquire)) {
            const int32_t conn = salus_rt_tls_accept(listener, 2000);
            if (conn == SALUS_NET_ERR_TIMEOUT) continue;
            if (conn < 1) break;
            const char* req = salus_rt_tls_read_str(conn, 4096, 30000);
            (void)req;
            const char* proto = salus_rt_tls_protocol_version(conn);
            assert(proto != nullptr && std::strstr(proto, "TLSv1.3") != nullptr);
            assert(salus_rt_http_send_response(
                       conn, 200, "application/json", "{\"ok\":true}", 30000) > 0);
            assert(salus_rt_tls_close(conn) == SALUS_NET_OK);
        }
    });

    int32_t pool = salus_rt_pool_create(2);
    assert(pool >= 1);
    int32_t db = salus_sqlite_open_wal(":memory:");
    assert(db >= 1);

    auto start = std::chrono::steady_clock::now();
    int64_t iters = 0;
    bool exercised_net = false;
    while (std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now() - start)
               .count() < duration_sec || !exercised_net) {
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

        // 6. TLS 1.3 mTLS & HTTPS/1.1
        if ((iters % 20) == 0) {
            exercise_tls_http_roundtrip(listen_port, tls_cert.cert_path, tls_cert.key_path);
            exercised_net = true;
        }
        ++iters;
    }

    stop_server.store(true, std::memory_order_release);
    server_thread.join();
    assert(salus_rt_tls_close(listener) == SALUS_NET_OK);

    assert(salus_sqlite_close(db) == SALUS_DB_OK);
    assert(salus_rt_pool_destroy(pool) == SALUS_RT_OK);
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    std::remove(dcm_path.c_str());
    tls_cert.cleanup();

    std::cout << "SALUS_SOAK_OK iters=" << iters
              << " duration_sec=" << duration_sec
              << " backends=[" << salus_rt_pool_backend_name() << ","
              << salus_rt_bytes_backend_name() << ","
              << salus_rt_db_backend_name() << ","
              << salus_rt_obs_backend_name() << ","
              << salus_rt_pacs_backend_name() << ","
              << salus_rt_net_backend_name() << "]\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    int duration_sec = 10;
    std::string expect_backend;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        constexpr std::string_view kPrefix = "--expect-backend=";
        if (arg.starts_with(kPrefix)) {
            expect_backend = std::string(arg.substr(kPrefix.size()));
        } else {
            int parsed = std::atoi(argv[i]);
            if (parsed > 0) duration_sec = parsed;
        }
    }
    verify_backend_names(expect_backend);

    // Run soak inside a joined worker thread so POSIX pthread keys and C++ thread_local
    // buffers destruct before LSan/Valgrind leak checking at process exit.
    int rc = 1;
    std::thread worker([&]() { rc = run_soak(duration_sec); });
    worker.join();
    return rc;
}
