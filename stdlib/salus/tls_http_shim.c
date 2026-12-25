/* Standalone POSIX + OpenSSL 3 implementation of runtime/abi/salus_rt_net.h.
 * Enforces TLS 1.3 minimum by default, strict peer certificate verification,
 * optional mTLS client certificate authentication, and CL-09 mandatory timeouts.
 *
 * Compile and link with Salus native builds via:
 *   cc -O2 -Iruntime/abi -c stdlib/salus/tls_http_shim.c -o tls_http_shim.o
 *   salus build --link-arg tls_http_shim.o --link-lib ssl --link-lib crypto ...
 */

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

#if !defined(SALUS_NET_PARSER_ONLY)
static int64_t monotonic_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int is_method_head(const char* method) {
    if (!method) return 0;
    return (method[0] == 'H' || method[0] == 'h') &&
           (method[1] == 'E' || method[1] == 'e') &&
           (method[2] == 'A' || method[2] == 'a') &&
           (method[3] == 'D' || method[3] == 'd') &&
           method[4] == '\0';
}

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#define MAX_TLS_SLOTS 64
#define MAX_RESP_SLOTS 64
#endif

#define MAX_TIMEOUT_MS SALUS_NET_MAX_TIMEOUT_MS
#define MAX_IO_BYTES SALUS_NET_MAX_IO_BYTES

typedef struct {
    char* name;
    char* value;
} HttpHeaderPair;

static void free_header_pairs(HttpHeaderPair* headers, size_t count) {
    if (!headers) return;
    for (size_t i = 0; i < count; ++i) {
        free(headers[i].name);
        free(headers[i].value);
    }
    free(headers);
}

static char* dup_range(const char* s, size_t len) {
    char* out = (char*)malloc(len + 1u);
    if (!out) return NULL;
    if (len > 0u) memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static int has_crlf_or_ctl(const char* s, int forbid_space) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p == '\r' || *p == '\n' || *p < 0x20 || *p == 0x7F) return 1;
        if (forbid_space && (*p == ' ' || *p == '\t')) return 1;
    }
    return 0;
}

static int validate_utf8_stream_prefix(
    const unsigned char* s,
    size_t len,
    size_t* out_valid_len,
    size_t* out_pending_len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c == 0x00) return 0;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return 0;
        size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        size_t avail = len - i;
        size_t check = (avail < w) ? avail : w;
        for (size_t k = 1; k < check; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return 0;
        }
        if (check >= 2u) {
            unsigned char second = s[i + 1];
            if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
                (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
                return 0;
            }
        }
        if (avail < w) {
            *out_valid_len = i;
            *out_pending_len = avail;
            return 1;
        }
        i += w;
    }
    *out_valid_len = len;
    *out_pending_len = 0;
    return 1;
}

static int is_valid_utf8_no_nul(const unsigned char* s, size_t len) {
    size_t valid_len = 0;
    size_t pending_len = 0;
    return validate_utf8_stream_prefix(s, len, &valid_len, &pending_len) && pending_len == 0;
}

static int hex_nibble_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static int decode_hex_bytes(const char* hex, uint8_t** out_bytes, size_t* out_len) {
    if (!out_bytes || !out_len) return SALUS_NET_ERR_INVALID;
    *out_bytes = NULL;
    *out_len = 0u;
    if (!hex || hex[0] == '\0') return SALUS_NET_OK;
    size_t hlen = strlen(hex);
    if ((hlen % 2u) != 0u || (hlen / 2u) > (size_t)MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t blen = hlen / 2u;
    uint8_t* raw = (uint8_t*)malloc(blen > 0u ? blen : 1u);
    if (!raw) return SALUS_NET_ERR_IO;
    for (size_t i = 0u; i < blen; ++i) {
        int hi = hex_nibble_val(hex[i * 2u]);
        int lo = hex_nibble_val(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            free(raw);
            return SALUS_NET_ERR_INVALID;
        }
        raw[i] = (uint8_t)(((unsigned int)hi << 4) | (unsigned int)lo);
    }
    *out_bytes = raw;
    *out_len = blen;
    return SALUS_NET_OK;
}

static const char* find_crlfcrlf_span(const char* s, size_t len) {
    if (!s || len < 4u) return NULL;
    for (size_t i = 0u; i + 4u <= len; ++i) {
        if (s[i] == '\r' && s[i + 1u] == '\n' && s[i + 2u] == '\r' && s[i + 3u] == '\n') {
            return s + i;
        }
    }
    return NULL;
}

#if !defined(SALUS_NET_PARSER_ONLY)
static const char* http_reason_phrase(int32_t code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        default:  return "Status";
    }
}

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
    int32_t read_bytes_handle;
    char* read_bytes_hex;
    size_t read_bytes_hex_len;
    int32_t read_str_handle;
    char* read_str_buf;
    size_t read_str_len;
} SalusNetTlsState;

static void clear_net_tls_bytes(SalusNetTlsState* st) {
    if (!st) return;
    free(st->read_bytes_hex);
    st->read_bytes_hex = NULL;
    st->read_bytes_hex_len = 0u;
    st->read_bytes_handle = 0;
}

static void clear_net_tls_str(SalusNetTlsState* st) {
    if (!st) return;
    free(st->read_str_buf);
    st->read_str_buf = NULL;
    st->read_str_len = 0u;
    st->read_str_handle = 0;
}

static void net_tls_state_free(void* ptr) {
    SalusNetTlsState* st = (SalusNetTlsState*)ptr;
    if (!st) return;
    free(st->ret_buf);
    clear_net_tls_bytes(st);
    clear_net_tls_str(st);
    free(st);
}

static TlsSlot g_tls[MAX_TLS_SLOTS];
static pthread_mutex_t g_tls_io_mu[MAX_TLS_SLOTS];
static HttpRespSlot g_resp[MAX_RESP_SLOTS];
static pthread_mutex_t g_net_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_net_tls_key;
static pthread_once_t g_net_tls_once = PTHREAD_ONCE_INIT;
static int g_net_tls_ready = 0;

static void net_tls_key_init(void) {
    if (pthread_key_create(&g_net_tls_key, net_tls_state_free) == 0) {
        g_net_tls_ready = 1;
    }
    for (int i = 0; i < MAX_TLS_SLOTS; ++i) {
        (void)pthread_mutex_init(&g_tls_io_mu[i], NULL);
    }
}

static void ensure_net_init(void) {
    (void)pthread_once(&g_net_tls_once, net_tls_key_init);
}

static SalusNetTlsState* get_net_tls_state(int create) {
    ensure_net_init();
    if (!g_net_tls_ready) return NULL;
    SalusNetTlsState* st = (SalusNetTlsState*)pthread_getspecific(g_net_tls_key);
    if (!st && create) {
        st = (SalusNetTlsState*)calloc(1u, sizeof(SalusNetTlsState));
        if (!st) return NULL;
        if (pthread_setspecific(g_net_tls_key, st) != 0) {
            free(st);
            return NULL;
        }
    }
    return st;
}

static char* net_alloc_thread_local(size_t size) {
    SalusNetTlsState* st = get_net_tls_state(1);
    if (!st) return NULL;
    char* copy = (char*)malloc(size);
    if (!copy) return NULL;
    free(st->ret_buf);
    st->ret_buf = copy;
    return copy;
}

static const char* net_copy_thread_local(const char* src) {
    if (!src || src[0] == '\0') return "";
    size_t len = strlen(src);
    char* copy = net_alloc_thread_local(len + 1u);
    if (!copy) return "";
    memcpy(copy, src, len + 1u);
    return copy;
}

static int32_t encode_net_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static TlsSlot* get_tls_slot_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_TLS_SLOTS || gen == 0) return NULL;
    return (g_tls[idx].in_use && !g_tls[idx].closing && g_tls[idx].gen == gen) ? &g_tls[idx] : NULL;
}

static TlsSlot* get_tls_slot_raw_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_TLS_SLOTS || gen == 0) return NULL;
    return (g_tls[idx].in_use && g_tls[idx].gen == gen) ? &g_tls[idx] : NULL;
}

static void detach_tls_slot_locked(TlsSlot* slot, SSL** out_ssl, int* out_fd, SSL_CTX** out_ctx) {
    uint32_t prev_gen = slot->gen;
    *out_ssl = slot->ssl;
    *out_fd = slot->fd;
    *out_ctx = slot->ctx;
    memset(slot, 0, sizeof(*slot));
    slot->gen = prev_gen;
    slot->fd = -1;
}

static void free_detached_tls_resources(SSL* ssl, int fd, SSL_CTX* ctx) {
    if (ssl) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
    }
    if (fd >= 0) close(fd);
    if (ctx) SSL_CTX_free(ctx);
}

static void release_tls_op_and_maybe_free(int32_t handle) {
    SSL* ssl = NULL;
    int fd = -1;
    SSL_CTX* ctx = NULL;
    int should_free = 0;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_raw_locked(handle);
    if (slot) {
        if (slot->active_ops > 0) slot->active_ops -= 1;
        if (slot->closing && slot->active_ops == 0) {
            detach_tls_slot_locked(slot, &ssl, &fd, &ctx);
            should_free = 1;
        }
    }
    pthread_mutex_unlock(&g_net_mu);
    if (should_free) {
        free_detached_tls_resources(ssl, fd, ctx);
    }
}

static HttpRespSlot* get_resp_slot_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_RESP_SLOTS || gen == 0) return NULL;
    return (g_resp[idx].in_use && g_resp[idx].gen == gen) ? &g_resp[idx] : NULL;
}

static int valid_timeout(int32_t timeout_ms) {
    return timeout_ms >= 1 && timeout_ms <= MAX_TIMEOUT_MS;
}

static void configure_nonblocking_socket(int fd) {
#if defined(SIGPIPE)
    (void)signal(SIGPIPE, SIG_IGN);
#endif
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

static int poll_fd_deadline(int fd, short events, int64_t deadline_ms) {
    for (;;) {
        int64_t rem = deadline_ms - monotonic_now_ms();
        if (rem <= 0) return SALUS_NET_ERR_TIMEOUT;
        if (rem > (int64_t)MAX_TIMEOUT_MS) rem = (int64_t)MAX_TIMEOUT_MS;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, (int)rem);
        if (rc == 0) return SALUS_NET_ERR_TIMEOUT;
        if (rc < 0) {
            if (errno == EINTR) continue;
            return SALUS_NET_ERR_IO;
        }
        return SALUS_NET_OK;
    }
}

static int drive_ssl_handshake_deadline(SSL* ssl, int fd, int is_accept, int64_t deadline_ms) {
    configure_nonblocking_socket(fd);
    for (;;) {
        if (deadline_ms - monotonic_now_ms() <= 0) {
            return SALUS_NET_ERR_TIMEOUT;
        }
        ERR_clear_error();
        errno = 0;
        int r = is_accept ? SSL_accept(ssl) : SSL_connect(ssl);
        if (r == 1) return SALUS_NET_OK;
        int err = SSL_get_error(ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            short ev = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
            int prc = poll_fd_deadline(fd, ev, deadline_ms);
            if (prc == SALUS_NET_ERR_TIMEOUT) return SALUS_NET_ERR_TIMEOUT;
            if (prc != SALUS_NET_OK) return SALUS_NET_ERR_TLS_HANDSHAKE;
            continue;
        }
        if (err == SSL_ERROR_SYSCALL && r < 0 && errno == EINTR) {
            continue;
        }
        if (!is_accept && SSL_get_verify_result(ssl) != X509_V_OK) {
            return SALUS_NET_ERR_TLS_VERIFY;
        }
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
}

static int32_t ssl_write_all_deadline(SSL* ssl, int fd, const char* data, size_t total, int64_t deadline_ms) {
    if (total > (size_t)MAX_IO_BYTES) return SALUS_NET_ERR_INVALID;
    size_t sent = 0;
    while (sent < total) {
        size_t rem_bytes = total - sent;
        int chunk = (int)(rem_bytes > 65536u ? 65536u : rem_bytes);
        for (;;) {
            if (deadline_ms - monotonic_now_ms() <= 0) return SALUS_NET_ERR_TIMEOUT;
            ERR_clear_error();
            errno = 0;
            int n = SSL_write(ssl, data + sent, chunk);
            if (n > 0) {
                sent += (size_t)n;
                break;
            }
            int ssl_err = SSL_get_error(ssl, n);
            if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ) {
                short ev = (ssl_err == SSL_ERROR_WANT_WRITE) ? POLLOUT : POLLIN;
                int prc = poll_fd_deadline(fd, ev, deadline_ms);
                if (prc != SALUS_NET_OK) return prc;
                continue;
            }
            if (ssl_err == SSL_ERROR_SYSCALL && n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
                    int prc = poll_fd_deadline(fd, POLLOUT, deadline_ms);
                    if (prc != SALUS_NET_OK) return prc;
                    continue;
                }
            }
            return SALUS_NET_ERR_IO;
        }
    }
    return (int32_t)sent;
}

static int drive_ssl_read_once_deadline(
    SSL* ssl,
    int fd,
    char* buf,
    int max_len,
    int64_t deadline_ms,
    int* out_timed_out,
    int* out_clean_eof) {
    if (out_timed_out) *out_timed_out = 0;
    if (out_clean_eof) *out_clean_eof = 0;
    for (;;) {
        if (deadline_ms - monotonic_now_ms() <= 0) {
            if (out_timed_out) *out_timed_out = 1;
            return -1;
        }
        ERR_clear_error();
        errno = 0;
        int n = SSL_read(ssl, buf, max_len);
        if (n > 0) return n;
        int ssl_err = SSL_get_error(ssl, n);
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            if (out_clean_eof) *out_clean_eof = 1;
            return 0;
        }
        if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
            short ev = (ssl_err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
            int prc = poll_fd_deadline(fd, ev, deadline_ms);
            if (prc == SALUS_NET_ERR_TIMEOUT) {
                if (out_timed_out) *out_timed_out = 1;
                return -1;
            }
            if (prc != SALUS_NET_OK) return -1;
            continue;
        }
        if (ssl_err == SSL_ERROR_SYSCALL) {
            if (n == 0 && errno == 0) {
                return 0;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)) {
                int prc = poll_fd_deadline(fd, POLLIN, deadline_ms);
                if (prc == SALUS_NET_ERR_TIMEOUT) {
                    if (out_timed_out) *out_timed_out = 1;
                    return -1;
                }
                if (prc != SALUS_NET_OK) return -1;
                continue;
            }
            return -1;
        }
#ifdef SSL_R_UNEXPECTED_EOF_WHILE_READING
        if (ssl_err == SSL_ERROR_SSL &&
            ERR_GET_REASON(ERR_peek_error()) == SSL_R_UNEXPECTED_EOF_WHILE_READING) {
            ERR_clear_error();
            return 0;
        }
#endif
        return -1;
    }
}
#endif /* !SALUS_NET_PARSER_ONLY */

static int parse_host_target(
    const char* raw_host,
    char* bare_buf,
    size_t bare_cap,
    char* ip_buf,
    size_t ip_cap,
    int* out_is_ip,
    int* out_is_ipv6) {
    if (!raw_host || raw_host[0] == '\0' || !bare_buf || bare_cap < 4 || !ip_buf || ip_cap < 4) {
        return 0;
    }
    size_t n = strlen(raw_host);
    const char* start = raw_host;
    size_t len = n;
    int bracketed = 0;
    if (raw_host[0] == '[') {
        if (n <= 2 || raw_host[n - 1] != ']') return 0;
        start = raw_host + 1;
        len = n - 2;
        bracketed = 1;
    } else if (strchr(raw_host, '[') != NULL || strchr(raw_host, ']') != NULL) {
        return 0;
    }
    if (len == 0 || len >= bare_cap) return 0;
    memcpy(bare_buf, start, len);
    bare_buf[len] = '\0';
    if (strchr(bare_buf, '[') != NULL || strchr(bare_buf, ']') != NULL) return 0;

    const char* pct = strchr(bare_buf, '%');
    size_t ip_len = pct ? (size_t)(pct - bare_buf) : len;
    if (pct && pct[1] == '\0') return 0;
    if (ip_len == 0 || ip_len >= ip_cap) return 0;
    memcpy(ip_buf, bare_buf, ip_len);
    ip_buf[ip_len] = '\0';

    struct in_addr ipv4;
    struct in6_addr ipv6;
    if (!bracketed && !pct && inet_pton(AF_INET, ip_buf, &ipv4) == 1) {
        if (out_is_ip) *out_is_ip = 1;
        if (out_is_ipv6) *out_is_ipv6 = 0;
        return 1;
    }
    if (inet_pton(AF_INET6, ip_buf, &ipv6) == 1) {
        if (out_is_ip) *out_is_ip = 1;
        if (out_is_ipv6) *out_is_ipv6 = 1;
        return 1;
    }
    if (bracketed || pct || strchr(bare_buf, ':') != NULL) {
        return 0;
    }
    if (out_is_ip) *out_is_ip = 0;
    if (out_is_ipv6) *out_is_ipv6 = 0;
    return 1;
}

#if !defined(SALUS_NET_PARSER_ONLY)
static int tcp_connect_deadline(const char* host, int32_t port, int64_t deadline_ms) {
    if (!host || host[0] == '\0' || port < 1 || port > 65535) {
        return SALUS_NET_ERR_INVALID;
    }
    char bare_host[512];
    char ip_only[512];
    if (!parse_host_target(host, bare_host, sizeof(bare_host), ip_only, sizeof(ip_only), NULL, NULL)) {
        return SALUS_NET_ERR_INVALID;
    }
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;

    struct addrinfo* res = NULL;
    if (getaddrinfo(bare_host, port_str, &hints, &res) != 0 || !res) {
        return SALUS_NET_ERR_CONNECT;
    }

    int fd = -1;
    int timed_out = 0;
    for (struct addrinfo* p = res; p != NULL; p = p->ai_next) {
        if (deadline_ms - monotonic_now_ms() <= 0) {
            timed_out = 1;
            break;
        }
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        configure_nonblocking_socket(fd);

        int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            int wrc = poll_fd_deadline(fd, POLLOUT, deadline_ms);
            if (wrc != SALUS_NET_OK) {
                close(fd);
                fd = -1;
                if (wrc == SALUS_NET_ERR_TIMEOUT) {
                    timed_out = 1;
                    break;
                }
                continue;
            }
            int err = 0;
            socklen_t len = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
                close(fd);
                fd = -1;
                continue;
            }
            rc = 0;
        }
        if (rc == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0) return fd;
    return timed_out ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_CONNECT;
}

static int32_t apply_tls_profile(SSL_CTX* ctx, int32_t tls_profile) {
    const char* keylog = getenv("SSLKEYLOGFILE");
    if (keylog && keylog[0] != '\0') {
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    int min_ver = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN) ? TLS1_2_VERSION : TLS1_3_VERSION;
    if (!SSL_CTX_set_min_proto_version(ctx, min_ver)) return SALUS_NET_ERR_TLS_HANDSHAKE;
    if (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN &&
        SSL_CTX_set_cipher_list(
            ctx,
            "ECDHE-ECDSA-AES256-GCM-SHA384:"
            "ECDHE-RSA-AES256-GCM-SHA384:"
            "ECDHE-ECDSA-CHACHA20-POLY1305:"
            "ECDHE-RSA-CHACHA20-POLY1305:"
            "ECDHE-ECDSA-AES128-GCM-SHA256:"
            "ECDHE-RSA-AES128-GCM-SHA256") != 1) {
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    (void)SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE);
    return SALUS_NET_OK;
}

static int alloc_tls_slot_locked(TlsSlot** out_slot) {
    for (int i = 0; i < MAX_TLS_SLOTS; ++i) {
        if (!g_tls[i].in_use) {
            uint32_t next_gen = (g_tls[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            memset(&g_tls[i], 0, sizeof(g_tls[i]));
            g_tls[i].in_use = 1;
            g_tls[i].gen = next_gen;
            g_tls[i].fd = -1;
            if (out_slot) *out_slot = &g_tls[i];
            return encode_net_handle(i, next_gen);
        }
    }
    return SALUS_NET_ERR_FULL;
}

static void free_resp_payload(
    uint8_t* body_bytes,
    char* body_text,
    HttpHeaderPair* headers,
    size_t header_count,
    char* headers_crlf) {
    free(body_bytes);
    free(body_text);
    free_header_pairs(headers, header_count);
    free(headers_crlf);
}

static int alloc_resp_slot_ex(
    int32_t status,
    uint8_t* body_bytes,
    size_t body_len,
    int body_is_utf8,
    HttpHeaderPair* headers,
    size_t header_count,
    char* headers_crlf) {
    char* body_text = NULL;
    if (body_is_utf8) {
        body_text = (char*)malloc(body_len + 1u);
        if (!body_text) {
            free_resp_payload(body_bytes, NULL, headers, header_count, headers_crlf);
            return SALUS_NET_ERR_IO;
        }
        if (body_len > 0u) memcpy(body_text, body_bytes, body_len);
        body_text[body_len] = '\0';
    }
    pthread_mutex_lock(&g_net_mu);
    for (int i = 0; i < MAX_RESP_SLOTS; ++i) {
        if (!g_resp[i].in_use) {
            uint32_t next_gen = (g_resp[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            g_resp[i].in_use = 1;
            g_resp[i].gen = next_gen;
            g_resp[i].status = status;
            g_resp[i].body_bytes = body_bytes;
            g_resp[i].body_len = body_len;
            g_resp[i].body_is_utf8 = body_is_utf8;
            g_resp[i].body_text = body_text;
            g_resp[i].headers = headers;
            g_resp[i].header_count = header_count;
            g_resp[i].headers_crlf = headers_crlf;
            int32_t h = encode_net_handle(i, next_gen);
            pthread_mutex_unlock(&g_net_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_net_mu);
    free_resp_payload(body_bytes, body_text, headers, header_count, headers_crlf);
    return SALUS_NET_ERR_FULL;
}

const char* salus_rt_net_backend_name(void) {
    return "standalone-openssl";
}

int32_t salus_rt_tls_listen(
    const char* host,
    int32_t port,
    const char* cert_pem,
    const char* key_pem,
    const char* client_ca_pem,
    int32_t tls_profile) {
    if (!host || !cert_pem || !key_pem || host[0] == '\0' || cert_pem[0] == '\0' || key_pem[0] == '\0' ||
        port < 0 || port > 65535) {
        return SALUS_NET_ERR_INVALID;
    }
    char bare_host[512];
    char ip_only[512];
    if (!parse_host_target(host, bare_host, sizeof(bare_host), ip_only, sizeof(ip_only), NULL, NULL)) {
        return SALUS_NET_ERR_INVALID;
    }

    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
    int32_t prof_rc = apply_tls_profile(ctx, tls_profile);
    if (prof_rc != SALUS_NET_OK) {
        SSL_CTX_free(ctx);
        return prof_rc;
    }
    if (SSL_CTX_use_certificate_chain_file(ctx, cert_pem) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key_pem, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    if (client_ca_pem && client_ca_pem[0] != '\0') {
        if (SSL_CTX_load_verify_locations(ctx, client_ca_pem, NULL) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo* res = NULL;
    if (getaddrinfo(bare_host, port_str, &hints, &res) != 0 || !res) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_CONNECT;
    }

    int fd = -1;
    for (struct addrinfo* p = res; p != NULL; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        int yes = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(fd, p->ai_addr, p->ai_addrlen) == 0 && listen(fd, 16) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_CONNECT;
    }
    configure_nonblocking_socket(fd);

    struct sockaddr_storage bound;
    socklen_t bound_len = sizeof(bound);
    int actual_port = port;
    if (getsockname(fd, (struct sockaddr*)&bound, &bound_len) != 0) {
        close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_CONNECT;
    }
    if (bound.ss_family == AF_INET) {
        actual_port = ntohs(((struct sockaddr_in*)&bound)->sin_port);
    } else if (bound.ss_family == AF_INET6) {
        actual_port = ntohs(((struct sockaddr_in6*)&bound)->sin6_port);
    }

    ensure_net_init();
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = NULL;
    int handle = alloc_tls_slot_locked(&slot);
    if (handle < 1) {
        pthread_mutex_unlock(&g_net_mu);
        close(fd);
        SSL_CTX_free(ctx);
        return handle;
    }
    slot->is_listener = 1;
    slot->fd = fd;
    slot->port = actual_port;
    slot->ctx = ctx;
    pthread_mutex_unlock(&g_net_mu);
    return handle;
}

int32_t salus_rt_tls_listener_port(int32_t listener_handle) {
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(listener_handle);
    int32_t rc = (slot && slot->is_listener) ? slot->port : SALUS_NET_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_net_mu);
    return rc;
}

int32_t salus_rt_tls_accept(int32_t listener_handle, int32_t timeout_ms) {
    if (!valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    ensure_net_init();
    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* lslot = get_tls_slot_locked(listener_handle);
    if (!lslot || !lslot->is_listener) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int lfd = lslot->fd;
    SSL_CTX* lctx = lslot->ctx;
    lslot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);

    int cfd = -1;
    for (;;) {
        int wrc = poll_fd_deadline(lfd, POLLIN, deadline_ms);
        if (wrc != SALUS_NET_OK) {
            release_tls_op_and_maybe_free(listener_handle);
            return wrc;
        }
        cfd = accept(lfd, NULL, NULL);
        if (cfd >= 0) break;
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
            if (deadline_ms - monotonic_now_ms() <= 0) {
                release_tls_op_and_maybe_free(listener_handle);
                return SALUS_NET_ERR_TIMEOUT;
            }
            continue;
        }
        release_tls_op_and_maybe_free(listener_handle);
        return SALUS_NET_ERR_IO;
    }

    configure_nonblocking_socket(cfd);

    SSL* ssl = SSL_new(lctx);
    if (!ssl) {
        close(cfd);
        release_tls_op_and_maybe_free(listener_handle);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    SSL_set_fd(ssl, cfd);
    int hs_rc = drive_ssl_handshake_deadline(ssl, cfd, 1, deadline_ms);
    if (hs_rc != SALUS_NET_OK) {
        SSL_free(ssl);
        close(cfd);
        release_tls_op_and_maybe_free(listener_handle);
        return hs_rc;
    }
    release_tls_op_and_maybe_free(listener_handle);

    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = NULL;
    int handle = alloc_tls_slot_locked(&slot);
    if (handle < 1) {
        pthread_mutex_unlock(&g_net_mu);
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(cfd);
        return handle;
    }
    slot->is_listener = 0;
    slot->fd = cfd;
    slot->ssl = ssl;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
    pthread_mutex_unlock(&g_net_mu);
    return handle;
}

static int32_t tls_connect_deadline(
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int64_t deadline_ms) {
    char bare_host[512];
    char ip_only[512];
    int is_ip = 0;
    if (!parse_host_target(host, bare_host, sizeof(bare_host), ip_only, sizeof(ip_only), &is_ip, NULL)) {
        return SALUS_NET_ERR_INVALID;
    }
    int has_cert = (client_cert_pem && client_cert_pem[0] != '\0');
    int has_key = (client_key_pem && client_key_pem[0] != '\0');
    if (has_cert != has_key) {
        return SALUS_NET_ERR_INVALID;
    }
    ensure_net_init();
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
    int32_t prof_rc = apply_tls_profile(ctx, tls_profile);
    if (prof_rc != SALUS_NET_OK) {
        SSL_CTX_free(ctx);
        return prof_rc;
    }
    int ca_ok = (strcmp(ca_pem, SALUS_TLS_SYSTEM_CA_SENTINEL) == 0)
        ? SSL_CTX_set_default_verify_paths(ctx)
        : SSL_CTX_load_verify_locations(ctx, ca_pem, NULL);
    if (ca_ok != 1) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

    if (has_cert && has_key) {
        if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
    }

    int fd = tcp_connect_deadline(bare_host, port, deadline_ms);
    if (fd < 0) {
        SSL_CTX_free(ctx);
        return fd;
    }

    SSL* ssl = SSL_new(ctx);
    if (!ssl) {
        close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    SSL_set_fd(ssl, fd);
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    if (!param) {
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }
    if (is_ip) {
        /* RFC 6066 section 3 forbids literal IPv4/IPv6 addresses in TLS SNI HostName. */
        if (X509_VERIFY_PARAM_set1_ip_asc(param, ip_only) != 1) {
            SSL_free(ssl);
            close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
    } else {
        if (SSL_set_tlsext_host_name(ssl, bare_host) != 1 ||
            X509_VERIFY_PARAM_set1_host(param, bare_host, 0) != 1) {
            SSL_free(ssl);
            close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
    }

    int hs_rc = drive_ssl_handshake_deadline(ssl, fd, 0, deadline_ms);
    if (hs_rc != SALUS_NET_OK) {
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return hs_rc;
    }
    if (SSL_get_verify_result(ssl) != X509_V_OK) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }

    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = NULL;
    int handle = alloc_tls_slot_locked(&slot);
    if (handle < 1) {
        pthread_mutex_unlock(&g_net_mu);
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return handle;
    }
    slot->is_listener = 0;
    slot->fd = fd;
    slot->ctx = ctx;
    slot->ssl = ssl;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
    pthread_mutex_unlock(&g_net_mu);
    return handle;
}

int32_t salus_rt_tls_connect(
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms) {
    if (!host || host[0] == '\0' || !ca_pem || ca_pem[0] == '\0' ||
        port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    return tls_connect_deadline(host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline_ms);
}

static int32_t tls_write_bytes_deadline(
    int32_t stream_handle,
    const char* data,
    size_t total,
    int32_t timeout_ms) {
    if (!data && total > 0u) return SALUS_NET_ERR_INVALID;
    if (!valid_timeout(timeout_ms) || total > (size_t)MAX_IO_BYTES) return SALUS_NET_ERR_INVALID;
    ensure_net_init();
    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int idx = (stream_handle & 0xFF) - 1;
    int fd = slot->fd;
    SSL* ssl = slot->ssl;
    slot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);

    pthread_mutex_lock(&g_tls_io_mu[idx]);
    int32_t rc = ssl_write_all_deadline(ssl, fd, data ? data : "", total, deadline_ms);
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream_handle);
    return rc;
}

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms) {
    if (!data || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    size_t total = strlen(data);
    return tls_write_bytes_deadline(stream_handle, data, total, timeout_ms);
}

int32_t salus_rt_tls_write_bytes_hex(int32_t stream_handle, const char* hex_bytes, int32_t timeout_ms) {
    if (!hex_bytes || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    uint8_t* raw = NULL;
    size_t total = 0u;
    int32_t drc = decode_hex_bytes(hex_bytes, &raw, &total);
    if (drc != SALUS_NET_OK) return drc;
    int32_t rc = tls_write_bytes_deadline(stream_handle, (const char*)raw, total, timeout_ms);
    free(raw);
    return rc;
}

static char* encode_hex_alloc(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    char* out = (char*)malloc(len * 2u + 1u);
    if (!out) return NULL;
    for (size_t i = 0u; i < len; ++i) {
        out[i * 2u] = kHex[(data[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = kHex[data[i] & 0x0Fu];
    }
    out[len * 2u] = '\0';
    return out;
}

int32_t salus_rt_tls_read_bytes_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    SalusNetTlsState* st = get_net_tls_state(1);
    if (st) clear_net_tls_bytes(st);
    if (!valid_timeout(timeout_ms) || max_bytes < 1 || max_bytes > MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    if (!st) return SALUS_NET_ERR_IO;
    int64_t deadline = monotonic_now_ms() + (int64_t)timeout_ms;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int idx = (stream_handle & 0xFF) - 1;
    int fd = slot->fd;
    SSL* ssl = slot->ssl;
    slot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);

    pthread_mutex_lock(&g_tls_io_mu[idx]);

    /* Drain any buffered partial UTF-8 bytes left by prior read_str calls before reading wire bytes. */
    pthread_mutex_lock(&g_net_mu);
    slot = get_tls_slot_raw_locked(stream_handle);
    if (!slot || slot->closing) {
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    if (slot->utf8_carry_len > 0u) {
        size_t avail = slot->utf8_carry_len;
        size_t take = avail < (size_t)max_bytes ? avail : (size_t)max_bytes;
        uint8_t tmp_carry[4];
        memcpy(tmp_carry, slot->utf8_carry, take);
        if (avail > take) {
            memmove(slot->utf8_carry, slot->utf8_carry + take, avail - take);
        }
        slot->utf8_carry_len = avail - take;
        char* hex = encode_hex_alloc(tmp_carry, take);
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        if (!hex) return SALUS_NET_ERR_IO;
        st->read_bytes_handle = stream_handle;
        st->read_bytes_hex = hex;
        st->read_bytes_hex_len = take * 2u;
        return (int32_t)take;
    }
    pthread_mutex_unlock(&g_net_mu);

    uint8_t* buf = (uint8_t*)malloc((size_t)max_bytes);
    if (!buf) {
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return SALUS_NET_ERR_IO;
    }
    int timed_out = 0;
    int clean_eof = 0;
    int n = drive_ssl_read_once_deadline(
        ssl, fd, (char*)buf, max_bytes, deadline, &timed_out, &clean_eof);

    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream_handle);

    if (n > 0) {
        char* hex = encode_hex_alloc(buf, (size_t)n);
        free(buf);
        if (!hex) return SALUS_NET_ERR_IO;
        st->read_bytes_handle = stream_handle;
        st->read_bytes_hex = hex;
        st->read_bytes_hex_len = (size_t)n * 2u;
        return (int32_t)n;
    }
    free(buf);
    if (n == 0) return clean_eof ? 0 : SALUS_NET_ERR_IO;
    return timed_out ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
}

const char* salus_rt_tls_last_read_hex(int32_t stream_handle) {
    SalusNetTlsState* st = get_net_tls_state(0);
    if (!st || st->read_bytes_handle != stream_handle || !st->read_bytes_hex || st->read_bytes_hex_len == 0u) {
        return "";
    }
    return st->read_bytes_hex;
}

int32_t salus_rt_tls_read_str_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    SalusNetTlsState* st = get_net_tls_state(1);
    if (st) clear_net_tls_str(st);
    if (!valid_timeout(timeout_ms) || max_bytes < 1 || max_bytes > MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    if (!st) return SALUS_NET_ERR_IO;
    int64_t deadline = monotonic_now_ms() + (int64_t)timeout_ms;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int idx = (stream_handle & 0xFF) - 1;
    int fd = slot->fd;
    SSL* ssl = slot->ssl;
    slot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);

    pthread_mutex_lock(&g_tls_io_mu[idx]);

    unsigned char carry[4] = {0, 0, 0, 0};
    size_t carry_len = 0;
    pthread_mutex_lock(&g_net_mu);
    slot = get_tls_slot_raw_locked(stream_handle);
    if (!slot || slot->closing) {
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    carry_len = slot->utf8_carry_len;
    if (carry_len > 3u) carry_len = 0;
    if (carry_len > 0) memcpy(carry, slot->utf8_carry, carry_len);
    if (carry_len >= (size_t)max_bytes) {
        /* Preserve buffered UTF-8 prefix for a subsequent call with max_bytes >= 4. */
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return SALUS_NET_ERR_INVALID;
    }
    slot->utf8_carry_len = 0;
    pthread_mutex_unlock(&g_net_mu);

    char* buf = (char*)malloc((size_t)max_bytes + 1);
    if (!buf) {
        /* Restore carry on allocation failure before releasing op. */
        pthread_mutex_lock(&g_net_mu);
        slot = get_tls_slot_raw_locked(stream_handle);
        if (slot && !slot->closing && carry_len > 0) {
            memcpy(slot->utf8_carry, carry, carry_len);
            slot->utf8_carry_len = carry_len;
        }
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return SALUS_NET_ERR_IO;
    }
    if (carry_len > 0) memcpy(buf, carry, carry_len);
    size_t total = carry_len;
    size_t valid_len = 0;
    size_t pending_len = 0;
    int invalid_utf8 = 0;
    int preserve_pending_on_empty = 0;
    int saw_eof = 0;
    int saw_clean_eof = 0;
    int saw_timeout = 0;
    int saw_io_err = 0;

    while (total < (size_t)max_bytes) {
        int timed_out = 0;
        int clean_eof = 0;
        int n = drive_ssl_read_once_deadline(
            ssl, fd, buf + total, (int)((size_t)max_bytes - total), deadline, &timed_out, &clean_eof);
        if (n < 0) {
            if (timed_out) {
                saw_timeout = 1;
                preserve_pending_on_empty = 1;
            } else {
                saw_io_err = 1;
            }
            break;
        }
        if (n == 0) {
            saw_eof = 1;
            saw_clean_eof = clean_eof;
            break;
        }
        total += (size_t)n;
        if (!validate_utf8_stream_prefix((const unsigned char*)buf, total, &valid_len, &pending_len)) {
            invalid_utf8 = 1;
            valid_len = 0;
            pending_len = 0;
            preserve_pending_on_empty = 0;
            break;
        }
        if (valid_len > 0) break;
        if (total >= (size_t)max_bytes && pending_len > 0) {
            /* Caller passed max_bytes < 4 while decoding a multibyte scalar: preserve prefix. */
            preserve_pending_on_empty = 1;
            break;
        }
    }

    unsigned char next_carry[4] = {0, 0, 0, 0};
    size_t next_carry_len = 0;
    int emit_output = (!invalid_utf8 && valid_len > 0);
    int32_t status = SALUS_NET_ERR_IO;
    if (emit_output) {
        if (pending_len > 0 && pending_len <= 3u) {
            memcpy(next_carry, buf + valid_len, pending_len);
            next_carry_len = pending_len;
        }
        buf[valid_len] = '\0';
        status = (int32_t)valid_len;
    } else if (invalid_utf8) {
        status = SALUS_NET_ERR_UTF8;
    } else if (preserve_pending_on_empty && total > 0 && total <= 3u) {
        memcpy(next_carry, buf, total);
        next_carry_len = total;
        status = saw_timeout ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_INVALID;
    } else if (saw_timeout) {
        status = SALUS_NET_ERR_TIMEOUT;
    } else if (saw_eof) {
        status = !saw_clean_eof ? SALUS_NET_ERR_IO : ((total > 0u) ? SALUS_NET_ERR_UTF8 : 0);
    } else if (saw_io_err) {
        status = SALUS_NET_ERR_IO;
    }

    SSL* d_ssl = NULL;
    int d_fd = -1;
    SSL_CTX* d_ctx = NULL;
    int should_free = 0;
    pthread_mutex_lock(&g_net_mu);
    slot = get_tls_slot_raw_locked(stream_handle);
    if (slot) {
        if (slot->active_ops > 0) slot->active_ops -= 1;
        if (slot->closing) {
            free(buf);
            if (emit_output) status = SALUS_NET_ERR_NOT_FOUND;
            if (slot->active_ops == 0) {
                detach_tls_slot_locked(slot, &d_ssl, &d_fd, &d_ctx);
                should_free = 1;
            }
        } else {
            if (next_carry_len > 0) memcpy(slot->utf8_carry, next_carry, next_carry_len);
            slot->utf8_carry_len = next_carry_len;
            if (emit_output) {
                st->read_str_handle = stream_handle;
                st->read_str_buf = buf;
                st->read_str_len = valid_len;
            } else {
                free(buf);
            }
        }
    } else {
        free(buf);
    }
    pthread_mutex_unlock(&g_net_mu);
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    if (should_free) {
        free_detached_tls_resources(d_ssl, d_fd, d_ctx);
    }
    return status;
}

const char* salus_rt_tls_last_read_str(int32_t stream_handle) {
    SalusNetTlsState* st = get_net_tls_state(0);
    if (!st || st->read_str_handle != stream_handle || !st->read_str_buf || st->read_str_len == 0u) {
        return "";
    }
    return st->read_str_buf;
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    int32_t rc = salus_rt_tls_read_str_fetch(stream_handle, max_bytes, timeout_ms);
    return (rc > 0) ? salus_rt_tls_last_read_str(stream_handle) : "";
}

const char* salus_rt_tls_protocol_version(int32_t stream_handle) {
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    const char* proto = (slot && !slot->is_listener) ? net_copy_thread_local(slot->proto) : "";
    pthread_mutex_unlock(&g_net_mu);
    return proto;
}

int32_t salus_rt_tls_close(int32_t handle) {
    SSL* ssl = NULL;
    int fd = -1;
    SSL_CTX* ctx = NULL;
    int should_free = 0;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(handle);
    if (!slot) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    slot->closing = 1;
    if (slot->active_ops == 0) {
        detach_tls_slot_locked(slot, &ssl, &fd, &ctx);
        should_free = 1;
    }
    pthread_mutex_unlock(&g_net_mu);
    if (should_free) {
        free_detached_tls_resources(ssl, fd, ctx);
    }
    SalusNetTlsState* st = get_net_tls_state(0);
    if (st) {
        if (st->read_bytes_handle == handle) clear_net_tls_bytes(st);
        if (st->read_str_handle == handle) clear_net_tls_str(st);
    }
    return SALUS_NET_OK;
}
#endif /* !SALUS_NET_PARSER_ONLY */

static int is_tchar_byte(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 1;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return 1;
        default:
            return 0;
    }
}

static int ci_ascii_eq(const char* a, size_t alen, const char* b_lower) {
    size_t blen = strlen(b_lower);
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; ++i) {
        unsigned char c = (unsigned char)a[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)b_lower[i]) return 0;
    }
    return 1;
}

static int parse_http_status_line(const char* cur, size_t line_len, int* out_status) {
    if (line_len < 12) return -1;
    if (memcmp(cur, "HTTP/1.", 7) != 0) return -1;
    if (cur[7] != '0' && cur[7] != '1') return -1;
    if (cur[8] != ' ') return -1;
    if (cur[9] < '1' || cur[9] > '5' || cur[10] < '0' || cur[10] > '9' ||
        cur[11] < '0' || cur[11] > '9') {
        return -1;
    }
    if (line_len > 12 && cur[12] != ' ') return -1;
    for (size_t i = 0; i < line_len; ++i) {
        unsigned char c = (unsigned char)cur[i];
        if (c < 0x20u || c == 0x7Fu) return -1;
    }
    *out_status = (cur[9] - '0') * 100 + (cur[10] - '0') * 10 + (cur[11] - '0');
    return 0;
}

static int is_forbidden_override_header(const char* name, size_t nlen, int forbid_ct) {
    return ci_ascii_eq(name, nlen, "host") ||
           ci_ascii_eq(name, nlen, "content-length") ||
           ci_ascii_eq(name, nlen, "transfer-encoding") ||
           ci_ascii_eq(name, nlen, "connection") ||
           (forbid_ct && ci_ascii_eq(name, nlen, "content-type"));
}

static int parse_extra_headers_canonical(
    const char* extra_headers_crlf,
    int forbid_ct,
    char** out_crlf,
    size_t* out_len) {
    if (!out_crlf || !out_len) return -1;
    *out_crlf = NULL;
    *out_len = 0u;
    if (!extra_headers_crlf || extra_headers_crlf[0] == '\0') {
        char* empty = (char*)malloc(1u);
        if (!empty) return SALUS_NET_ERR_IO;
        empty[0] = '\0';
        *out_crlf = empty;
        return SALUS_NET_OK;
    }
    size_t len = strlen(extra_headers_crlf);
    if (len > (size_t)SALUS_NET_MAX_EXTRA_HEADER_BYTES) return SALUS_NET_ERR_INVALID;
    size_t cap = len + 128u;
    char* buf = (char*)malloc(cap);
    if (!buf) return SALUS_NET_ERR_IO;
    size_t out_pos = 0u;
    size_t count = 0u;
    size_t pos = 0u;
    while (pos < len) {
        size_t line_end = pos;
        int saw_crlf = 0;
        while (line_end < len) {
            char c = extra_headers_crlf[line_end];
            if (c == '\r') {
                if (line_end + 1u < len && extra_headers_crlf[line_end + 1u] == '\n') {
                    saw_crlf = 1;
                    break;
                }
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
            if (c == '\n') {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
            ++line_end;
        }
        size_t llen = line_end - pos;
        const char* line = extra_headers_crlf + pos;
        if (llen == 0u || line[0] == ' ' || line[0] == '\t') {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        const char* colon = (const char*)memchr(line, ':', llen);
        if (!colon || colon == line) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        size_t nlen = (size_t)(colon - line);
        for (size_t i = 0u; i < nlen; ++i) {
            if (!is_tchar_byte((unsigned char)line[i])) {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
        }
        if (is_forbidden_override_header(line, nlen, forbid_ct)) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        const char* v = colon + 1;
        const char* le = line + llen;
        for (const char* vc = v; vc < le; ++vc) {
            unsigned char uc = (unsigned char)*vc;
            if (uc != '\t' && (uc < 0x20u || uc == 0x7Fu)) {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
        }
        while (v < le && (*v == ' ' || *v == '\t')) ++v;
        const char* ve = le;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
        size_t vlen = (size_t)(ve - v);
        if (count >= (size_t)SALUS_NET_MAX_EXTRA_HEADERS) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        count++;
        size_t add = nlen + 2u + vlen + 2u;
        if (out_pos + add + 1u > cap) {
            size_t ncap = cap * 2u;
            while (ncap < out_pos + add + 1u) ncap *= 2u;
            char* grown = (char*)realloc(buf, ncap);
            if (!grown) {
                free(buf);
                return SALUS_NET_ERR_IO;
            }
            buf = grown;
            cap = ncap;
        }
        memcpy(buf + out_pos, line, nlen);
        out_pos += nlen;
        buf[out_pos++] = ':';
        buf[out_pos++] = ' ';
        if (vlen > 0u) memcpy(buf + out_pos, v, vlen);
        out_pos += vlen;
        buf[out_pos++] = '\r';
        buf[out_pos++] = '\n';
        pos = saw_crlf ? (line_end + 2u) : len;
    }
    buf[out_pos] = '\0';
    *out_crlf = buf;
    *out_len = out_pos;
    return SALUS_NET_OK;
}

/* Placeholder replaced next */

static int validate_and_parse_response_headers(
    const char* headers,
    size_t hdr_len,
    int* has_cl,
    size_t* out_cl,
    int* is_chunked,
    HttpHeaderPair** out_hdrs,
    size_t* out_hdr_count,
    char** out_hdrs_crlf) {
    *has_cl = 0;
    *out_cl = 0;
    *is_chunked = 0;
    if (out_hdrs) *out_hdrs = NULL;
    if (out_hdr_count) *out_hdr_count = 0u;
    if (out_hdrs_crlf) *out_hdrs_crlf = NULL;
    if (hdr_len > 0u && memchr(headers, '\0', hdr_len) != NULL) return -1;

    HttpHeaderPair* pairs = NULL;
    size_t pairs_len = 0u;
    size_t pairs_cap = 0u;
    char* crlf_buf = NULL;
    size_t crlf_len = 0u;
    size_t crlf_cap = 0u;
    const int collect = (out_hdrs && out_hdr_count && out_hdrs_crlf);

    int seen_te = 0;
    const char* p = headers;
    const char* end = headers + hdr_len;
    int line_idx = 0;
    while (p <= end) {
        const char* crlf = NULL;
        for (const char* q = p; q < end; ++q) {
            if (*q == '\r') {
                if (q + 1 < end && q[1] == '\n') {
                    crlf = q;
                    break;
                }
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* bare CR forbidden */
            }
            if (*q == '\n') {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* bare LF forbidden */
            }
        }
        const char* line_end = crlf ? crlf : end;
        size_t llen = (size_t)(line_end - p);
        if (line_idx > 0 && llen > 0) {
            if (p[0] == ' ' || p[0] == '\t') {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* obs-fold forbidden */
            }
            const char* colon = (const char*)memchr(p, ':', llen);
            if (!colon || colon == p) {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1;
            }
            size_t nlen = (size_t)(colon - p);
            for (size_t i = 0; i < nlen; ++i) {
                if (!is_tchar_byte((unsigned char)p[i])) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
            }
            const char* val_start = colon + 1;
            for (const char* vc = val_start; vc < line_end; ++vc) {
                unsigned char c = (unsigned char)*vc;
                if (c != '\t' && (c < 0x20u || c == 0x7Fu)) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
            }
            const char* v = val_start;
            while (v < line_end && (*v == ' ' || *v == '\t')) ++v;
            const char* ve = line_end;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
            if (ci_ascii_eq(p, nlen, "content-length")) {
                if (v >= ve || *v < '0' || *v > '9') {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                size_t val = 0;
                for (const char* d = v; d < ve; ++d) {
                    if (*d < '0' || *d > '9') {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    size_t digit = (size_t)(*d - '0');
                    if (val > (MAX_IO_BYTES - digit) / 10) {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    val = val * 10 + digit;
                }
                if (*has_cl && *out_cl != val) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                *has_cl = 1;
                *out_cl = val;
            } else if (ci_ascii_eq(p, nlen, "transfer-encoding")) {
                if ((size_t)(ve - v) != 7 || !ci_ascii_eq(v, 7, "chunked")) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                if (seen_te) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                seen_te = 1;
                *is_chunked = 1;
            }
            if (collect) {
                size_t vlen = (size_t)(ve - v);
                if (pairs_len == pairs_cap) {
                    size_t ncap = pairs_cap == 0u ? 16u : pairs_cap * 2u;
                    HttpHeaderPair* np = (HttpHeaderPair*)realloc(pairs, ncap * sizeof(HttpHeaderPair));
                    if (!np) {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    pairs = np;
                    pairs_cap = ncap;
                }
                char* hname = dup_range(p, nlen);
                char* hval = dup_range(v, vlen);
                if (!hname || !hval) {
                    free(hname);
                    free(hval);
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                pairs[pairs_len].name = hname;
                pairs[pairs_len].value = hval;
                pairs_len++;
                size_t add = nlen + 2u + vlen + 2u;
                if (crlf_len + add + 1u > crlf_cap) {
                    size_t ncap = crlf_cap == 0u ? (add + 128u) : crlf_cap * 2u;
                    while (ncap < crlf_len + add + 1u) ncap *= 2u;
                    char* nb = (char*)realloc(crlf_buf, ncap);
                    if (!nb) {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    crlf_buf = nb;
                    crlf_cap = ncap;
                }
                memcpy(crlf_buf + crlf_len, p, nlen);
                crlf_len += nlen;
                crlf_buf[crlf_len++] = ':';
                crlf_buf[crlf_len++] = ' ';
                if (vlen > 0u) memcpy(crlf_buf + crlf_len, v, vlen);
                crlf_len += vlen;
                crlf_buf[crlf_len++] = '\r';
                crlf_buf[crlf_len++] = '\n';
                crlf_buf[crlf_len] = '\0';
            }
        }
        ++line_idx;
        if (!crlf) break;
        p = crlf + 2;
    }
    if (collect) {
        if (!crlf_buf) {
            crlf_buf = dup_range("", 0u);
            if (!crlf_buf) {
                free_header_pairs(pairs, pairs_len);
                return -1;
            }
        }
        *out_hdrs = pairs;
        *out_hdr_count = pairs_len;
        *out_hdrs_crlf = crlf_buf;
    }
    return 0;
}

static int decode_chunked_body_bytes(
    const char* src,
    size_t src_len,
    int allow_binary,
    uint8_t** out_bytes,
    size_t* out_body_len) {
    size_t pos = 0;
    size_t cap = 256;
    size_t out_len = 0;
    uint8_t* buf = (uint8_t*)malloc(cap);
    if (!buf) return SALUS_NET_ERR_IO;

    for (;;) {
        if (pos >= src_len) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        size_t chunk_size = 0;
        int digits = 0;
        while (pos < src_len) {
            unsigned char c = (unsigned char)src[pos];
            size_t d = 0;
            if (c >= '0' && c <= '9') d = (size_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
            else break;
            if (chunk_size > (MAX_IO_BYTES - d) / 16) {
                free(buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            chunk_size = chunk_size * 16 + d;
            digits = 1;
            ++pos;
        }
        if (!digits) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        /* RFC 9112 §7.1.1: reject OWS before ';' or CRLF; validate chunk-ext has no CTL/bare LF. */
        if (pos < src_len && src[pos] == ';') {
            while (pos < src_len && src[pos] != '\r' && src[pos] != '\n') {
                unsigned char ec = (unsigned char)src[pos];
                if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                ++pos;
            }
        }
        if (pos + 1 >= src_len || src[pos] != '\r' || src[pos + 1] != '\n') {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        pos += 2;

        if (chunk_size == 0) {
            /* Consume optional trailer lines ending with an empty CRLF line, validating syntax
             * and rejecting trailing bytes past 0\\r\\n[trailers\\r\\n]\\r\\n. */
            for (;;) {
                if (pos + 1 < src_len && src[pos] == '\r' && src[pos + 1] == '\n') {
                    pos += 2;
                    break;
                }
                const char* crlf = NULL;
                for (size_t q = pos; q + 1 < src_len; ++q) {
                    if (src[q] == '\r') {
                        if (src[q + 1] == '\n') {
                            crlf = src + q;
                            break;
                        }
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                    if (src[q] == '\n') {
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                if (!crlf) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                size_t tlen = (size_t)(crlf - (src + pos));
                const char* colon = (const char*)memchr(src + pos, ':', tlen);
                if (!colon || colon == src + pos) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                size_t tnlen = (size_t)(colon - (src + pos));
                for (size_t k = 0; k < tnlen; ++k) {
                    if (!is_tchar_byte((unsigned char)src[pos + k])) {
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                if (ci_ascii_eq(src + pos, tnlen, "content-length") ||
                    ci_ascii_eq(src + pos, tnlen, "transfer-encoding")) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                pos = (size_t)(crlf - src) + 2;
            }
            if (pos != src_len) {
                free(buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            buf[out_len] = '\0';
            *out_bytes = buf;
            *out_body_len = out_len;
            return SALUS_NET_OK;
        }

        if (chunk_size > src_len - pos || src_len - pos - chunk_size < 2) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (chunk_size > MAX_IO_BYTES - out_len) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (!allow_binary && memchr(src + pos, '\0', chunk_size) != NULL) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (out_len + chunk_size + 1 > cap) {
            size_t new_cap = cap;
            while (new_cap < out_len + chunk_size + 1) {
                if (new_cap > MAX_IO_BYTES / 2) {
                    new_cap = out_len + chunk_size + 1;
                    break;
                }
                new_cap *= 2;
            }
            uint8_t* grown = (uint8_t*)realloc(buf, new_cap);
            if (!grown) {
                free(buf);
                return SALUS_NET_ERR_IO;
            }
            buf = grown;
            cap = new_cap;
        }
        memcpy(buf + out_len, src + pos, chunk_size);
        out_len += chunk_size;
        pos += chunk_size;
        if (src[pos] != '\r' || src[pos + 1] != '\n') {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        pos += 2;
    }
}

static int parse_http_response_ex(
    const char* raw,
    size_t raw_len,
    int is_head,
    int require_explicit_framing,
    int allow_binary,
    int32_t* out_status,
    uint8_t** out_body_bytes,
    size_t* out_body_len,
    int* out_is_utf8,
    HttpHeaderPair** out_hdrs,
    size_t* out_hdr_count,
    char** out_hdrs_crlf) {
    const char* cur = raw;
    size_t rem_len = raw_len;
    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; interim < 8; ++interim) {
        hdr_end = find_crlfcrlf_span(cur, rem_len);
        if (!hdr_end) return SALUS_NET_ERR_HTTP_PARSE;
        const char* first_crlf = NULL;
        for (const char* p = cur; p + 1 < hdr_end + 2; ++p) {
            if (p[0] == '\r' && p[1] == '\n') {
                first_crlf = p;
                break;
            }
            if (p[0] == '\r' || p[0] == '\n') return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (!first_crlf) first_crlf = hdr_end;
        status = 0;
        if (parse_http_status_line(cur, (size_t)(first_crlf - cur), &status) != 0) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            const char* next = hdr_end + 4;
            size_t consumed = (size_t)(next - cur);
            if (consumed >= rem_len) return SALUS_NET_ERR_HTTP_PARSE;
            cur = next;
            rem_len -= consumed;
            continue;
        }
        break;
    }
    if (status >= 100 && status <= 199 && status != 101) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    int has_cl = 0;
    size_t expected_cl = 0;
    int is_chunked = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    if (validate_and_parse_response_headers(
            cur,
            (size_t)(hdr_end - cur),
            &has_cl,
            &expected_cl,
            &is_chunked,
            out_hdrs ? &hdrs : NULL,
            out_hdr_count ? &hdr_count : NULL,
            out_hdrs_crlf ? &hdrs_crlf : NULL) != 0) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (has_cl && is_chunked) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (is_head || status == 204 || status == 304) {
        uint8_t* empty = (uint8_t*)malloc(1u);
        if (!empty) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_IO;
        }
        empty[0] = '\0';
        *out_status = status;
        *out_body_bytes = empty;
        *out_body_len = 0u;
        if (out_is_utf8) *out_is_utf8 = 1;
        if (out_hdrs) *out_hdrs = hdrs;
        if (out_hdr_count) *out_hdr_count = hdr_count;
        if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
        return SALUS_NET_OK;
    }
    const char* body_start = hdr_end + 4;
    size_t body_len = rem_len - (size_t)(body_start - cur);
    if (is_chunked) {
        uint8_t* decoded = NULL;
        size_t dec_len = 0u;
        int rc = decode_chunked_body_bytes(body_start, body_len, allow_binary, &decoded, &dec_len);
        if (rc != SALUS_NET_OK) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return rc;
        }
        int utf8_ok = is_valid_utf8_no_nul(decoded, dec_len);
        if (!allow_binary && !utf8_ok) {
            free(decoded);
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        *out_status = status;
        *out_body_bytes = decoded;
        *out_body_len = dec_len;
        if (out_is_utf8) *out_is_utf8 = utf8_ok;
        if (out_hdrs) *out_hdrs = hdrs;
        if (out_hdr_count) *out_hdr_count = hdr_count;
        if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
        return SALUS_NET_OK;
    }
    if (has_cl) {
        if (body_len != expected_cl) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
    } else if (require_explicit_framing) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_IO;
    }
    int utf8_ok = is_valid_utf8_no_nul((const unsigned char*)body_start, body_len);
    if (!allow_binary && !utf8_ok) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    uint8_t* copy = (uint8_t*)malloc(body_len + 1u);
    if (!copy) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_IO;
    }
    if (body_len > 0u) memcpy(copy, body_start, body_len);
    copy[body_len] = '\0';
    *out_status = status;
    *out_body_bytes = copy;
    *out_body_len = body_len;
    if (out_is_utf8) *out_is_utf8 = utf8_ok;
    if (out_hdrs) *out_hdrs = hdrs;
    if (out_hdr_count) *out_hdr_count = hdr_count;
    if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
    return SALUS_NET_OK;
}

static char* build_http_request_bytes(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int binary_body,
    size_t* out_len) {
    const char* ct = (content_type && content_type[0] != '\0') ? content_type : "application/json";
    if (has_crlf_or_ctl(method, 1) || has_crlf_or_ctl(host, 1) ||
        has_crlf_or_ctl(path, 1) || has_crlf_or_ctl(ct, 0)) {
        return NULL;
    }
    char bare_host[512];
    char ip_only[512];
    int is_ipv6 = 0;
    if (!parse_host_target(host, bare_host, sizeof(bare_host), ip_only, sizeof(ip_only), NULL, &is_ipv6)) {
        return NULL;
    }
    char* extra_canon = NULL;
    size_t extra_len = 0u;
    if (parse_extra_headers_canonical(extra_headers_crlf, 1, &extra_canon, &extra_len) != SALUS_NET_OK) {
        return NULL;
    }
    uint8_t* decoded_bin = NULL;
    size_t blen = 0u;
    const uint8_t* body_ptr = NULL;
    if (binary_body) {
        if (decode_hex_bytes(body_or_hex, &decoded_bin, &blen) != SALUS_NET_OK) {
            free(extra_canon);
            return NULL;
        }
        body_ptr = decoded_bin;
    } else {
        const char* b = body_or_hex ? body_or_hex : "";
        blen = strlen(b);
        if (blen > (size_t)MAX_IO_BYTES) {
            free(extra_canon);
            return NULL;
        }
        body_ptr = (const uint8_t*)b;
    }

    const char* host_hdr = is_ipv6 ? ip_only : bare_host;
    size_t hdr_cap = extra_len + 516u + strlen(host_hdr) + strlen(path) + strlen(ct);
    char* hdr_buf = (char*)malloc(hdr_cap);
    if (!hdr_buf) {
        free(extra_canon);
        free(decoded_bin);
        return NULL;
    }
    int hn = snprintf(
        hdr_buf, hdr_cap,
        is_ipv6
            ? "%s %s HTTP/1.1\r\nHost: [%s]:%d\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n"
            : "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
        method, path, host_hdr, port, ct, extra_canon, blen);
    free(extra_canon);
    if (hn < 0 || (size_t)hn >= hdr_cap) {
        free(hdr_buf);
        free(decoded_bin);
        return NULL;
    }
    size_t hlen = (size_t)hn;
    char* req = (char*)malloc(hlen + blen + 1u);
    if (!req) {
        free(hdr_buf);
        free(decoded_bin);
        return NULL;
    }
    memcpy(req, hdr_buf, hlen);
    if (blen > 0u && body_ptr) memcpy(req + hlen, body_ptr, blen);
    req[hlen + blen] = '\0';
    free(hdr_buf);
    free(decoded_bin);
    *out_len = hlen + blen;
    return req;
}

#if !defined(SALUS_NET_PARSER_ONLY)
static int chunked_body_is_complete(const char* src, size_t src_len, int* out_early_error) {
    *out_early_error = 0;
    size_t pos = 0u;
    size_t out_len = 0u;
    for (;;) {
        if (pos >= src_len) return 0;
        size_t chunk_size = 0u;
        int digits = 0;
        while (pos < src_len) {
            unsigned char c = (unsigned char)src[pos];
            size_t d = 0u;
            if (c >= '0' && c <= '9') d = (size_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
            else break;
            if (chunk_size > ((size_t)MAX_IO_BYTES - d) / 16u) {
                *out_early_error = 1;
                return 0;
            }
            chunk_size = chunk_size * 16u + d;
            digits = 1;
            ++pos;
        }
        if (!digits) {
            *out_early_error = 1;
            return 0;
        }
        if (pos < src_len && src[pos] == ';') {
            while (pos < src_len && src[pos] != '\r' && src[pos] != '\n') {
                unsigned char ec = (unsigned char)src[pos];
                if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) {
                    *out_early_error = 1;
                    return 0;
                }
                ++pos;
            }
        }
        if (pos == src_len) return 0;
        if (src[pos] != '\r') {
            *out_early_error = 1;
            return 0;
        }
        if (pos + 1u >= src_len) return 0;
        if (src[pos + 1u] != '\n') {
            *out_early_error = 1;
            return 0;
        }
        pos += 2u;

        if (chunk_size == 0u) {
            for (;;) {
                if (pos >= src_len) return 0;
                if (src[pos] == '\r') {
                    if (pos + 1u >= src_len) return 0;
                    if (src[pos + 1u] != '\n') {
                        *out_early_error = 1;
                        return 0;
                    }
                    pos += 2u;
                    return 1;
                }
                if (src[pos] == '\n') {
                    *out_early_error = 1;
                    return 0;
                }
                const char* crlf = NULL;
                for (size_t q = pos; q < src_len; ++q) {
                    if (src[q] == '\r') {
                        if (q + 1u >= src_len) return 0;
                        if (src[q + 1u] != '\n') {
                            *out_early_error = 1;
                            return 0;
                        }
                        crlf = src + q;
                        break;
                    }
                    if (src[q] == '\n') {
                        *out_early_error = 1;
                        return 0;
                    }
                }
                if (!crlf) return 0;
                pos = (size_t)(crlf - src) + 2u;
            }
        }

        if (chunk_size > (size_t)MAX_IO_BYTES - out_len) {
            *out_early_error = 1;
            return 0;
        }
        if (chunk_size > src_len - pos || (src_len - pos - chunk_size) < 2u) {
            return 0;
        }
        pos += chunk_size;
        if (src[pos] != '\r' || src[pos + 1u] != '\n') {
            *out_early_error = 1;
            return 0;
        }
        pos += 2u;
        out_len += chunk_size;
    }
}

static int http_response_framing_complete(const char* raw, size_t raw_len, int is_head, int* out_early_error) {
    *out_early_error = 0;
    const char* cur = raw;
    size_t rem_len = raw_len;
    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; interim < 8; ++interim) {
        hdr_end = find_crlfcrlf_span(cur, rem_len);
        if (!hdr_end) return 0;
        const char* first_crlf = NULL;
        for (const char* p = cur; p + 1 < hdr_end + 2; ++p) {
            if (p[0] == '\r' && p[1] == '\n') {
                first_crlf = p;
                break;
            }
            if (p[0] == '\r' || p[0] == '\n') {
                *out_early_error = 1;
                return 0;
            }
        }
        if (!first_crlf) first_crlf = hdr_end;
        status = 0;
        if (parse_http_status_line(cur, (size_t)(first_crlf - cur), &status) != 0) {
            *out_early_error = 1;
            return 0;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            const char* next = hdr_end + 4;
            size_t consumed = (size_t)(next - cur);
            cur = next;
            rem_len -= consumed;
            continue;
        }
        break;
    }
    if (status >= 100 && status <= 199 && status != 101) {
        *out_early_error = 1;
        return 0;
    }
    int has_cl = 0;
    size_t expected_cl = 0u;
    int is_chunked = 0;
    if (validate_and_parse_response_headers(
            cur, (size_t)(hdr_end - cur), &has_cl, &expected_cl, &is_chunked, NULL, NULL, NULL) != 0) {
        *out_early_error = 1;
        return 0;
    }
    if (has_cl && is_chunked) {
        *out_early_error = 1;
        return 0;
    }
    if (is_head || status == 204 || status == 304) return 1;
    const char* body_start = hdr_end + 4;
    size_t body_len = rem_len - (size_t)(body_start - cur);
    if (is_chunked) {
        return chunked_body_is_complete(body_start, body_len, out_early_error);
    }
    if (has_cl) {
        return (body_len >= expected_cl) ? 1 : 0;
    }
    return 0;
}

static int32_t http_request_impl(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body != 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int fd = tcp_connect_deadline(host, port, deadline_ms);
    if (fd < 0) {
        free(req);
        return fd;
    }
    size_t sent = 0;
    while (sent < req_len) {
        int wrc = poll_fd_deadline(fd, POLLOUT, deadline_ms);
        if (wrc != SALUS_NET_OK) {
            free(req);
            close(fd);
            return wrc;
        }
        size_t rem_bytes = req_len - sent;
        size_t chunk = rem_bytes > 65536u ? 65536u : rem_bytes;
        errno = 0;
#ifdef MSG_NOSIGNAL
        ssize_t n = send(fd, req + sent, chunk, MSG_NOSIGNAL);
#else
        ssize_t n = send(fd, req + sent, chunk, 0);
#endif
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)) {
                if (deadline_ms - monotonic_now_ms() <= 0) {
                    free(req);
                    close(fd);
                    return SALUS_NET_ERR_TIMEOUT;
                }
                continue;
            }
            free(req);
            close(fd);
            return SALUS_NET_ERR_IO;
        }
        sent += (size_t)n;
    }
    free(req);

    size_t cap = 65536;
    size_t len = 0;
    char* resp = (char*)malloc(cap);
    if (!resp) {
        close(fd);
        return SALUS_NET_ERR_IO;
    }
    int is_head_req = is_method_head(method);
    int got_eof = 0;
    int framed_complete = 0;
    int early_parse_err = 0;
    while (len + 1 < MAX_IO_BYTES) {
        int prc = poll_fd_deadline(fd, POLLIN, deadline_ms);
        if (prc != SALUS_NET_OK) {
            free(resp);
            close(fd);
            return prc;
        }
        if (len + 4096 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > MAX_IO_BYTES) ncap = MAX_IO_BYTES;
            char* tmp = (char*)realloc(resp, ncap);
            if (!tmp) {
                free(resp);
                close(fd);
                return SALUS_NET_ERR_IO;
            }
            resp = tmp;
            cap = ncap;
        }
        errno = 0;
        ssize_t n = recv(fd, resp + len, cap - len - 1, 0);
        if (n == 0) {
            got_eof = 1;
            break;
        }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
                if (deadline_ms - monotonic_now_ms() <= 0) {
                    free(resp);
                    close(fd);
                    return SALUS_NET_ERR_TIMEOUT;
                }
                continue;
            }
            free(resp);
            close(fd);
            return SALUS_NET_ERR_IO;
        }
        len += (size_t)n;
        int early_err = 0;
        if (http_response_framing_complete(resp, len, is_head_req, &early_err)) {
            framed_complete = 1;
            break;
        }
        if (early_err) {
            early_parse_err = 1;
            break;
        }
    }
    close(fd);
    if (early_parse_err || (!got_eof && !framed_complete)) {
        free(resp);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    resp[len] = '\0';

    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int prc = parse_http_response_ex(
        resp, len, is_head_req, 0, binary_body != 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot_ex(status, body_bytes, body_len, body_utf8, hdrs, hdr_count, hdrs_crlf);
}

static int32_t https_request_impl(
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
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        !ca_pem || ca_pem[0] == '\0' || port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body != 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int32_t stream = tls_connect_deadline(
        host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline_ms);
    if (stream < 1) {
        free(req);
        return stream;
    }

    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream);
    SSL* ssl = (slot && !slot->is_listener && slot->ssl) ? slot->ssl : NULL;
    int idx = (stream & 0xFF) - 1;
    int sfd = ssl ? slot->fd : -1;
    if (ssl) {
        slot->active_ops += 1;
    }
    pthread_mutex_unlock(&g_net_mu);
    if (!ssl) {
        free(req);
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_NOT_FOUND;
    }

    pthread_mutex_lock(&g_tls_io_mu[idx]);
    int32_t wrc = ssl_write_all_deadline(ssl, sfd, req, req_len, deadline_ms);
    free(req);
    if (wrc < 0) {
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream);
        salus_rt_tls_close(stream);
        return wrc;
    }

    size_t cap = 65536;
    size_t len = 0;
    char* resp = (char*)malloc(cap);
    if (!resp) {
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream);
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_IO;
    }
    int is_head_req = is_method_head(method);
    int got_eof = 0;
    int clean_eof = 0;
    int timed_out = 0;
    int framed_complete = 0;
    int early_parse_err = 0;
    while (len + 1 < MAX_IO_BYTES) {
        if (len + 4096 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > MAX_IO_BYTES) ncap = MAX_IO_BYTES;
            char* tmp = (char*)realloc(resp, ncap);
            if (!tmp) {
                free(resp);
                pthread_mutex_unlock(&g_tls_io_mu[idx]);
                release_tls_op_and_maybe_free(stream);
                salus_rt_tls_close(stream);
                return SALUS_NET_ERR_IO;
            }
            resp = tmp;
            cap = ncap;
        }
        int step_timed_out = 0;
        int step_clean_eof = 0;
        int n = drive_ssl_read_once_deadline(
            ssl, sfd, resp + len, (int)(cap - len - 1), deadline_ms, &step_timed_out, &step_clean_eof);
        if (n > 0) {
            len += (size_t)n;
            int early_err = 0;
            if (http_response_framing_complete(resp, len, is_head_req, &early_err)) {
                framed_complete = 1;
                break;
            }
            if (early_err) {
                early_parse_err = 1;
                break;
            }
            continue;
        }
        if (n == 0) {
            got_eof = 1;
            clean_eof = step_clean_eof;
            break;
        }
        timed_out = step_timed_out;
        break;
    }
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream);
    salus_rt_tls_close(stream);
    if (early_parse_err) {
        free(resp);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (!got_eof && !framed_complete) {
        free(resp);
        if (timed_out) return SALUS_NET_ERR_TIMEOUT;
        return (len + 1 >= MAX_IO_BYTES) ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
    }
    resp[len] = '\0';

    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int prc = parse_http_response_ex(
        resp, len, is_head_req, (!framed_complete && !clean_eof), binary_body != 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot_ex(status, body_bytes, body_len, body_utf8, hdrs, hdr_count, hdrs_crlf);
}

int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return http_request_impl(method, host, port, path, content_type, NULL, body, 0, timeout_ms);
}

int32_t salus_rt_http_request_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    return http_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body, timeout_ms);
}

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
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, NULL, body, 0,
        ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
}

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
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
}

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
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        ca_pem, client_cert_pem, client_key_pem, tls_profile, timeout_ms);
}

int32_t salus_rt_http_response_status(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    int32_t rc = s ? s->status : SALUS_NET_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_net_mu);
    return rc;
}

const char* salus_rt_http_response_body(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* body = (s && s->body_text) ? net_copy_thread_local(s->body_text) : "";
    pthread_mutex_unlock(&g_net_mu);
    return body;
}

const char* salus_rt_http_response_header(int32_t resp_handle, const char* name) {
    if (!name || name[0] == '\0') return "";
    size_t want_len = strlen(name);
    char* name_lower = (char*)malloc(want_len + 1u);
    if (!name_lower) return "";
    for (size_t i = 0u; i < want_len; ++i) {
        char c = name[i];
        name_lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    name_lower[want_len] = '\0';

    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* res = "";
    if (s && s->headers) {
        for (size_t i = 0u; i < s->header_count; ++i) {
            if (ci_ascii_eq(s->headers[i].name, strlen(s->headers[i].name), name_lower)) {
                res = net_copy_thread_local(s->headers[i].value);
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_net_mu);
    free(name_lower);
    return res;
}

const char* salus_rt_http_response_headers(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* out = (s && s->headers_crlf) ? net_copy_thread_local(s->headers_crlf) : "";
    pthread_mutex_unlock(&g_net_mu);
    return out;
}

int32_t salus_rt_http_response_body_len(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    int32_t rc = s ? (int32_t)s->body_len : SALUS_NET_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_net_mu);
    return rc;
}

const char* salus_rt_http_response_body_hex(int32_t resp_handle) {
    static const char kHex[] = "0123456789abcdef";
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    if (!s || !s->body_bytes || s->body_len == 0u) {
        pthread_mutex_unlock(&g_net_mu);
        return "";
    }
    char* hex_out = net_alloc_thread_local(s->body_len * 2u + 1u);
    if (!hex_out) {
        pthread_mutex_unlock(&g_net_mu);
        return "";
    }
    for (size_t i = 0u; i < s->body_len; ++i) {
        hex_out[i * 2u] = kHex[(s->body_bytes[i] >> 4) & 0x0Fu];
        hex_out[i * 2u + 1u] = kHex[s->body_bytes[i] & 0x0Fu];
    }
    hex_out[s->body_len * 2u] = '\0';
    pthread_mutex_unlock(&g_net_mu);
    return hex_out;
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    if (!s) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    uint8_t* body_bytes = s->body_bytes;
    char* body_text = s->body_text;
    HttpHeaderPair* headers = s->headers;
    size_t header_count = s->header_count;
    char* headers_crlf = s->headers_crlf;
    uint32_t prev_gen = s->gen;
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_net_mu);
    free_resp_payload(body_bytes, body_text, headers, header_count, headers_crlf);
    return SALUS_NET_OK;
}

int32_t salus_rt_http_send_response_ex(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && content_type[0] != '\0') ? content_type : "application/json";
    if (has_crlf_or_ctl(ct, 0)) return SALUS_NET_ERR_INVALID;
    char* extra_canon = NULL;
    size_t extra_len = 0u;
    int32_t hrc = parse_extra_headers_canonical(extra_headers_crlf, 1, &extra_canon, &extra_len);
    if (hrc != SALUS_NET_OK) return hrc;

    uint8_t* decoded_bin = NULL;
    size_t blen = 0u;
    const uint8_t* body_ptr = NULL;
    if (binary_body != 0) {
        int drc = decode_hex_bytes(body_or_hex, &decoded_bin, &blen);
        if (drc != SALUS_NET_OK) {
            free(extra_canon);
            return drc;
        }
        body_ptr = decoded_bin;
    } else {
        const char* b = body_or_hex ? body_or_hex : "";
        blen = strlen(b);
        if (blen > (size_t)MAX_IO_BYTES) {
            free(extra_canon);
            return SALUS_NET_ERR_INVALID;
        }
        body_ptr = (const uint8_t*)b;
    }
    int bodyless = (status_code >= 100 && status_code <= 199) || status_code == 204 || status_code == 304;
    if (bodyless && blen > 0u) {
        free(extra_canon);
        free(decoded_bin);
        return SALUS_NET_ERR_INVALID;
    }

    const char* reason = http_reason_phrase(status_code);
    size_t hdr_cap = extra_len + 256u + strlen(ct) + strlen(reason);
    char* hdr = (char*)malloc(hdr_cap);
    if (!hdr) {
        free(extra_canon);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    int hn = bodyless
        ? snprintf(hdr, hdr_cap, "HTTP/1.1 %d %s\r\n%sConnection: close\r\n\r\n", status_code, reason, extra_canon)
        : snprintf(
            hdr, hdr_cap,
            "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
            status_code, reason, ct, extra_canon, blen);
    free(extra_canon);
    if (hn < 0 || (size_t)hn >= hdr_cap) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    size_t hlen = (size_t)hn;
    if (blen > (size_t)MAX_IO_BYTES - hlen) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_INVALID;
    }
    char* wire = (char*)malloc(hlen + blen);
    if (!wire) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    memcpy(wire, hdr, hlen);
    if (blen > 0u && body_ptr) memcpy(wire + hlen, body_ptr, blen);
    free(hdr);
    free(decoded_bin);

    int32_t rc = tls_write_bytes_deadline(tls_stream_handle, wire, hlen + blen, timeout_ms);
    free(wire);
    return rc;
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return salus_rt_http_send_response_ex(tls_stream_handle, status_code, content_type, NULL, body, 0, timeout_ms);
}
#endif /* !SALUS_NET_PARSER_ONLY */

#if defined(SALUS_ENABLE_NET_FUZZ_HOOKS)
int32_t salus_rt_net_fuzz_parse_http_response(
    const char* raw,
    size_t raw_len,
    int32_t is_head,
    int32_t require_explicit_framing,
    int32_t* out_status) {
    if (!raw || raw_len > (size_t)MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    char* buf = (char*)malloc(raw_len + 1u);
    if (!buf) return SALUS_NET_ERR_IO;
    if (raw_len > 0) memcpy(buf, raw, raw_len);
    buf[raw_len] = '\0';
    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int rc = parse_http_response_ex(
        buf, raw_len, is_head != 0, require_explicit_framing != 0, 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(buf);
    free(body_bytes);
    free_header_pairs(hdrs, hdr_count);
    free(hdrs_crlf);
    if (out_status) *out_status = status;
    return rc;
}

int32_t salus_rt_net_fuzz_build_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' ||
        !path || path[0] == '\0' || port < 1 || port > 65535) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(method, host, port, path, content_type, NULL, body, 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;
    free(req);
    return SALUS_NET_OK;
}

int32_t salus_rt_net_fuzz_utf8_stream(
    const unsigned char* data,
    size_t len,
    size_t* out_valid,
    size_t* out_pending) {
    if (!data && len > 0) return SALUS_NET_ERR_INVALID;
    static const unsigned char empty_byte = 0;
    const unsigned char* ptr = data ? data : &empty_byte;
    size_t valid = 0;
    size_t pending = 0;
    int ok = validate_utf8_stream_prefix(ptr, len, &valid, &pending);
    if (out_valid) *out_valid = valid;
    if (out_pending) *out_pending = pending;
    return ok ? SALUS_NET_OK : SALUS_NET_ERR_HTTP_PARSE;
}
#endif /* SALUS_ENABLE_NET_FUZZ_HOOKS */
