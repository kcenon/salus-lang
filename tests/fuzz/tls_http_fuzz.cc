#include "salus_rt_net.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 3) return 0;

    std::string s(reinterpret_cast<const char*>(data), size);
    for (char& c : s) {
        if (c == '\0') c = 'A';
    }
    size_t third = size / 3;
    std::string p1 = s.substr(0, third);
    std::string p2 = s.substr(third, third);
    std::string p3 = s.substr(2 * third);

    // Exercise input validation & fail-closed PEM/parameter handling without external I/O.
    int32_t profile = static_cast<int32_t>(data[0] % 4);
    int32_t lh = salus_rt_tls_listen("127.0.0.1", 0, p1.c_str(), p2.c_str(), p3.c_str(), profile);
    if (lh >= 1) {
        (void)salus_rt_tls_listener_port(lh);
        (void)salus_rt_tls_close(lh);
    }

    // Invalid timeout (<= 0) and invalid method/path/host must fail closed immediately.
    (void)salus_rt_http_request(p1.c_str(), "127.0.0.1", 0, p2.c_str(), "text/plain", p3.c_str(), 0);
    (void)salus_rt_https_request(
        p1.c_str(), "127.0.0.1", 0, p2.c_str(), "application/json", p3.c_str(),
        p1.c_str(), p2.c_str(), p3.c_str(), 0);

    // Stale/invalid handle queries must fail closed.
    int32_t fake_handle = static_cast<int32_t>(data[1]);
    (void)salus_rt_http_response_status(fake_handle);
    (void)salus_rt_http_response_body(fake_handle);
    (void)salus_rt_http_response_close(fake_handle);
    (void)salus_rt_tls_protocol_version(fake_handle);
    return 0;
}
