#include "salus_rt_net.h"
#include "tls_bio_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" {
int32_t salus_rt_net_fuzz_parse_http_response(
    const char* raw,
    size_t raw_len,
    int32_t is_head,
    int32_t require_explicit_framing,
    int32_t* out_status);
int32_t salus_rt_net_fuzz_build_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body);
int32_t salus_rt_net_fuzz_utf8_stream(
    const unsigned char* data,
    size_t len,
    size_t* out_valid,
    size_t* out_pending);
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;

    // 1. Direct C99 HTTP/1.1 response, header validation, Content-Length, and chunked decoder fuzzing.
    int32_t status = 0;
    const char* raw_ptr = reinterpret_cast<const char*>(data);
    (void)salus_rt_net_fuzz_parse_http_response(raw_ptr, size, 0, 0, &status);
    (void)salus_rt_net_fuzz_parse_http_response(raw_ptr, size, 0, 1, &status);
    (void)salus_rt_net_fuzz_parse_http_response(raw_ptr, size, 1, 0, &status);

    // Structured chunked envelope so mutations immediately explore decode_chunked_body and trailers.
    std::string chunked_probe = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    chunked_probe.append(raw_ptr, size);
    (void)salus_rt_net_fuzz_parse_http_response(chunked_probe.data(), chunked_probe.size(), 0, 1, &status);

    // 2. HTTP/1.1 request builder, host/IPv6 validation, and CRLF injection guard fuzzing.
    std::string s(raw_ptr, size);
    for (char& c : s) {
        if (c == '\0') c = 'A';
    }
    if (s.size() >= 3) {
        const size_t q = s.size() / 4;
        std::string method = s.substr(0, q ? q : 1);
        std::string host = s.substr(q, q ? q : 1);
        std::string path = "/" + s.substr(2 * q, q ? q : 1);
        std::string body = s.substr(3 * q);
        int32_t port = static_cast<int32_t>(((static_cast<uint32_t>(data[0]) << 8) | data[size > 1 ? 1 : 0]) % 65535u) + 1;
        (void)salus_rt_net_fuzz_build_http_request(
            method.c_str(), host.c_str(), port, path.c_str(), "application/fhir+json", body.c_str());
    }

    // 3. Streaming UTF-8 scalar validator across full and 1..4 byte boundary prefixes.
    size_t valid_len = 0;
    size_t pending_len = 0;
    (void)salus_rt_net_fuzz_utf8_stream(data, size, &valid_len, &pending_len);
    for (size_t prefix = 1; prefix <= 4 && prefix <= size; ++prefix) {
        (void)salus_rt_net_fuzz_utf8_stream(data, prefix, &valid_len, &pending_len);
    }

    // 4. OpenSSL memory-BIO TLS 1.3 handshake/record & X.509 PEM/DER parser fuzzing (no network I/O).
    salus::fuzz::fuzz_openssl_memory_bio(data, size);

    // 5. Stale/invalid handle fail-closed checks.
    const int32_t fake_handle = static_cast<int32_t>(data[0]);
    (void)salus_rt_http_response_status(fake_handle);
    (void)salus_rt_http_response_body(fake_handle);
    (void)salus_rt_http_response_close(fake_handle);
    (void)salus_rt_tls_protocol_version(fake_handle);
    return 0;
}
