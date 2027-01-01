#include "tls_http_internal.h"

#if !defined(SALUS_NET_PARSER_ONLY)
SALUS_NET_INTERNAL int64_t monotonic_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

SALUS_NET_INTERNAL int is_method_head(const char* method) {
    if (!method) return 0;
    return (method[0] == 'H' || method[0] == 'h') &&
           (method[1] == 'E' || method[1] == 'e') &&
           (method[2] == 'A' || method[2] == 'a') &&
           (method[3] == 'D' || method[3] == 'd') &&
           method[4] == '\0';
}

#endif
SALUS_NET_INTERNAL void secure_zero_mem(void* ptr, size_t len) {
    if (!ptr || len == 0u) return;
    volatile unsigned char* p = (volatile unsigned char*)ptr;
    while (len--) *p++ = 0u;
}

SALUS_NET_INTERNAL void free_header_pairs(HttpHeaderPair* headers, size_t count) {
    if (!headers) return;
    for (size_t i = 0; i < count; ++i) {
        if (headers[i].name) secure_zero_mem(headers[i].name, strlen(headers[i].name));
        if (headers[i].value) secure_zero_mem(headers[i].value, strlen(headers[i].value));
        free(headers[i].name);
        free(headers[i].value);
    }
    free(headers);
}

SALUS_NET_INTERNAL char* dup_range(const char* s, size_t len) {
    char* out = (char*)malloc(len + 1u);
    if (!out) return NULL;
    if (len > 0u) memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

SALUS_NET_INTERNAL int has_crlf_or_ctl(const char* s, int forbid_space) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p == '\r' || *p == '\n' || *p < 0x20 || *p == 0x7F) return 1;
        if (forbid_space && (*p == ' ' || *p == '\t')) return 1;
    }
    return 0;
}

SALUS_NET_INTERNAL int validate_utf8_stream_prefix(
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

SALUS_NET_INTERNAL int is_valid_utf8_no_nul(const unsigned char* s, size_t len) {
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

SALUS_NET_INTERNAL int decode_hex_bytes(const char* hex, uint8_t** out_bytes, size_t* out_len) {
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

SALUS_NET_INTERNAL const char* find_crlfcrlf_span(const char* s, size_t len) {
    if (!s || len < 4u) return NULL;
    for (size_t i = 0u; i + 4u <= len; ++i) {
        if (s[i] == '\r' && s[i + 1u] == '\n' && s[i + 2u] == '\r' && s[i + 3u] == '\n') {
            return s + i;
        }
    }
    return NULL;
}

#if !defined(SALUS_NET_PARSER_ONLY)
SALUS_NET_INTERNAL const char* http_reason_phrase(int32_t code) {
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
    if (st->ret_buf) {
        secure_zero_mem(st->ret_buf, st->ret_buf_cap);
        free(st->ret_buf);
        st->ret_buf = NULL;
        st->ret_buf_cap = 0u;
    }
    clear_net_tls_bytes(st);
    clear_net_tls_str(st);
    free(st);
}

SALUS_NET_INTERNAL TlsSlot g_tls[MAX_TLS_SLOTS];

SALUS_NET_INTERNAL pthread_mutex_t g_tls_io_mu[MAX_TLS_SLOTS];

SALUS_NET_INTERNAL HttpRespSlot g_resp[MAX_RESP_SLOTS];

SALUS_NET_INTERNAL pthread_mutex_t g_net_mu = PTHREAD_MUTEX_INITIALIZER;

SALUS_NET_INTERNAL pthread_key_t g_net_tls_key;

SALUS_NET_INTERNAL pthread_once_t g_net_tls_once = PTHREAD_ONCE_INIT;

SALUS_NET_INTERNAL int g_net_tls_ready = 0;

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

SALUS_NET_INTERNAL char* net_alloc_thread_local(size_t size) {
    SalusNetTlsState* st = get_net_tls_state(1);
    if (!st) return NULL;
    char* copy = (char*)malloc(size);
    if (!copy) return NULL;
    if (st->ret_buf) secure_zero_mem(st->ret_buf, st->ret_buf_cap);
    free(st->ret_buf);
    st->ret_buf = copy;
    st->ret_buf_cap = size;
    return copy;
}

SALUS_NET_INTERNAL void net_clear_thread_local_ret(void) {
    SalusNetTlsState* st = get_net_tls_state(0);
    if (!st) return;
    if (st->ret_buf) {
        secure_zero_mem(st->ret_buf, st->ret_buf_cap);
        free(st->ret_buf);
        st->ret_buf = NULL;
        st->ret_buf_cap = 0u;
    }
}

SALUS_NET_INTERNAL const char* net_copy_thread_local(const char* src) {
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

SALUS_NET_INTERNAL TlsSlot* get_tls_slot_locked(int32_t handle) {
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

SALUS_NET_INTERNAL void release_tls_op_and_maybe_free(int32_t handle) {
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

SALUS_NET_INTERNAL HttpRespSlot* get_resp_slot_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_RESP_SLOTS || gen == 0) return NULL;
    return (g_resp[idx].in_use && g_resp[idx].gen == gen) ? &g_resp[idx] : NULL;
}

SALUS_NET_INTERNAL int valid_timeout(int32_t timeout_ms) {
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

SALUS_NET_INTERNAL int poll_fd_deadline(int fd, short events, int64_t deadline_ms) {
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

SALUS_NET_INTERNAL int32_t ssl_write_all_deadline(SSL* ssl, int fd, const char* data, size_t total, int64_t deadline_ms) {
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

SALUS_NET_INTERNAL int drive_ssl_read_once_deadline(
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
SALUS_NET_INTERNAL int parse_host_target(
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
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    char host[512];
    char port[16];
    struct addrinfo* res;
    int gai_rc;
    int done;
    int abandoned;
} SalusDnsAsyncJob;

static void destroy_dns_async_job(SalusDnsAsyncJob* job) {
    if (!job) return;
    if (job->res) {
        freeaddrinfo(job->res);
        job->res = NULL;
    }
    pthread_cond_destroy(&job->cv);
    pthread_mutex_destroy(&job->mu);
    free(job);
}

static void* dns_async_worker(void* arg) {
    SalusDnsAsyncJob* job = (SalusDnsAsyncJob*)arg;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    struct addrinfo* res = NULL;
    int rc = SALUS_RESOLVE_GETADDRINFO(job->host, job->port, &hints, &res);

    pthread_mutex_lock(&job->mu);
    if (job->abandoned) {
        pthread_mutex_unlock(&job->mu);
        if (res) freeaddrinfo(res);
        destroy_dns_async_job(job);
        return NULL;
    }
    job->gai_rc = rc;
    job->res = (rc == 0) ? res : NULL;
    if (rc != 0 && res) freeaddrinfo(res);
    job->done = 1;
    pthread_cond_signal(&job->cv);
    pthread_mutex_unlock(&job->mu);
    return NULL;
}

static int32_t resolve_addrinfo_deadline(
    const char* bare_host,
    const char* port_str,
    int64_t deadline_ms,
    struct addrinfo** out_res) {
    *out_res = NULL;
    if (deadline_ms - monotonic_now_ms() <= 0) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    struct addrinfo numeric_hints;
    memset(&numeric_hints, 0, sizeof(numeric_hints));
    numeric_hints.ai_socktype = SOCK_STREAM;
    numeric_hints.ai_family = AF_UNSPEC;
    numeric_hints.ai_flags = AI_NUMERICHOST;
    struct addrinfo* res = NULL;
    if (getaddrinfo(bare_host, port_str, &numeric_hints, &res) == 0 && res != NULL) {
        *out_res = res;
        return SALUS_NET_OK;
    }
    if (res) {
        freeaddrinfo(res);
        res = NULL;
    }

    SalusDnsAsyncJob* job = (SalusDnsAsyncJob*)calloc(1u, sizeof(SalusDnsAsyncJob));
    if (!job) return SALUS_NET_ERR_CONNECT;
    if (pthread_mutex_init(&job->mu, NULL) != 0) {
        free(job);
        return SALUS_NET_ERR_CONNECT;
    }
    if (pthread_cond_init(&job->cv, NULL) != 0) {
        pthread_mutex_destroy(&job->mu);
        free(job);
        return SALUS_NET_ERR_CONNECT;
    }
    snprintf(job->host, sizeof(job->host), "%s", bare_host);
    snprintf(job->port, sizeof(job->port), "%s", port_str);

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        destroy_dns_async_job(job);
        return SALUS_NET_ERR_CONNECT;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int create_rc = pthread_create(&tid, &attr, dns_async_worker, job);
    pthread_attr_destroy(&attr);
    if (create_rc != 0) {
        destroy_dns_async_job(job);
        return SALUS_NET_ERR_CONNECT;
    }

    pthread_mutex_lock(&job->mu);
    while (!job->done) {
        int64_t rem_ms = deadline_ms - monotonic_now_ms();
        if (rem_ms <= 0) {
            job->abandoned = 1;
            pthread_mutex_unlock(&job->mu);
            return SALUS_NET_ERR_TIMEOUT;
        }
        int64_t slice_ms = rem_ms < 10 ? rem_ms : 10;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += (time_t)(slice_ms / 1000);
        ts.tv_nsec += (long)((slice_ms % 1000) * 1000000L);
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        (void)pthread_cond_timedwait(&job->cv, &job->mu, &ts);
    }
    int gai_rc = job->gai_rc;
    *out_res = job->res;
    job->res = NULL;
    pthread_mutex_unlock(&job->mu);
    destroy_dns_async_job(job);
    if (gai_rc != 0 || !*out_res) {
        if (*out_res) {
            freeaddrinfo(*out_res);
            *out_res = NULL;
        }
        return SALUS_NET_ERR_CONNECT;
    }
    return SALUS_NET_OK;
}

SALUS_NET_INTERNAL int tcp_connect_deadline(const char* host, int32_t port, int64_t deadline_ms) {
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

    struct addrinfo* res = NULL;
    int32_t dns_rc = resolve_addrinfo_deadline(bare_host, port_str, deadline_ms, &res);
    if (dns_rc != SALUS_NET_OK || !res) {
        return dns_rc == SALUS_NET_ERR_TIMEOUT ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_CONNECT;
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

SALUS_NET_INTERNAL void free_resp_payload(
    uint8_t* body_bytes,
    size_t body_len,
    char* body_text,
    HttpHeaderPair* headers,
    size_t header_count,
    char* headers_crlf) {
    secure_zero_mem(body_bytes, body_len);
    free(body_bytes);
    if (body_text) secure_zero_mem(body_text, body_len);
    free(body_text);
    free_header_pairs(headers, header_count);
    if (headers_crlf) secure_zero_mem(headers_crlf, strlen(headers_crlf));
    free(headers_crlf);
}

SALUS_NET_INTERNAL int alloc_resp_slot_ex(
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
            free_resp_payload(body_bytes, body_len, NULL, headers, header_count, headers_crlf);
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
    free_resp_payload(body_bytes, body_len, body_text, headers, header_count, headers_crlf);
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
    slot->idle_timeout_ms = 0;
    slot->last_activity_ms = monotonic_now_ms();
    slot->idle_expired = 0;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
    pthread_mutex_unlock(&g_net_mu);
    return handle;
}

SALUS_NET_INTERNAL int32_t tls_connect_deadline(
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
    slot->idle_timeout_ms = 0;
    slot->last_activity_ms = monotonic_now_ms();
    slot->idle_expired = 0;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
    pthread_mutex_unlock(&g_net_mu);
    return handle;
}

static int32_t effective_stream_deadline_locked(
    TlsSlot* slot,
    int32_t timeout_ms,
    int64_t* out_deadline_ms,
    int64_t* out_idle_deadline_ms) {
    int64_t now_ms = monotonic_now_ms();
    int64_t op_deadline = now_ms + (int64_t)timeout_ms;
    *out_idle_deadline_ms = 0;
    if (slot->idle_expired) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    if (slot->idle_timeout_ms > 0) {
        int64_t idle_dl = slot->last_activity_ms + (int64_t)slot->idle_timeout_ms;
        if (now_ms >= idle_dl) {
            slot->idle_expired = 1;
            return SALUS_NET_ERR_TIMEOUT;
        }
        *out_idle_deadline_ms = idle_dl;
        if (idle_dl < op_deadline) {
            op_deadline = idle_dl;
        }
    }
    *out_deadline_ms = op_deadline;
    return SALUS_NET_OK;
}

static void note_stream_io_result(int32_t stream_handle, int progressed, int64_t idle_deadline_ms) {
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_raw_locked(stream_handle);
    if (slot && !slot->closing) {
        int64_t now_ms = monotonic_now_ms();
        if (progressed) {
            slot->last_activity_ms = now_ms;
        } else if (idle_deadline_ms > 0 && now_ms >= idle_deadline_ms) {
            slot->idle_expired = 1;
        }
    }
    pthread_mutex_unlock(&g_net_mu);
}

int32_t salus_rt_tls_set_idle_timeout(int32_t stream_handle, int32_t idle_timeout_ms) {
    if (!valid_timeout(idle_timeout_ms)) return SALUS_NET_ERR_INVALID;
    ensure_net_init();
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    slot->idle_timeout_ms = idle_timeout_ms;
    slot->last_activity_ms = monotonic_now_ms();
    slot->idle_expired = 0;
    pthread_mutex_unlock(&g_net_mu);
    return SALUS_NET_OK;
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

SALUS_NET_INTERNAL int32_t tls_write_bytes_deadline(
    int32_t stream_handle,
    const char* data,
    size_t total,
    int32_t timeout_ms) {
    if (!data && total > 0u) return SALUS_NET_ERR_INVALID;
    if (!valid_timeout(timeout_ms) || total > (size_t)MAX_IO_BYTES) return SALUS_NET_ERR_INVALID;
    ensure_net_init();
    int64_t deadline_ms = 0;
    int64_t idle_deadline_ms = 0;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int32_t id_rc = effective_stream_deadline_locked(slot, timeout_ms, &deadline_ms, &idle_deadline_ms);
    if (id_rc != SALUS_NET_OK) {
        pthread_mutex_unlock(&g_net_mu);
        return id_rc;
    }
    int idx = (stream_handle & 0xFF) - 1;
    int fd = slot->fd;
    SSL* ssl = slot->ssl;
    slot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);

    pthread_mutex_lock(&g_tls_io_mu[idx]);
    int32_t rc = ssl_write_all_deadline(ssl, fd, data ? data : "", total, deadline_ms);
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    note_stream_io_result(stream_handle, rc > 0 || (rc == 0 && total == 0u), idle_deadline_ms);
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
    int64_t deadline = 0;
    int64_t idle_deadline_ms = 0;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int32_t id_rc = effective_stream_deadline_locked(slot, timeout_ms, &deadline, &idle_deadline_ms);
    if (id_rc != SALUS_NET_OK) {
        pthread_mutex_unlock(&g_net_mu);
        return id_rc;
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
    note_stream_io_result(stream_handle, n > 0, idle_deadline_ms);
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
    int64_t deadline = 0;
    int64_t idle_deadline_ms = 0;
    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    int32_t id_rc = effective_stream_deadline_locked(slot, timeout_ms, &deadline, &idle_deadline_ms);
    if (id_rc != SALUS_NET_OK) {
        pthread_mutex_unlock(&g_net_mu);
        return id_rc;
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
                slot->last_activity_ms = monotonic_now_ms();
                st->read_str_handle = stream_handle;
                st->read_str_buf = buf;
                st->read_str_len = valid_len;
            } else {
                if (idle_deadline_ms > 0 && monotonic_now_ms() >= idle_deadline_ms) {
                    slot->idle_expired = 1;
                }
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
