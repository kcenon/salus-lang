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
    SALUS_NET_ERR_HTTP_PARSE = -9,
    SALUS_NET_ERR_NUL = -10,
    SALUS_NET_ERR_UTF8 = -11,
    SALUS_NET_ERR_BODY_TOO_LARGE = -12,
    SALUS_NET_ERR_HEADER_TOO_LARGE = -13
};

/* Cross-backend contract limits enforced identically by standalone C99 and kcenon::network. */
#define SALUS_NET_MAX_TIMEOUT_MS 300000
#define SALUS_NET_MAX_IO_BYTES (4 * 1024 * 1024)
#define SALUS_NET_MAX_EXTRA_HEADERS 64
#define SALUS_NET_MAX_EXTRA_HEADER_BYTES 32768
#define SALUS_TLS_SYSTEM_CA_SENTINEL "@system"

/* TLS minimum protocol profiles matching kcenon::network::tls_profile. */
enum salus_tls_profile {
    SALUS_TLS_PROFILE_TLS13 = 0,     /* TLS 1.3 minimum (default for medical gateways) */
    SALUS_TLS_PROFILE_TLS12_MIN = 1  /* TLS 1.2 minimum fallback */
};

/* Returns active network backend name ("standalone-openssl" or "kcenon::network"). */
const char* salus_rt_net_backend_name(void);

/* TLS 1.3 / mTLS listener & stream C ABI (enforces CL-09 monotonic total deadlines).
 * salus_rt_tls_listen resolves host via getaddrinfo (IPv4/IPv6/hostname) and returns
 * SALUS_NET_ERR_CONNECT (-3) on resolve/socket/bind/listen failure. */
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

/* Writes up to SALUS_NET_MAX_IO_BYTES within a single monotonic timeout_ms deadline.
 * Returns bytes written (>= 0) or a negative salus_net_status error code. */
int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms);
int32_t salus_rt_tls_write_bytes_hex(int32_t stream_handle, const char* hex_bytes, int32_t timeout_ms);
/* Binary TLS read preserving raw bytes (including NUL and arbitrary octets) encoded as lowercase hex.
 * salus_rt_tls_read_bytes_fetch returns >0 byte count (stored per calling thread), 0 on clean EOF,
 * or negative salus_net_status (e.g. SALUS_NET_ERR_TIMEOUT, SALUS_NET_ERR_IO, SALUS_NET_ERR_NOT_FOUND). */
int32_t salus_rt_tls_read_bytes_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms);
const char* salus_rt_tls_last_read_hex(int32_t stream_handle);
/* Checked UTF-8 TLS read distinguishing data (>0 byte count), clean EOF (0), timeout (-2),
 * invalid UTF-8 / embedded NUL / truncated sequence at EOF (SALUS_NET_ERR_UTF8), and TLS/IO errors. */
int32_t salus_rt_tls_read_str_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms);
const char* salus_rt_tls_last_read_str(int32_t stream_handle);
/* Reads up to max_bytes (1..SALUS_NET_MAX_IO_BYTES) of valid UTF-8 without NUL, buffering
 * 0..3 incomplete trailing UTF-8 bytes per stream across record boundaries, timeouts, and
 * small max_bytes (< 4) calls; returns "" on timeout/EOF/error. Use max_bytes >= 4 to decode
 * arbitrary multibyte UTF-8 scalar values; invalid UTF-8 or truncated EOF clears the buffer. */
const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms);
const char* salus_rt_tls_protocol_version(int32_t stream_handle);
/* Configures a bounded per-connection idle timeout (1..SALUS_NET_MAX_TIMEOUT_MS, CL-09).
 * Returns SALUS_NET_OK (0), SALUS_NET_ERR_INVALID (-1), or SALUS_NET_ERR_NOT_FOUND (-8). */
int32_t salus_rt_tls_set_idle_timeout(int32_t stream_handle, int32_t idle_timeout_ms);
int32_t salus_rt_tls_close(int32_t handle);

/* HTTP/1.1 & HTTPS/mTLS client/server helpers (CL-09 mandatory timeouts).
 * ca_pem may be a PEM bundle path or "@system" (SALUS_TLS_SYSTEM_CA_SENTINEL) to opt into OS CA roots. */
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

int32_t salus_rt_http_request_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms);

int32_t salus_rt_https_request_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t timeout_ms);

/* Explicit TLS profile variant of https_request_ex (SALUS_TLS_PROFILE_TLS13 or SALUS_TLS_PROFILE_TLS12_MIN). */
int32_t salus_rt_https_request_profile(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms);

/* Bounded HTTPS/mTLS request accepting an optional bearer token (zeroized on wire buffer drop)
 * and caller-specified pre-allocation response header/body limits (e.g. W03 8 KiB / 1 MiB). */
int32_t salus_rt_https_request_bounded_secret(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* bearer_token_secret,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t max_header_bytes,
    int32_t max_response_body_bytes,
    int32_t timeout_ms);

int32_t salus_rt_http_response_status(int32_t resp_handle);
const char* salus_rt_http_response_body(int32_t resp_handle);
const char* salus_rt_http_response_header(int32_t resp_handle, const char* name);
const char* salus_rt_http_response_headers(int32_t resp_handle);
int32_t salus_rt_http_response_body_len(int32_t resp_handle);
const char* salus_rt_http_response_body_hex(int32_t resp_handle);
int32_t salus_rt_http_response_close(int32_t resp_handle);
/* Returns count of currently open HTTP/HTTPS response handle slots. */
int32_t salus_rt_http_response_active_count(void);

/* Sends an HTTP/1.1 response on tls_stream_handle. Empty/NULL content_type defaults to
 * "application/json"; NULL body defaults to "". Returns bytes written (> 0) or negative status. */
int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms);

int32_t salus_rt_http_send_response_ex(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_NET_H */
