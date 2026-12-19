#include "salus_rt_net.h"
#include "../adapters/tls_test_cert_helper.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

int main() {
    const std::string base = "/tmp/salus_tsan_tls_" + std::to_string(getpid());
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
                       conn, 200, "application/json", "{\"tsan\":true}", 3000) > 0);
            assert(salus_rt_tls_close(conn) == SALUS_NET_OK);
        }
    });

    constexpr int kThreads = 4;
    constexpr int kIters = 15;
    std::vector<std::thread> clients;
    clients.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        clients.emplace_back([&, t]() {
            for (int i = 0; i < kIters; ++i) {
                const std::string payload = "{\"t\":" + std::to_string(t) + ",\"i\":" + std::to_string(i) + "}";
                const int32_t rh = salus_rt_https_request(
                    "POST", "127.0.0.1", port, "/tsan", "application/json", payload.c_str(),
                    cert.cert_path.c_str(), cert.cert_path.c_str(), cert.key_path.c_str(), 5000);
                assert(rh >= 1);
                assert(salus_rt_http_response_status(rh) == 200);
                const char* body = salus_rt_http_response_body(rh);
                assert(body != nullptr && std::strstr(body, "\"tsan\":true") != nullptr);
                assert(salus_rt_http_response_close(rh) == SALUS_NET_OK);

                const int32_t stream = salus_rt_tls_connect(
                    "127.0.0.1", port, cert.cert_path.c_str(),
                    cert.cert_path.c_str(), cert.key_path.c_str(), SALUS_TLS_PROFILE_TLS13, 5000);
                assert(stream >= 1);
                const char* sproto = salus_rt_tls_protocol_version(stream);
                assert(sproto != nullptr && std::strstr(sproto, "TLSv1.3") != nullptr);
                assert(salus_rt_tls_write_str(stream, "PING", 5000) == 4);
                const char* reply = salus_rt_tls_read_str(stream, 4096, 5000);
                assert(reply != nullptr && std::strstr(reply, "200 OK") != nullptr);
                assert(salus_rt_tls_close(stream) == SALUS_NET_OK);

                // Concurrent stale-handle checks must remain race-free and fail closed.
                assert(salus_rt_http_response_status(rh) == SALUS_NET_ERR_NOT_FOUND);
                assert(salus_rt_tls_close(stream) == SALUS_NET_ERR_NOT_FOUND);
                assert(salus_rt_tls_protocol_version(stream)[0] == '\0');
            }
        });
    }
    for (auto& th : clients) th.join();

    stop_server.store(true, std::memory_order_release);
    server_thread.join();
    assert(salus_rt_tls_close(listener) == SALUS_NET_OK);
    cert.cleanup();

    std::cout << "SALUS_TSAN_TLS_HTTP_OK backend=" << salus_rt_net_backend_name() << "\n";
    return 0;
}
