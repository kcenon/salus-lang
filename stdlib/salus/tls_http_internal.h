/* Internal shared declarations for the modularized Salus TLS/HTTP C99 shim.
 * Supports both unity builds (via tls_http_shim.c with SALUS_NET_UNITY_BUILD),
 * parser-only fuzzer builds (SALUS_NET_PARSER_ONLY), and standalone C99 compilation.
 */
#ifndef SALUS_TLS_HTTP_INTERNAL_H
#define SALUS_TLS_HTTP_INTERNAL_H

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef SALUS_NET_UNITY_BUILD
#define SALUS_NET_INTERNAL static
#else
#define SALUS_NET_INTERNAL
#endif

#define MAX_TIMEOUT_MS SALUS_NET_MAX_TIMEOUT_MS
#define MAX_IO_BYTES SALUS_NET_MAX_IO_BYTES

#ifndef SALUS_RESOLVE_GETADDRINFO
#define SALUS_RESOLVE_GETADDRINFO getaddrinfo
#endif

typedef struct {
    char* name;
    char* value;
} HttpHeaderPair;

SALUS_NET_INTERNAL void free_header_pairs(HttpHeaderPair* headers, size_t count);
SALUS_NET_INTERNAL void secure_zero_mem(void* ptr, size_t len);
SALUS_NET_INTERNAL char* dup_range(const char* s, size_t len);
SALUS_NET_INTERNAL int has_crlf_or_ctl(const char* s, int forbid_space);
SALUS_NET_INTERNAL int validate_utf8_stream_prefix(
    const unsigned char* s,
    size_t len,
    size_t* out_valid_len,
    size_t* out_pending_len);
SALUS_NET_INTERNAL int is_valid_utf8_no_nul(const unsigned char* s, size_t len);
SALUS_NET_INTERNAL int decode_hex_bytes(const char* hex, uint8_t** out_bytes, size_t* out_len);
SALUS_NET_INTERNAL const char* find_crlfcrlf_span(const char* s, size_t len);
SALUS_NET_INTERNAL int parse_host_target(
    const char* raw_host,
    char* bare_buf,
    size_t bare_cap,
    char* ip_buf,
    size_t ip_cap,
    int* out_is_ip,
    int* out_is_ipv6);

#if !defined(SALUS_NET_PARSER_ONLY)
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#define MAX_TLS_SLOTS 64
#define MAX_RESP_SLOTS 64

typedef struct {
    int in_use;
    int closing;
    int active_ops;
    uint32_t gen;
    int is_listener;
    int fd;
    int port;
    SSL_CTX* ctx;
    SSL* ssl;
    unsigned char utf8_carry[4];
    size_t utf8_carry_len;
    char proto[32];
    int32_t idle_timeout_ms;
    int64_t last_activity_ms;
    int idle_expired;
} TlsSlot;

typedef struct {
    int in_use;
    uint32_t gen;
    int32_t status;
    uint8_t* body_bytes;
    size_t body_len;
    int body_is_utf8;
    char* body_text;
    HttpHeaderPair* headers;
    size_t header_count;
    char* headers_crlf;
} HttpRespSlot;

typedef struct {
    char* ret_buf;
    size_t ret_buf_cap;
    int32_t read_bytes_handle;
    char* read_bytes_hex;
    size_t read_bytes_hex_len;
    int32_t read_str_handle;
    char* read_str_buf;
    size_t read_str_len;
} SalusNetTlsState;

#ifndef SALUS_NET_UNITY_BUILD
extern TlsSlot g_tls[MAX_TLS_SLOTS];
extern pthread_mutex_t g_tls_io_mu[MAX_TLS_SLOTS];
extern HttpRespSlot g_resp[MAX_RESP_SLOTS];
extern pthread_mutex_t g_net_mu;
extern pthread_key_t g_net_tls_key;
extern pthread_once_t g_net_tls_once;
extern int g_net_tls_ready;
#endif

SALUS_NET_INTERNAL int64_t monotonic_now_ms(void);
SALUS_NET_INTERNAL int is_method_head(const char* method);
SALUS_NET_INTERNAL const char* http_reason_phrase(int32_t code);
SALUS_NET_INTERNAL char* net_alloc_thread_local(size_t size);
SALUS_NET_INTERNAL const char* net_copy_thread_local(const char* src);
SALUS_NET_INTERNAL void net_clear_thread_local_ret(void);
SALUS_NET_INTERNAL TlsSlot* get_tls_slot_locked(int32_t handle);
SALUS_NET_INTERNAL void release_tls_op_and_maybe_free(int32_t handle);
SALUS_NET_INTERNAL HttpRespSlot* get_resp_slot_locked(int32_t handle);
SALUS_NET_INTERNAL int valid_timeout(int32_t timeout_ms);
SALUS_NET_INTERNAL int poll_fd_deadline(int fd, short events, int64_t deadline_ms);
SALUS_NET_INTERNAL int32_t ssl_write_all_deadline(SSL* ssl, int fd, const char* data, size_t total, int64_t deadline_ms);
SALUS_NET_INTERNAL int drive_ssl_read_once_deadline(
    SSL* ssl,
    int fd,
    char* buf,
    int max_len,
    int64_t deadline_ms,
    int* out_timed_out,
    int* out_clean_eof);
SALUS_NET_INTERNAL int tcp_connect_deadline(const char* host, int32_t port, int64_t deadline_ms);
SALUS_NET_INTERNAL void free_resp_payload(
    uint8_t* body_bytes,
    size_t body_len,
    char* body_text,
    HttpHeaderPair* headers,
    size_t header_count,
    char* headers_crlf);
SALUS_NET_INTERNAL int alloc_resp_slot_ex(
    int32_t status,
    uint8_t* body_bytes,
    size_t body_len,
    int body_is_utf8,
    HttpHeaderPair* headers,
    size_t header_count,
    char* headers_crlf);
SALUS_NET_INTERNAL int32_t tls_connect_deadline(
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int64_t deadline_ms);
SALUS_NET_INTERNAL int32_t tls_write_bytes_deadline(
    int32_t stream_handle,
    const char* data,
    size_t total,
    int32_t timeout_ms);
#endif /* !SALUS_NET_PARSER_ONLY */

#endif /* SALUS_TLS_HTTP_INTERNAL_H */
