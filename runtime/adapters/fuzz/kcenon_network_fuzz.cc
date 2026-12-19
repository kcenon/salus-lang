#include "salus_rt_net.h"
#include "../../../tests/fuzz/tls_bio_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int32_t salus_rt_kcenon_net_fuzz_http1(const uint8_t* data, size_t size);

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;

    // 1. Fuzz kcenon::network HTTP/1.1 response/request/chunked parser + host/UTF-8 validators.
    (void)salus_rt_kcenon_net_fuzz_http1(data, size);

    // 2. Fuzz OpenSSL memory-BIO TLS 1.3 handshake/record & X.509 PEM/DER parsers.
    salus::fuzz::fuzz_openssl_memory_bio(data, size);

    // 3. Stale/invalid handle fail-closed checks.
    const int32_t fake_handle = static_cast<int32_t>(data[0]);
    (void)salus_rt_http_response_status(fake_handle);
    (void)salus_rt_http_response_body(fake_handle);
    (void)salus_rt_http_response_close(fake_handle);
    (void)salus_rt_tls_protocol_version(fake_handle);
    return 0;
}
