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
    char* body;
} HttpRespSlot;

static TlsSlot g_tls[MAX_TLS_SLOTS];
static pthread_mutex_t g_tls_io_mu[MAX_TLS_SLOTS];
static HttpRespSlot g_resp[MAX_RESP_SLOTS];
static pthread_mutex_t g_net_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_net_tls_key;
static pthread_once_t g_net_tls_once = PTHREAD_ONCE_INIT;

static void net_tls_key_init(void) {
    (void)pthread_key_create(&g_net_tls_key, free);
    for (int i = 0; i < MAX_TLS_SLOTS; ++i) {
        (void)pthread_mutex_init(&g_tls_io_mu[i], NULL);
    }
}

static void ensure_net_init(void) {
    (void)pthread_once(&g_net_tls_once, net_tls_key_init);
}

static const char* net_copy_thread_local(const char* src) {
    if (!src || src[0] == '\0') return "";
    ensure_net_init();
    size_t len = strlen(src);
    char* prev = (char*)pthread_getspecific(g_net_tls_key);
    char* copy = (char*)malloc(len + 1u);
    if (!copy) return "";
    memcpy(copy, src, len + 1u);
    (void)pthread_setspecific(g_net_tls_key, copy);
    free(prev);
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

static int alloc_resp_slot(int32_t status, char* body) {
    pthread_mutex_lock(&g_net_mu);
    for (int i = 0; i < MAX_RESP_SLOTS; ++i) {
        if (!g_resp[i].in_use) {
            uint32_t next_gen = (g_resp[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            g_resp[i].in_use = 1;
            g_resp[i].gen = next_gen;
            g_resp[i].status = status;
            g_resp[i].body = body;
            int32_t h = encode_net_handle(i, next_gen);
            pthread_mutex_unlock(&g_net_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_net_mu);
    free(body);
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
    if (SSL_CTX_load_verify_locations(ctx, ca_pem, NULL) != 1) {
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

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms) {
    if (!data || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    size_t total = strlen(data);
    if (total > (size_t)MAX_IO_BYTES) return SALUS_NET_ERR_INVALID;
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
    int32_t rc = ssl_write_all_deadline(ssl, fd, data, total, deadline_ms);
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream_handle);
    return rc;
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    if (!valid_timeout(timeout_ms) || max_bytes < 1 || max_bytes > MAX_IO_BYTES) return "";
    ensure_net_init();
    int64_t deadline = monotonic_now_ms() + (int64_t)timeout_ms;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return "";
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
        return "";
    }
    carry_len = slot->utf8_carry_len;
    if (carry_len > 3u) carry_len = 0;
    if (carry_len > 0) memcpy(carry, slot->utf8_carry, carry_len);
    if (carry_len >= (size_t)max_bytes) {
        /* Preserve buffered UTF-8 prefix for a subsequent call with max_bytes >= 4. */
        pthread_mutex_unlock(&g_net_mu);
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream_handle);
        return "";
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
        return "";
    }
    if (carry_len > 0) memcpy(buf, carry, carry_len);
    size_t total = carry_len;
    size_t valid_len = 0;
    size_t pending_len = 0;
    int invalid_utf8 = 0;
    int preserve_pending_on_empty = 0;

    while (total < (size_t)max_bytes) {
        int timed_out = 0;
        int clean_eof = 0;
        int n = drive_ssl_read_once_deadline(
            ssl, fd, buf + total, (int)((size_t)max_bytes - total), deadline, &timed_out, &clean_eof);
        (void)clean_eof;
        if (n <= 0) {
            if (timed_out) {
                preserve_pending_on_empty = 1;
            }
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
    if (emit_output) {
        if (pending_len > 0 && pending_len <= 3u) {
            memcpy(next_carry, buf + valid_len, pending_len);
            next_carry_len = pending_len;
        }
        buf[valid_len] = '\0';
    } else if (!invalid_utf8 && preserve_pending_on_empty && total > 0 && total <= 3u) {
        memcpy(next_carry, buf, total);
        next_carry_len = total;
    }

    SSL* d_ssl = NULL;
    int d_fd = -1;
    SSL_CTX* d_ctx = NULL;
    int should_free = 0;
    const char* ret = "";
    pthread_mutex_lock(&g_net_mu);
    slot = get_tls_slot_raw_locked(stream_handle);
    if (slot) {
        if (slot->active_ops > 0) slot->active_ops -= 1;
        if (slot->closing) {
            free(buf);
            if (slot->active_ops == 0) {
                detach_tls_slot_locked(slot, &d_ssl, &d_fd, &d_ctx);
                should_free = 1;
            }
        } else {
            if (next_carry_len > 0) memcpy(slot->utf8_carry, next_carry, next_carry_len);
            slot->utf8_carry_len = next_carry_len;
            if (emit_output) ret = net_copy_thread_local(buf);
            free(buf);
        }
    } else {
        free(buf);
    }
    pthread_mutex_unlock(&g_net_mu);
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    if (should_free) {
        free_detached_tls_resources(d_ssl, d_fd, d_ctx);
    }
    return ret;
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

static int validate_and_parse_response_headers(const char* headers, size_t hdr_len,
                                               int* has_cl, size_t* out_cl, int* is_chunked) {
    *has_cl = 0;
    *out_cl = 0;
    *is_chunked = 0;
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
                return -1; /* bare CR forbidden */
            }
            if (*q == '\n') return -1; /* bare LF forbidden */
        }
        const char* line_end = crlf ? crlf : end;
        size_t llen = (size_t)(line_end - p);
        if (line_idx > 0 && llen > 0) {
            if (p[0] == ' ' || p[0] == '\t') return -1; /* obs-fold forbidden */
            const char* colon = (const char*)memchr(p, ':', llen);
            if (!colon || colon == p) return -1;
            size_t nlen = (size_t)(colon - p);
            for (size_t i = 0; i < nlen; ++i) {
                if (!is_tchar_byte((unsigned char)p[i])) return -1;
            }
            const char* val_start = colon + 1;
            for (const char* vc = val_start; vc < line_end; ++vc) {
                unsigned char c = (unsigned char)*vc;
                if (c != '\t' && (c < 0x20u || c == 0x7Fu)) return -1;
            }
            const char* v = val_start;
            while (v < line_end && (*v == ' ' || *v == '\t')) ++v;
            const char* ve = line_end;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
            if (ci_ascii_eq(p, nlen, "content-length")) {
                if (v >= ve || *v < '0' || *v > '9') return -1;
                size_t val = 0;
                for (const char* d = v; d < ve; ++d) {
                    if (*d < '0' || *d > '9') return -1;
                    size_t digit = (size_t)(*d - '0');
                    if (val > (MAX_IO_BYTES - digit) / 10) return -1;
                    val = val * 10 + digit;
                }
                if (*has_cl && *out_cl != val) return -1;
                *has_cl = 1;
                *out_cl = val;
            } else if (ci_ascii_eq(p, nlen, "transfer-encoding")) {
                if ((size_t)(ve - v) != 7 || !ci_ascii_eq(v, 7, "chunked")) return -1;
                if (seen_te) return -1;
                seen_te = 1;
                *is_chunked = 1;
            }
        }
        ++line_idx;
        if (!crlf) break;
        p = crlf + 2;
    }
    return 0;
}

static int decode_chunked_body(const char* src, size_t src_len, char** out_body) {
    size_t pos = 0;
    size_t cap = 256;
    size_t out_len = 0;
    char* buf = (char*)malloc(cap);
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
            *out_body = buf;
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
        if (memchr(src + pos, '\0', chunk_size) != NULL) {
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
            char* grown = (char*)realloc(buf, new_cap);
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

static int parse_http_response(const char* raw, size_t raw_len, int is_head, int require_explicit_framing,
                               int32_t* out_status, char** out_body) {
    const char* cur = raw;
    size_t rem_len = raw_len;
    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; interim < 8; ++interim) {
        hdr_end = strstr(cur, "\r\n\r\n");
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
    if (validate_and_parse_response_headers(cur, (size_t)(hdr_end - cur), &has_cl, &expected_cl, &is_chunked) != 0) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (has_cl && is_chunked) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (is_head || status == 204 || status == 304) {
        char* empty = (char*)malloc(1);
        if (!empty) return SALUS_NET_ERR_IO;
        empty[0] = '\0';
        *out_status = status;
        *out_body = empty;
        return SALUS_NET_OK;
    }
    const char* body_start = hdr_end + 4;
    size_t body_len = rem_len - (size_t)(body_start - cur);
    if (is_chunked) {
        char* decoded = NULL;
        int rc = decode_chunked_body(body_start, body_len, &decoded);
        if (rc != SALUS_NET_OK) return rc;
        if (!is_valid_utf8_no_nul((const unsigned char*)decoded, strlen(decoded))) {
            free(decoded);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        *out_status = status;
        *out_body = decoded;
        return SALUS_NET_OK;
    }
    if (has_cl) {
        if (body_len != expected_cl) return SALUS_NET_ERR_HTTP_PARSE;
    } else if (require_explicit_framing) {
        return SALUS_NET_ERR_IO;
    }
    if (!is_valid_utf8_no_nul((const unsigned char*)body_start, body_len)) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    char* copy = (char*)malloc(body_len + 1);
    if (!copy) return SALUS_NET_ERR_IO;
    memcpy(copy, body_start, body_len);
    copy[body_len] = '\0';
    *out_status = status;
    *out_body = copy;
    return SALUS_NET_OK;
}

static char* build_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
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
    const char* host_hdr = is_ipv6 ? ip_only : bare_host;
    const char* b = body ? body : "";
    size_t blen = strlen(b);
    if (blen > (size_t)MAX_IO_BYTES) return NULL;
    size_t cap = blen + 516 + strlen(host_hdr) + strlen(path) + strlen(ct);
    char* req = (char*)malloc(cap);
    if (!req) return NULL;
    int n = snprintf(
        req, cap,
        is_ipv6
            ? "%s %s HTTP/1.1\r\nHost: [%s]:%d\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s"
            : "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
        method, path, host_hdr, port, ct, blen, b);
    if (n < 0 || (size_t)n >= cap) {
        free(req);
        return NULL;
    }
    *out_len = (size_t)n;
    return req;
}

#if !defined(SALUS_NET_PARSER_ONLY)
int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request(method, host, port, path, content_type, body, &req_len);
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
    int got_eof = 0;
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
    }
    close(fd);
    if (!got_eof) {
        free(resp);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    resp[len] = '\0';

    int32_t status = 0;
    char* parsed_body = NULL;
    int prc = parse_http_response(resp, len, is_method_head(method), 0, &status, &parsed_body);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot(status, parsed_body);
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
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        !ca_pem || ca_pem[0] == '\0' || port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request(method, host, port, path, content_type, body, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int32_t stream = tls_connect_deadline(
        host, port, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, deadline_ms);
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
    int got_eof = 0;
    int clean_eof = 0;
    int timed_out = 0;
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
    if (!got_eof) {
        free(resp);
        if (timed_out) return SALUS_NET_ERR_TIMEOUT;
        return (len + 1 >= MAX_IO_BYTES) ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
    }
    resp[len] = '\0';

    int32_t status = 0;
    char* parsed_body = NULL;
    int prc = parse_http_response(resp, len, is_method_head(method), !clean_eof, &status, &parsed_body);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot(status, parsed_body);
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
    const char* body = (s && s->body) ? net_copy_thread_local(s->body) : "";
    pthread_mutex_unlock(&g_net_mu);
    return body;
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    if (!s) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    char* body = s->body;
    s->body = NULL;
    s->in_use = 0;
    pthread_mutex_unlock(&g_net_mu);
    free(body);
    return SALUS_NET_OK;
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && content_type[0] != '\0') ? content_type : "application/json";
    if (has_crlf_or_ctl(ct, 0)) return SALUS_NET_ERR_INVALID;
    const char* b = body ? body : "";
    size_t blen = strlen(b);
    if (blen > (size_t)MAX_IO_BYTES) return SALUS_NET_ERR_INVALID;
    int bodyless = (status_code >= 100 && status_code <= 199) || status_code == 204 || status_code == 304;
    if (bodyless && blen > 0) return SALUS_NET_ERR_INVALID;
    size_t cap = blen + 256 + strlen(ct);
    char* wire = (char*)malloc(cap);
    if (!wire) return SALUS_NET_ERR_IO;
    const char* reason = http_reason_phrase(status_code);
    int n = bodyless
        ? snprintf(wire, cap, "HTTP/1.1 %d %s\r\nConnection: close\r\n\r\n", status_code, reason)
        : snprintf(
            wire, cap,
            "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
            status_code, reason, ct, blen, b);
    if (n < 0 || (size_t)n >= cap) {
        free(wire);
        return SALUS_NET_ERR_IO;
    }
    int32_t rc = salus_rt_tls_write_str(tls_stream_handle, wire, timeout_ms);
    free(wire);
    return rc;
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
    char* body = NULL;
    int rc = parse_http_response(buf, raw_len, is_head != 0, require_explicit_framing != 0, &status, &body);
    free(buf);
    free(body);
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
    char* req = build_http_request(method, host, port, path, content_type, body, &req_len);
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
