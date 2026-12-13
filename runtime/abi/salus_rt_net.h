#ifndef SALUS_RT_NET_H
#define SALUS_RT_NET_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for Salus TLS 1.3 / mTLS and HTTP/1.1 runtime C ABI. */
enum salus_net_status {
    SALUS_NET_OK = 0,
    SALUS_NET_ERR_INVALID = -1,
    SALUS_NET_ERR_TIMEOUT = -2,
    SALUS_NET_ERR_CONNECT = -3,
    SALUS_NET_ERR_TLS_VERIFY = -4,
    SALUS_NET_ERR_TLS_HANDSHAKE = -5,
    SALUS_NET_ERR_IO = -6,
    SALUS_NET_ERR_FULL = -7,
    SALUS_NET_ERR_NOT_FOUND = -8,
    SALUS_NET_ERR_HTTP_PARSE = -9
};

/* TLS minimum protocol profiles matching kcenon::network::tls_profile. */
enum salus_tls_profile {
    SALUS_TLS_PROFILE_TLS13 = 0,     /* TLS 1.3 minimum (default for medical gateways) */
    SALUS_TLS_PROFILE_TLS12_MIN = 1  /* TLS 1.2 minimum fallback */
};

/* Returns active network backend name ("standalone-openssl" or "kcenon::network"). */
const char* salus_rt_net_backend_name(void);

/* TLS 1.3 / mTLS listener & stream C ABI (enforces CL-09 mandatory timeouts). */
int32_t salus_rt_tls_listen(
    const char* host,
    int32_t port,
    const char* cert_pem,
    const char* key_pem,
    const char* client_ca_pem,
    int32_t tls_profile);

int32_t salus_rt_tls_listener_port(int32_t listener_handle);
int32_t salus_rt_tls_accept(int32_t listener_handle, int32_t timeout_ms);

int32_t salus_rt_tls_connect(
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms);

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms);
const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms);
const char* salus_rt_tls_protocol_version(int32_t stream_handle);
int32_t salus_rt_tls_close(int32_t handle);

/* HTTP/1.1 & HTTPS/mTLS client/server helpers (CL-09 mandatory timeouts). */
int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms);

int32_t salus_rt_https_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t timeout_ms);

int32_t salus_rt_http_response_status(int32_t resp_handle);
const char* salus_rt_http_response_body(int32_t resp_handle);
int32_t salus_rt_http_response_close(int32_t resp_handle);

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_NET_H */
