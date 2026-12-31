#include "pacs_shim_internal.h"

static pthread_once_t g_pacs_sigpipe_once = PTHREAD_ONCE_INIT;

static void pacs_ignore_sigpipe_once(void) {
#if defined(SIGPIPE)
    (void)signal(SIGPIPE, SIG_IGN);
#endif
}

typedef struct {
    int fd;
    int wake_fd;
#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* ctx;
    SSL* ssl;
#endif
} DimseTransport;

typedef struct {
    int in_use;
    int closing;
    uint32_t gen;
    char ae_title[17];
    char store_dir[1024];
    int has_store;
    int tls_enabled;
    int require_ae_cert_match;
    int listen_fd;
    int wake_pipe[2];
    int32_t port;
    int stop_requested;
    int active_conns;
    int32_t received_count;
#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* tls_ctx;
#endif
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t conn_cv;
} DimseServerSlot;

typedef struct {
    DimseServerSlot* srv;
    int cfd;
} ScpConnArg;

static DimseServerSlot g_srv[MAX_SERVERS];

static pthread_mutex_t g_srv_mu = PTHREAD_MUTEX_INITIALIZER;

static pthread_once_t g_srv_atexit_once = PTHREAD_ONCE_INIT;

static void pacs_stop_all_servers_atexit(void);

static void register_srv_atexit_once(void) {
    (void)atexit(pacs_stop_all_servers_atexit);
}

static int32_t encode_srv_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static DimseServerSlot* get_srv_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_SERVERS || gen == 0u) return NULL;
    return (g_srv[idx].in_use && !g_srv[idx].closing && g_srv[idx].gen == gen) ? &g_srv[idx] : NULL;
}

static int scp_stop_requested(DimseServerSlot* srv) {
    pthread_mutex_lock(&srv->mu);
    int stop = srv->stop_requested;
    pthread_mutex_unlock(&srv->mu);
    return stop;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int wait_fd_rw_stop(int fd, int want_write, int64_t deadline_ms, int wake_fd) {
    for (;;) {
        int64_t rem = deadline_ms - now_ms();
        if (rem <= 0) return -1;
        int timeout_i = (rem > 60000LL) ? 60000 : (int)rem;
        struct pollfd pfds[2];
        nfds_t nfds = 1;
        pfds[0].fd = fd;
        pfds[0].events = want_write ? POLLOUT : POLLIN;
        pfds[0].revents = 0;
        if (wake_fd >= 0) {
            pfds[1].fd = wake_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }
        int rc = poll(pfds, nfds, timeout_i);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rc == 0) return -1;
        if (wake_fd >= 0 && (pfds[1].revents & POLLIN)) return -1;
        if (pfds[0].revents & (POLLERR | POLLNVAL)) return -1;
        return 0;
    }
}

static int wait_fd_rw(int fd, int want_write, int64_t deadline_ms) {
    return wait_fd_rw_stop(fd, want_write, deadline_ms, -1);
}

static int set_nonblocking_and_nosigpipe(int fd) {
    (void)pthread_once(&g_pacs_sigpipe_once, pacs_ignore_sigpipe_once);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return -1;
#ifdef SO_NOSIGPIPE
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    return 0;
}

static int transport_write_all(DimseTransport* t, const uint8_t* data, size_t len, int64_t deadline_ms) {
    size_t sent = 0u;
    while (sent < len) {
        if (now_ms() >= deadline_ms) return -1;
#if !defined(SALUS_PACS_NO_TLS)
        if (t->ssl) {
            ERR_clear_error();
            int n = SSL_write(t->ssl, data + sent, (int)(len - sent));
            if (n > 0) {
                sent += (size_t)n;
                continue;
            }
            int err = SSL_get_error(t->ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(t->fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t->wake_fd) != 0) return -1;
                continue;
            }
            return -1;
        }
#endif
        int sflags = 0;
#ifdef MSG_NOSIGNAL
        sflags = MSG_NOSIGNAL;
#endif
        ssize_t n = send(t->fd, data + sent, len - sent, sflags);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EINTR)) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd_rw_stop(t->fd, 1, deadline_ms, t->wake_fd) != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int transport_read_exact(DimseTransport* t, uint8_t* dst, size_t len, int64_t deadline_ms) {
    size_t got = 0u;
    while (got < len) {
        if (now_ms() >= deadline_ms) return -1;
#if !defined(SALUS_PACS_NO_TLS)
        if (t->ssl) {
            ERR_clear_error();
            int n = SSL_read(t->ssl, dst + got, (int)(len - got));
            if (n > 0) {
                got += (size_t)n;
                continue;
            }
            int err = SSL_get_error(t->ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(t->fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t->wake_fd) != 0) return -1;
                continue;
            }
            return -1;
        }
#endif
        ssize_t n = recv(t->fd, dst + got, len - got, 0);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0) return -1;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (wait_fd_rw_stop(t->fd, 0, deadline_ms, t->wake_fd) != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static void transport_close(DimseTransport* t) {
#if !defined(SALUS_PACS_NO_TLS)
    if (t->ssl) {
        (void)SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
        t->ssl = NULL;
    }
    if (t->ctx) {
        SSL_CTX_free(t->ctx);
        t->ctx = NULL;
    }
#endif
    if (t->fd >= 0) {
        close(t->fd);
        t->fd = -1;
    }
}

static uint16_t read_u16_be_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static uint32_t read_u32_be_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static int read_pdu(DimseTransport* t, uint8_t* out_type, ByteBuf* out_body, int64_t deadline_ms) {
    uint8_t hdr[6];
    if (transport_read_exact(t, hdr, 6u, deadline_ms) != 0) return -1;
    uint32_t plen = read_u32_be_mem(hdr + 2);
    uint32_t max_allowed = (hdr[0] == 0x04u) ? (uint32_t)DEFAULT_MAX_PDU_SIZE : 65536u;
    if (plen > max_allowed) {
        *out_type = hdr[0];
        return -2;
    }
    out_body->len = 0u;
    if (plen > 0u) {
        if (buf_reserve(out_body, plen) != 0) return -1;
        if (transport_read_exact(t, out_body->data, plen, deadline_ms) != 0) return -1;
        out_body->len = plen;
    }
    *out_type = hdr[0];
    return 0;
}

static int send_simple_pdu(DimseTransport* t, uint8_t ptype, const uint8_t body[4], int64_t deadline_ms) {
    uint8_t pdu[10] = {ptype, 0u, 0u, 0u, 0u, 4u, body[0], body[1], body[2], body[3]};
    return transport_write_all(t, pdu, 10u, deadline_ms);
}

static int is_valid_ae(const char* ae) {
    if (!ae || ae[0] == '\0') return 0;
    size_t n = strlen(ae);
    if (n > 16u) return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)ae[i];
        if (c < 0x20u || c == '\\' || c >= 0x7Fu) return 0;
    }
    return 1;
}

static int normalize_uid_bytes_copy(const char* src, size_t src_len, char* dst, size_t cap) {
    if (!dst || cap == 0u) return -1;
    dst[0] = '\0';
    if (!src || src_len == 0u) return 0;
    size_t len = src_len;
    while (len > 0u && (src[len - 1u] == ' ' || src[len - 1u] == '\0')) --len;
    if (len == 0u) return 0;
    if (len >= cap || memchr(src, '\0', len) != NULL) return -1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 1;
}

static int is_valid_uid_str(const char* uid) {
    if (!uid || uid[0] == '\0') return 0;
    size_t n = strlen(uid);
    if (n > 64u || uid[0] == '.' || uid[n - 1u] == '.') return 0;
    size_t comp_len = 0u;
    char comp_first = '\0';
    for (size_t i = 0; i < n; ++i) {
        char c = uid[i];
        if (c == '.') {
            if (comp_len == 0u) return 0;
            comp_len = 0u;
            comp_first = '\0';
        } else if (c >= '0' && c <= '9') {
            if (comp_len == 0u) {
                comp_first = c;
            } else if (comp_first == '0') {
                return 0;
            }
            ++comp_len;
        } else {
            return 0;
        }
    }
    return comp_len > 0u ? 1 : 0;
}

static int is_supported_storage_sop(const char* uid) {
    if (!uid || uid[0] == '\0') return 0;
    static const char* const kStorageUids[] = {
        "1.2.840.10008.5.1.4.1.1.1",     /* CR */
        "1.2.840.10008.5.1.4.1.1.1.1",   /* DX */
        "1.2.840.10008.5.1.4.1.1.2",     /* CT */
        "1.2.840.10008.5.1.4.1.1.2.1",   /* Enhanced CT */
        "1.2.840.10008.5.1.4.1.1.4",     /* MR */
        "1.2.840.10008.5.1.4.1.1.4.1",   /* Enhanced MR */
        "1.2.840.10008.5.1.4.1.1.6.1",   /* US */
        "1.2.840.10008.5.1.4.1.1.7",     /* Secondary Capture */
        "1.2.840.10008.5.1.4.1.1.7.1",
        "1.2.840.10008.5.1.4.1.1.7.2",
        "1.2.840.10008.5.1.4.1.1.7.3",
        "1.2.840.10008.5.1.4.1.1.7.4"
    };
    for (size_t i = 0; i < sizeof(kStorageUids) / sizeof(kStorageUids[0]); ++i) {
        if (strcmp(uid, kStorageUids[i]) == 0) return 1;
    }
    return 0;
}

static void encode_padded_ae(uint8_t dst[16], const char* ae) {
    memset(dst, ' ', 16u);
    size_t n = strlen(ae);
    if (n > 16u) n = 16u;
    memcpy(dst, ae, n);
}

static int decode_trimmed_ae(const uint8_t src[16], char out[17]) {
    for (size_t i = 0u; i < 16u; ++i) {
        if (src[i] < 0x20u || src[i] == '\\' || src[i] > 0x7Eu) {
            out[0] = '\0';
            return -1;
        }
    }
    memcpy(out, src, 16u);
    out[16] = '\0';
    size_t n = 16u;
    while (n > 0u && out[n - 1u] == ' ') out[--n] = '\0';
    return (n > 0u) ? 0 : -1;
}

static int build_assoc_rq(const char* calling_ae, const char* called_ae,
                          const char* abstract_uid, ByteBuf* out) {
    ByteBuf var = {NULL, 0u, 0u};
    /* Application context */
    size_t acl = strlen(kDicomAppContextUid);
    if (buf_reserve(&var, 4u + acl) != 0) { free(var.data); return -1; }
    uint8_t ihdr[2] = {0x10u, 0x00u};
    if (buf_append(&var, ihdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)acl) != 0 ||
        buf_append(&var, kDicomAppContextUid, acl) != 0) {
        free(var.data); return -1;
    }
    /* Presentation context 1: Explicit VR LE + Implicit VR LE */
    size_t alen = strlen(abstract_uid);
    size_t elen = strlen(kDicomTsExplicitLe);
    size_t ilen = strlen(kDicomTsImplicitLe);
    uint16_t pclen = (uint16_t)(4u + 4u + alen + 4u + elen + 4u + ilen);
    uint8_t pchdr[6] = {0x20u, 0x00u, (uint8_t)((pclen >> 8) & 0xFFu), (uint8_t)(pclen & 0xFFu), 1u, 0u};
    uint8_t pc_tail[2] = {0u, 0u};
    uint8_t abs_hdr[2] = {0x30u, 0x00u};
    uint8_t ts_hdr[2] = {0x40u, 0x00u};
    if (buf_append(&var, pchdr, 6u) != 0 || buf_append(&var, pc_tail, 2u) != 0 ||
        buf_append(&var, abs_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)alen) != 0 ||
        buf_append(&var, abstract_uid, alen) != 0 ||
        buf_append(&var, ts_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)elen) != 0 ||
        buf_append(&var, kDicomTsExplicitLe, elen) != 0 ||
        buf_append(&var, ts_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)ilen) != 0 ||
        buf_append(&var, kDicomTsImplicitLe, ilen) != 0) {
        free(var.data); return -1;
    }
    /* User info: Max PDU + Implementation Class UID + Implementation Version */
    size_t uidlen = strlen(kSalusImplUid);
    size_t vlen = strlen(kSalusImplVer);
    uint16_t uilen = (uint16_t)(8u + 4u + uidlen + 4u + vlen);
    uint8_t uihdr[2] = {0x50u, 0x00u};
    uint8_t mlhdr[4] = {0x51u, 0x00u, 0x00u, 0x04u};
    uint8_t ichdr[2] = {0x52u, 0x00u};
    uint8_t ivhdr[2] = {0x55u, 0x00u};
    if (buf_append(&var, uihdr, 2u) != 0 || buf_append_be16(&var, uilen) != 0 ||
        buf_append(&var, mlhdr, 4u) != 0 || buf_append_be32(&var, DEFAULT_MAX_PDU_SIZE) != 0 ||
        buf_append(&var, ichdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)uidlen) != 0 ||
        buf_append(&var, kSalusImplUid, uidlen) != 0 ||
        buf_append(&var, ivhdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)vlen) != 0 ||
        buf_append(&var, kSalusImplVer, vlen) != 0) {
        free(var.data); return -1;
    }

    uint32_t total_len = (uint32_t)(68u + var.len);
    uint8_t top[6] = {0x01u, 0x00u, 0u, 0u, 0u, 0u};
    top[2] = (uint8_t)((total_len >> 24) & 0xFFu);
    top[3] = (uint8_t)((total_len >> 16) & 0xFFu);
    top[4] = (uint8_t)((total_len >> 8) & 0xFFu);
    top[5] = (uint8_t)(total_len & 0xFFu);
    uint8_t proto[4] = {0x00u, 0x01u, 0x00u, 0x00u};
    uint8_t called_pad[16], calling_pad[16], zeros[32];
    encode_padded_ae(called_pad, called_ae);
    encode_padded_ae(calling_pad, calling_ae);
    memset(zeros, 0, sizeof(zeros));

    int rc = 0;
    if (buf_append(out, top, 6u) != 0 || buf_append(out, proto, 4u) != 0 ||
        buf_append(out, called_pad, 16u) != 0 || buf_append(out, calling_pad, 16u) != 0 ||
        buf_append(out, zeros, 32u) != 0 || buf_append(out, var.data, var.len) != 0) {
        rc = -1;
    }
    free(var.data);
    return rc;
}

static int parse_assoc_ac(const uint8_t* body, size_t body_len, uint8_t expected_pc,
                          char out_ts[65], uint32_t* out_max_pdu) {
    out_ts[0] = '\0';
    *out_max_pdu = DEFAULT_MAX_PDU_SIZE;
    if (body_len < 68u || read_u16_be_mem(body) != 0x0001u) return -1;
    size_t pos = 68u;
    int accepted = 0;
    size_t app_ctx_count = 0u;
    size_t total_pc_count = 0u;
    size_t expected_pc_count = 0u;
    size_t max_pdu_count = 0u;
    while (pos + 4u <= body_len) {
        uint8_t itype = body[pos];
        uint16_t ilen = read_u16_be_mem(body + pos + 2u);
        pos += 4u;
        if (ilen > body_len - pos) return -1;
        const uint8_t* item = body + pos;
        if (itype == 0x10u) {
            char app_uid[80];
            ++app_ctx_count;
            if (app_ctx_count != 1u || ilen == 0u || ilen > 64u ||
                normalize_uid_bytes_copy((const char*)item, (size_t)ilen, app_uid, sizeof(app_uid)) <= 0 ||
                !is_valid_uid_str(app_uid) || strcmp(app_uid, kDicomAppContextUid) != 0) {
                return -1;
            }
        } else if (itype == 0x21u) {
            if (ilen < 4u) return -1;
            ++total_pc_count;
            uint8_t pc_id = item[0];
            uint8_t result = item[2];
            if (pc_id != expected_pc) return -1;
            ++expected_pc_count;
            size_t spos = 4u;
            size_t ts_count = 0u;
            int ts_valid = 1;
            char item_ts[65];
            item_ts[0] = '\0';
            while (spos + 4u <= (size_t)ilen) {
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) return -1;
                if (pc_id == expected_pc && result == 0u && stype == 0x40u) {
                    ++ts_count;
                    if (ts_count != 1u || slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 item_ts, sizeof(item_ts)) <= 0 ||
                        !is_valid_uid_str(item_ts)) {
                        ts_valid = 0;
                    }
                }
                spos += slen;
            }
            if (spos != (size_t)ilen) return -1;
            if (pc_id == expected_pc && result == 0u) {
                if (ts_count != 1u || !ts_valid ||
                    (strcmp(item_ts, kDicomTsExplicitLe) != 0 &&
                     strcmp(item_ts, kDicomTsImplicitLe) != 0)) {
                    return -1;
                }
                const char* accepted_ts =
                    (strcmp(item_ts, kDicomTsExplicitLe) == 0) ? kDicomTsExplicitLe : kDicomTsImplicitLe;
                snprintf(out_ts, 65u, "%s", accepted_ts);
                accepted = 1;
            }
        } else if (itype == 0x50u) {
            size_t spos = 0u;
            while (spos + 4u <= (size_t)ilen) {
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) return -1;
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) return -1;
                    uint32_t m = read_u32_be_mem(item + spos);
                    if (m > 0u && m < 16u) return -1;
                    if (m >= 16u && m <= MAX_DIMSE_BYTES) *out_max_pdu = m;
                }
                spos += slen;
            }
            if (spos != (size_t)ilen) return -1;
        }
        pos += ilen;
    }
    return (pos == body_len && app_ctx_count == 1u && total_pc_count == 1u &&
            expected_pc_count == 1u && accepted &&
            (strcmp(out_ts, kDicomTsExplicitLe) == 0 || strcmp(out_ts, kDicomTsImplicitLe) == 0))
           ? 0 : -1;
}

static int encode_cmd_elem(ByteBuf* b, uint16_t e, const char* vr, const void* val, size_t vlen) {
    size_t padded = (vlen % 2u == 1u) ? vlen + 1u : vlen;
    if (buf_append_le16(b, 0x0000u) != 0 || buf_append_le16(b, e) != 0 ||
        buf_append_le32(b, (uint32_t)padded) != 0) {
        return -1;
    }
    if (vlen > 0u && buf_append(b, val, vlen) != 0) return -1;
    if (padded > vlen) {
        uint8_t pad = vr_eq(vr, "UI") ? 0x00u : 0x20u;
        if (buf_append(b, &pad, 1u) != 0) return -1;
    }
    return 0;
}

static int finish_command_set(const ByteBuf* tail, ByteBuf* out) {
    uint8_t glen[4];
    write_u32_le_mem(glen, (uint32_t)tail->len);
    if (encode_cmd_elem(out, 0x0000u, "UL", glen, 4u) != 0 ||
        buf_append(out, tail->data, tail->len) != 0) {
        return -1;
    }
    return 0;
}

static int send_pdata_fragments(DimseTransport* t, uint8_t pc_id, int is_cmd,
                                const uint8_t* data, size_t len, uint32_t max_pdu, int64_t deadline_ms) {
    if (max_pdu < 16u) return -1;
    size_t chunk_cap = (size_t)(max_pdu - 12u);
    chunk_cap &= ~(size_t)1u;
    if (chunk_cap > 65536u) chunk_cap = 65536u;
    if (chunk_cap < 2u) return -1;
    size_t offset = 0u;
    ByteBuf pdu = {NULL, 0u, 0u};
    do {
        size_t n = len - offset;
        if (n > chunk_cap) n = chunk_cap;
        int is_last = (offset + n == len);
        uint8_t ctrl = (uint8_t)((is_cmd ? 0x01u : 0x00u) | (is_last ? 0x02u : 0x00u));
        pdu.len = 0u;
        uint32_t pdv_len = (uint32_t)(2u + n);
        uint32_t pdu_len = (uint32_t)(4u + pdv_len);
        uint8_t hdr[6] = {0x04u, 0x00u, 0u, 0u, 0u, 0u};
        hdr[2] = (uint8_t)((pdu_len >> 24) & 0xFFu);
        hdr[3] = (uint8_t)((pdu_len >> 16) & 0xFFu);
        hdr[4] = (uint8_t)((pdu_len >> 8) & 0xFFu);
        hdr[5] = (uint8_t)(pdu_len & 0xFFu);
        uint8_t pc_ctrl[2] = {pc_id, ctrl};
        if (buf_append(&pdu, hdr, 6u) != 0 || buf_append_be32(&pdu, pdv_len) != 0 ||
            buf_append(&pdu, pc_ctrl, 2u) != 0 ||
            (n > 0u && buf_append(&pdu, data + offset, n) != 0)) {
            free(pdu.data);
            return -1;
        }
        if (transport_write_all(t, pdu.data, pdu.len, deadline_ms) != 0) {
            free(pdu.data);
            return -1;
        }
        offset += n;
    } while (offset < len);
    free(pdu.data);
    return 0;
}

static int cmd_has_bad_scalar_width(const DicomDataset* cmd) {
    static const uint16_t kUsElems[6] = {
        0x0100u, 0x0110u, 0x0120u, 0x0700u, 0x0800u, 0x0900u
    };
    const DicomTag* glen = find_tag_locked(cmd, 0x0000u, 0x0000u);
    if (glen && glen->len != 4u) return 1;
    for (size_t i = 0u; i < 6u; ++i) {
        const DicomTag* t = find_tag_locked(cmd, 0x0000u, kUsElems[i]);
        if (t && t->len != 2u) return 1;
    }
    return 0;
}

static int receive_dimse_message(DimseTransport* t, const uint8_t* allowed_pc, uint8_t* out_pc_id,
                                 DicomDataset* out_cmd, ByteBuf* out_ds_bytes,
                                 int* out_has_ds, int* out_cmd_invalid,
                                 int allow_release_rq, int64_t deadline_ms) {
    ByteBuf pdu = {NULL, 0u, 0u};
    ByteBuf cmd_buf = {NULL, 0u, 0u};
    memset(out_cmd, 0, sizeof(*out_cmd));
    out_ds_bytes->len = 0u;
    *out_has_ds = 0;
    *out_pc_id = 0u;
    if (out_cmd_invalid) *out_cmd_invalid = 0;
    int have_pc = 0;
    int cmd_done = 0;
    int need_ds = 0;
    int rc = -1;

    while (1) {
        uint8_t ptype = 0u;
        int rprc = read_pdu(t, &ptype, &pdu, deadline_ms);
        if (rprc != 0) {
            rc = (rprc == -2) ? -3 : -1;
            goto fail_cleanup;
        }
        if (ptype == 0x05u) { /* A-RELEASE-RQ */
            if (!allow_release_rq || have_pc || pdu.len != 4u ||
                pdu.data[0] != 0u || pdu.data[1] != 0u ||
                pdu.data[2] != 0u || pdu.data[3] != 0u) {
                rc = -2;
                goto fail_cleanup;
            }
            uint8_t z[4] = {0u, 0u, 0u, 0u};
            (void)send_simple_pdu(t, 0x06u, z, deadline_ms);
            rc = 1; /* peer requested release */
            goto fail_cleanup;
        }
        if (ptype == 0x07u) { /* A-ABORT */
            rc = -1;
            goto fail_cleanup;
        }
        if (ptype != 0x04u || pdu.len == 0u) {
            rc = -2;
            goto fail_cleanup;
        }
        size_t pos = 0u;
        while (pos + 6u <= pdu.len) {
            uint32_t pdv_len = read_u32_be_mem(pdu.data + pos);
            pos += 4u;
            if (pdv_len < 2u || pdv_len > pdu.len - pos) {
                rc = -2;
                goto fail_cleanup;
            }
            uint8_t pc_id = pdu.data[pos];
            uint8_t ctrl = pdu.data[pos + 1u];
            int is_cmd = (ctrl & 0x01u) != 0u;
            int is_last = (ctrl & 0x02u) != 0u;
            const uint8_t* frag = pdu.data + pos + 2u;
            size_t flen = (size_t)pdv_len - 2u;
            pos += pdv_len;

            if (pc_id == 0u || (pc_id & 1u) == 0u || (allowed_pc && !allowed_pc[pc_id])) {
                rc = -2;
                goto fail_cleanup;
            }
            if (!have_pc) {
                *out_pc_id = pc_id;
                have_pc = 1;
            } else if (*out_pc_id != pc_id) {
                rc = -2;
                goto fail_cleanup;
            }

            if (is_cmd) {
                if (cmd_done || flen > 65536u || cmd_buf.len > 65536u - flen ||
                    buf_append(&cmd_buf, frag, flen) != 0) {
                    rc = -2;
                    goto fail_cleanup;
                }
                if (is_last) {
                    SpanReader cr = {cmd_buf.data, cmd_buf.len, 0u};
                    int cmd_bad = 0;
                    int32_t crc = parse_command_set_span(&cr, out_cmd, out_cmd_invalid ? &cmd_bad : NULL);
                    if (crc != SALUS_PACS_OK) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    if (cmd_bad) {
                        if (out_cmd_invalid) {
                            *out_cmd_invalid = 1;
                        } else {
                            rc = -2;
                            goto fail_cleanup;
                        }
                    }
                    const DicomTag* cf_tag = find_tag_locked(out_cmd, 0x0000u, 0x0100u);
                    const DicomTag* dst = find_tag_locked(out_cmd, 0x0000u, 0x0800u);
                    if (!cf_tag || cf_tag->len != 2u || !dst || dst->len != 2u) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    if (cmd_has_bad_scalar_width(out_cmd)) {
                        if (out_cmd_invalid) {
                            *out_cmd_invalid = 1;
                        } else {
                            rc = -2;
                            goto fail_cleanup;
                        }
                    }
                    uint16_t ds_type = read_u16_le_mem(dst->value);
                    cmd_done = 1;
                    need_ds = (ds_type != 0x0101u);
                    if (!need_ds) {
                        if (pos != pdu.len) {
                            rc = -2;
                            goto fail_cleanup;
                        }
                        free(pdu.data);
                        free(cmd_buf.data);
                        return 0;
                    }
                }
            } else {
                if (!allow_release_rq || !cmd_done || !need_ds ||
                    flen > MAX_DIMSE_BYTES ||
                    out_ds_bytes->len > MAX_DIMSE_BYTES - flen ||
                    buf_append(out_ds_bytes, frag, flen) != 0) {
                    rc = -2;
                    goto fail_cleanup;
                }
                if (is_last) {
                    if (pos != pdu.len) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    *out_has_ds = 1;
                    free(pdu.data);
                    free(cmd_buf.data);
                    return 0;
                }
            }
        }
        if (pos != pdu.len) {
            rc = -2;
            goto fail_cleanup;
        }
    }

fail_cleanup:
    free_dataset_tags_locked(out_cmd);
    free(pdu.data);
    free(cmd_buf.data);
    return rc;
}

static uint16_t cmd_get_u16(const DicomDataset* cmd, uint16_t elem, uint16_t def) {
    const DicomTag* t = find_tag_locked(cmd, 0x0000u, elem);
    if (!t || !t->value || t->len != 2u) return def;
    return read_u16_le_mem(t->value);
}

static const char* cmd_get_str(const DicomDataset* cmd, uint16_t elem) {
    const DicomTag* t = find_tag_locked(cmd, 0x0000u, elem);
    if (!t || !t->value) return "";
    return t->value;
}

static int peer_cert_matches_ae(SSL* ssl, const char* calling_ae) {
#if defined(SALUS_PACS_NO_TLS)
    (void)ssl;
    (void)calling_ae;
    return 0;
#else
    if (!ssl || !calling_ae || !*calling_ae) return 0;
    size_t ae_len = strlen(calling_ae);
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509* cert = SSL_get1_peer_certificate(ssl);
#else
    X509* cert = SSL_get_peer_certificate(ssl);
#endif
    if (!cert) return 0;
    int matched = 0;
    GENERAL_NAMES* sans = (GENERAL_NAMES*)X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    if (sans) {
        int n = sk_GENERAL_NAME_num(sans);
        for (int i = 0; i < n && !matched; ++i) {
            const GENERAL_NAME* gn = sk_GENERAL_NAME_value(sans, i);
            if (!gn) continue;
            const ASN1_STRING* astr = NULL;
            if (gn->type == GEN_DNS) astr = gn->d.dNSName;
            else if (gn->type == GEN_URI) astr = gn->d.uniformResourceIdentifier;
            if (astr) {
                const unsigned char* data = ASN1_STRING_get0_data(astr);
                int len = ASN1_STRING_length(astr);
                if (data && len == (int)ae_len && memchr(data, 0, (size_t)len) == NULL &&
                    memcmp(data, calling_ae, ae_len) == 0) {
                    matched = 1;
                }
            }
        }
        GENERAL_NAMES_free(sans);
    }
    if (!matched) {
        const X509_NAME* subj = X509_get_subject_name(cert);
        if (subj) {
            int pos = -1;
            while (!matched && (pos = X509_NAME_get_index_by_NID(subj, NID_commonName, pos)) >= 0) {
                const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subj, pos);
                const ASN1_STRING* astr = entry ? X509_NAME_ENTRY_get_data(entry) : NULL;
                if (astr) {
                    const unsigned char* data = ASN1_STRING_get0_data(astr);
                    int len = ASN1_STRING_length(astr);
                    if (data && len == (int)ae_len && memchr(data, 0, (size_t)len) == NULL &&
                        memcmp(data, calling_ae, ae_len) == 0) {
                        matched = 1;
                    }
                }
            }
        }
    }
    X509_free(cert);
    return matched;
#endif
}

typedef struct {
    uint8_t pc_id;
    int explicit_vr;
    char abstract_syntax[65];
} ScpContextInfo;

static void scp_handle_connection(DimseServerSlot* srv, int cfd) {
    if (set_nonblocking_and_nosigpipe(cfd) != 0) {
        close(cfd);
        return;
    }
    DimseTransport t;
    memset(&t, 0, sizeof(t));
    t.fd = cfd;
    t.wake_fd = srv->wake_pipe[0];
    int64_t deadline = now_ms() + 15000LL;

#if !defined(SALUS_PACS_NO_TLS)
    if (srv->tls_enabled) {
        SSL* ssl = SSL_new(srv->tls_ctx);
        if (!ssl || SSL_set_fd(ssl, cfd) != 1) {
            if (ssl) SSL_free(ssl);
            transport_close(&t);
            return;
        }
        t.ssl = ssl;
        while (1) {
            if (now_ms() >= deadline) {
                transport_close(&t);
                return;
            }
            ERR_clear_error();
            int rc = SSL_accept(ssl);
            if (rc == 1) break;
            int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(cfd, err == SSL_ERROR_WANT_WRITE, deadline, t.wake_fd) != 0) {
                    transport_close(&t);
                    return;
                }
                continue;
            }
            transport_close(&t);
            return;
        }
    }
#endif

    ByteBuf rq_body = {NULL, 0u, 0u};
    uint8_t ptype = 0u;
    int rq_rx = read_pdu(&t, &ptype, &rq_body, deadline);
    if (rq_rx != 0 || ptype != 0x01u || rq_body.len < 68u) {
        if (rq_rx == -2 || (rq_rx == 0 && (ptype != 0x01u || rq_body.len < 68u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        }
        free(rq_body.data);
        transport_close(&t);
        return;
    }

    char called_ae[17], calling_ae[17];
    int rq_malformed = (read_u16_be_mem(rq_body.data) != 0x0001u) ? 1 : 0;
    if (decode_trimmed_ae(rq_body.data + 4u, called_ae) != 0 ||
        decode_trimmed_ae(rq_body.data + 20u, calling_ae) != 0) {
        rq_malformed = 1;
    }

    ScpContextInfo* pc_map = (ScpContextInfo*)calloc(256u, sizeof(ScpContextInfo));
    if (!pc_map) {
        uint8_t ab[4] = {0u, 0u, 2u, 0u};
        (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        free(rq_body.data);
        transport_close(&t);
        return;
    }
    uint8_t seen_pc[256];
    uint8_t allowed_pc[256];
    memset(seen_pc, 0, sizeof(seen_pc));
    memset(allowed_pc, 0, sizeof(allowed_pc));
    uint32_t peer_max_pdu = DEFAULT_MAX_PDU_SIZE;

    ByteBuf ac_var = {NULL, 0u, 0u};
    size_t acl = strlen(kDicomAppContextUid);
    uint8_t ahdr[2] = {0x10u, 0x00u};
    (void)buf_append(&ac_var, ahdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)acl);
    (void)buf_append(&ac_var, kDicomAppContextUid, acl);

    size_t pos = 68u;
    int any_accepted = 0;
    int dup_pc_seen = 0;
    size_t app_ctx_count = 0u;
    size_t max_pdu_count = 0u;
    char app_uid[80];
    app_uid[0] = '\0';
    while (!rq_malformed && pos < rq_body.len) {
        if (rq_body.len - pos < 4u) {
            rq_malformed = 1;
            break;
        }
        uint8_t itype = rq_body.data[pos];
        uint16_t ilen = read_u16_be_mem(rq_body.data + pos + 2u);
        pos += 4u;
        if (ilen > rq_body.len - pos) {
            rq_malformed = 1;
            break;
        }
        const uint8_t* item = rq_body.data + pos;
        if (itype == 0x10u) {
            ++app_ctx_count;
            if (app_ctx_count != 1u || ilen == 0u || ilen > 64u ||
                normalize_uid_bytes_copy((const char*)item, (size_t)ilen, app_uid, sizeof(app_uid)) <= 0 ||
                !is_valid_uid_str(app_uid)) {
                rq_malformed = 1;
                break;
            }
        } else if (itype == 0x20u) {
            if (ilen < 4u) {
                rq_malformed = 1;
                break;
            }
            uint8_t pc_id = item[0];
            char abs_uid[65] = {0};
            int has_exp = 0, has_imp = 0;
            size_t abs_count = 0u;
            size_t ts_count = 0u;
            size_t spos = 4u;
            while (spos < (size_t)ilen) {
                if ((size_t)ilen - spos < 4u) {
                    rq_malformed = 1;
                    break;
                }
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) {
                    rq_malformed = 1;
                    break;
                }
                if (stype == 0x30u) {
                    ++abs_count;
                    if (abs_count != 1u || slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 abs_uid, sizeof(abs_uid)) <= 0 ||
                        !is_valid_uid_str(abs_uid)) {
                        rq_malformed = 1;
                        break;
                    }
                } else if (stype == 0x40u) {
                    char ts_tmp[65];
                    ++ts_count;
                    if (slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 ts_tmp, sizeof(ts_tmp)) <= 0 ||
                        !is_valid_uid_str(ts_tmp)) {
                        rq_malformed = 1;
                        break;
                    }
                    if (strcmp(ts_tmp, kDicomTsExplicitLe) == 0) has_exp = 1;
                    else if (strcmp(ts_tmp, kDicomTsImplicitLe) == 0) has_imp = 1;
                }
                spos += slen;
            }
            if (rq_malformed || spos != (size_t)ilen || abs_count != 1u || ts_count == 0u) {
                rq_malformed = 1;
                break;
            }
            int sop_ok = (strcmp(abs_uid, kDicomVerificationSop) == 0) ||
                         (srv->has_store && is_supported_storage_sop(abs_uid));
            if (seen_pc[pc_id] != 0u) dup_pc_seen = 1;
            int valid_pc_id = (pc_id != 0u) && ((pc_id & 1u) == 1u) && (seen_pc[pc_id] == 0u);
            seen_pc[pc_id] = 1u;
            uint8_t res_code = 0u;
            const char* chosen_ts = kDicomTsExplicitLe;
            if (!valid_pc_id) {
                res_code = 1u;
            } else if (!sop_ok) {
                res_code = 3u;
            } else if (has_exp) {
                chosen_ts = kDicomTsExplicitLe;
                pc_map[pc_id].pc_id = pc_id;
                pc_map[pc_id].explicit_vr = 1;
                snprintf(pc_map[pc_id].abstract_syntax, sizeof(pc_map[pc_id].abstract_syntax), "%s", abs_uid);
                allowed_pc[pc_id] = 1u;
                any_accepted = 1;
            } else if (has_imp) {
                chosen_ts = kDicomTsImplicitLe;
                pc_map[pc_id].pc_id = pc_id;
                pc_map[pc_id].explicit_vr = 0;
                snprintf(pc_map[pc_id].abstract_syntax, sizeof(pc_map[pc_id].abstract_syntax), "%s", abs_uid);
                allowed_pc[pc_id] = 1u;
                any_accepted = 1;
            } else {
                res_code = 4u;
            }
            size_t tlen = strlen(chosen_ts);
            uint16_t pclen = (uint16_t)(4u + 4u + tlen);
            uint8_t pchdr[2] = {0x21u, 0x00u};
            uint8_t pcbody[4] = {pc_id, 0u, res_code, 0u};
            uint8_t tshdr[2] = {0x40u, 0x00u};
            (void)buf_append(&ac_var, pchdr, 2u);
            (void)buf_append_be16(&ac_var, pclen);
            (void)buf_append(&ac_var, pcbody, 4u);
            (void)buf_append(&ac_var, tshdr, 2u);
            (void)buf_append_be16(&ac_var, (uint16_t)tlen);
            (void)buf_append(&ac_var, chosen_ts, tlen);
        } else if (itype == 0x50u) {
            size_t spos = 0u;
            while (spos < (size_t)ilen) {
                if ((size_t)ilen - spos < 4u) {
                    rq_malformed = 1;
                    break;
                }
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) {
                    rq_malformed = 1;
                    break;
                }
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) {
                        rq_malformed = 1;
                        break;
                    }
                    uint32_t m = read_u32_be_mem(item + spos);
                    if (m > 0u && m < 16u) {
                        rq_malformed = 1;
                        break;
                    }
                    if (m >= 16u && m <= MAX_DIMSE_BYTES) peer_max_pdu = m;
                }
                spos += slen;
            }
            if (rq_malformed || spos != (size_t)ilen) {
                rq_malformed = 1;
                break;
            }
        }
        pos += ilen;
    }
    free(rq_body.data);

    if (rq_malformed || pos != rq_body.len || app_ctx_count != 1u) {
        uint8_t ab[4] = {0u, 0u, 2u, 6u};
        (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (strcmp(app_uid, kDicomAppContextUid) != 0) {
        uint8_t rj[4] = {0u, 1u, 1u, 2u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (strcmp(called_ae, srv->ae_title) != 0) {
        uint8_t rj[4] = {0u, 1u, 1u, 7u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (srv->require_ae_cert_match) {
#if !defined(SALUS_PACS_NO_TLS)
        if (!t.ssl || !peer_cert_matches_ae(t.ssl, calling_ae)) {
            uint8_t rj[4] = {0u, 1u, 1u, 3u};
            (void)send_simple_pdu(&t, 0x03u, rj, deadline);
            free(ac_var.data);
            free(pc_map);
            transport_close(&t);
            return;
        }
#else
        uint8_t rj[4] = {0u, 1u, 1u, 3u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
#endif
    }

    if (dup_pc_seen || !any_accepted) {
        uint8_t rj[4] = {0u, 1u, 1u, 1u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    size_t uidlen = strlen(kSalusImplUid);
    size_t vlen = strlen(kSalusImplVer);
    uint16_t uilen = (uint16_t)(8u + 4u + uidlen + 4u + vlen);
    uint8_t uihdr[2] = {0x50u, 0x00u}, mlhdr[4] = {0x51u, 0x00u, 0x00u, 0x04u};
    uint8_t ichdr[2] = {0x52u, 0x00u}, ivhdr[2] = {0x55u, 0x00u};
    (void)buf_append(&ac_var, uihdr, 2u);
    (void)buf_append_be16(&ac_var, uilen);
    (void)buf_append(&ac_var, mlhdr, 4u);
    (void)buf_append_be32(&ac_var, DEFAULT_MAX_PDU_SIZE);
    (void)buf_append(&ac_var, ichdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)uidlen);
    (void)buf_append(&ac_var, kSalusImplUid, uidlen);
    (void)buf_append(&ac_var, ivhdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)vlen);
    (void)buf_append(&ac_var, kSalusImplVer, vlen);

    ByteBuf ac_pdu = {NULL, 0u, 0u};
    uint32_t ac_len = (uint32_t)(68u + ac_var.len);
    uint8_t actop[6] = {0x02u, 0x00u, 0u, 0u, 0u, 0u};
    actop[2] = (uint8_t)((ac_len >> 24) & 0xFFu);
    actop[3] = (uint8_t)((ac_len >> 16) & 0xFFu);
    actop[4] = (uint8_t)((ac_len >> 8) & 0xFFu);
    actop[5] = (uint8_t)(ac_len & 0xFFu);
    uint8_t proto[4] = {0x00u, 0x01u, 0x00u, 0x00u};
    uint8_t called_pad[16], calling_pad[16], zeros[32];
    encode_padded_ae(called_pad, called_ae);
    encode_padded_ae(calling_pad, calling_ae);
    memset(zeros, 0, sizeof(zeros));
    if (buf_append(&ac_pdu, actop, 6u) != 0 || buf_append(&ac_pdu, proto, 4u) != 0 ||
        buf_append(&ac_pdu, called_pad, 16u) != 0 || buf_append(&ac_pdu, calling_pad, 16u) != 0 ||
        buf_append(&ac_pdu, zeros, 32u) != 0 || buf_append(&ac_pdu, ac_var.data, ac_var.len) != 0 ||
        transport_write_all(&t, ac_pdu.data, ac_pdu.len, deadline) != 0) {
        free(ac_var.data);
        free(ac_pdu.data);
        free(pc_map);
        transport_close(&t);
        return;
    }
    free(ac_var.data);
    free(ac_pdu.data);

    uint32_t send_pdu_limit = peer_max_pdu < DEFAULT_MAX_PDU_SIZE ? peer_max_pdu : DEFAULT_MAX_PDU_SIZE;

    while (!scp_stop_requested(srv)) {
        uint8_t rx_pc = 0u;
        DicomDataset cmd;
        ByteBuf ds_bytes = {NULL, 0u, 0u};
        int has_ds = 0;
        int cmd_invalid = 0;
        memset(&cmd, 0, sizeof(cmd));
        int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &cmd, &ds_bytes, &has_ds, &cmd_invalid, 1, now_ms() + 15000LL);
        if (rx != 0) {
            if (rx == -3) {
                uint8_t ab[4] = {0u, 0u, 2u, 6u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            } else if (rx == -2) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            }
            free(ds_bytes.data);
            break;
        }
        if (rx_pc == 0u || pc_map[rx_pc].pc_id != rx_pc) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            free_dataset_tags_locked(&cmd);
            free(ds_bytes.data);
            break;
        }
        uint16_t cf = cmd_get_u16(&cmd, 0x0100u, 0u);
        const DicomTag* mid_tag = find_tag_locked(&cmd, 0x0000u, 0x0110u);
        const int has_valid_mid = (mid_tag && mid_tag->value && mid_tag->len == 2u);
        uint16_t msg_id = has_valid_mid ? read_u16_le_mem(mid_tag->value) : 0u;
        const char* sop_cls = cmd_get_str(&cmd, 0x0002u);

        if (cf == 0x0030u && !has_ds) { /* C-ECHO-RQ */
            if (!has_valid_mid) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            const DicomTag* cls_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x0002u);
            char norm_cls[80];
            int norm_cls_ok = normalize_uid_bytes_copy(
                cls_cmd_tag ? cls_cmd_tag->value : NULL,
                cls_cmd_tag ? cls_cmd_tag->len : 0u,
                norm_cls, sizeof(norm_cls));
            const char* resp_cls = (norm_cls_ok > 0) ? norm_cls : sop_cls;
            uint16_t echo_st = 0xC000u;
            if (!cmd_invalid && norm_cls_ok > 0 && is_valid_uid_str(norm_cls)) {
                if (strcmp(pc_map[rx_pc].abstract_syntax, kDicomVerificationSop) != 0 ||
                    strcmp(norm_cls, kDicomVerificationSop) != 0) {
                    echo_st = 0x0122u;
                } else {
                    echo_st = 0x0000u;
                }
            }
            ByteBuf tail = {NULL, 0u, 0u}, rsp = {NULL, 0u, 0u};
            uint8_t cf_b[2], mid_b[2], dst_b[2], st_b[2];
            write_u16_le_mem(cf_b, 0x8030u);
            write_u16_le_mem(mid_b, msg_id);
            write_u16_le_mem(dst_b, 0x0101u);
            write_u16_le_mem(st_b, echo_st);
            (void)encode_cmd_elem(&tail, 0x0002u, "UI", resp_cls, strlen(resp_cls));
            (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0120u, "US", mid_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0900u, "US", st_b, 2u);
            (void)finish_command_set(&tail, &rsp);
            (void)send_pdata_fragments(&t, rx_pc, 1, rsp.data, rsp.len, send_pdu_limit, now_ms() + 10000LL);
            free(tail.data);
            free(rsp.data);
        } else if (cf == 0x0001u && srv->has_store && has_ds && pc_map[rx_pc].pc_id == rx_pc) {
            if (!has_valid_mid) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            const DicomTag* cls_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x0002u);
            const DicomTag* inst_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x1000u);
            const DicomTag* prio_tag = find_tag_locked(&cmd, 0x0000u, 0x0700u);
            const int has_valid_prio =
                (prio_tag && prio_tag->value && prio_tag->len == 2u &&
                 read_u16_le_mem(prio_tag->value) <= 2u);
            char norm_cls[80], norm_inst[80];
            int norm_cls_ok = normalize_uid_bytes_copy(
                cls_cmd_tag ? cls_cmd_tag->value : NULL,
                cls_cmd_tag ? cls_cmd_tag->len : 0u,
                norm_cls, sizeof(norm_cls));
            int norm_inst_ok = normalize_uid_bytes_copy(
                inst_cmd_tag ? inst_cmd_tag->value : NULL,
                inst_cmd_tag ? inst_cmd_tag->len : 0u,
                norm_inst, sizeof(norm_inst));
            const char* raw_inst = (inst_cmd_tag && inst_cmd_tag->value) ? inst_cmd_tag->value : "";
            const char* resp_cls = (norm_cls_ok > 0) ? norm_cls : sop_cls;
            const char* resp_inst = (norm_inst_ok > 0) ? norm_inst : raw_inst;
            uint16_t status_code = 0xC000u;
            int aborted_store = 0;
            if (!cmd_invalid && has_valid_prio &&
                ds_bytes.len > 0u && norm_cls_ok > 0 && norm_inst_ok > 0 &&
                is_valid_uid_str(norm_cls) && is_valid_uid_str(norm_inst)) {
                if (strcmp(norm_cls, pc_map[rx_pc].abstract_syntax) != 0 ||
                    !is_supported_storage_sop(norm_cls)) {
                    status_code = 0x0122u;
                } else {
                    DicomDataset rx_ds;
                    memset(&rx_ds, 0, sizeof(rx_ds));
                    SpanReader dr = {ds_bytes.data, ds_bytes.len, 0u};
                    int dup_uid = 0;
                    int dup_tag = 0;
                    int32_t drc = parse_dataset_span(&dr, pc_map[rx_pc].explicit_vr, 0, 0, 0,
                                                     &rx_ds, &dup_uid, &dup_tag);
                    if (drc != SALUS_PACS_OK) {
                        if (dup_uid) {
                            status_code = 0xA900u;
                        } else if (dup_tag) {
                            status_code = 0xC000u;
                        } else if (drc == SALUS_PACS_ERR_IO || drc == SALUS_PACS_ERR_FULL) {
                            status_code = 0xA700u;
                        } else {
                            aborted_store = 1;
                        }
                    } else {
                        const char* ts_uid = pc_map[rx_pc].explicit_vr ? kDicomTsExplicitLe : kDicomTsImplicitLe;
                        const DicomTag* ds_cls_tag = find_tag_locked(&rx_ds, 0x0008u, 0x0016u);
                        const DicomTag* ds_inst_tag = find_tag_locked(&rx_ds, 0x0008u, 0x0018u);
                        const int cls_bad_vr = (ds_cls_tag && !vr_eq(ds_cls_tag->vr, "UI"));
                        const int inst_bad_vr = (ds_inst_tag && !vr_eq(ds_inst_tag->vr, "UI"));
                        char ds_cls[80], ds_inst[80];
                        int ds_cls_rc = cls_bad_vr ? -1 : normalize_uid_bytes_copy(
                            ds_cls_tag ? ds_cls_tag->value : NULL,
                            ds_cls_tag ? ds_cls_tag->len : 0u,
                            ds_cls, sizeof(ds_cls));
                        int ds_inst_rc = inst_bad_vr ? -1 : normalize_uid_bytes_copy(
                            ds_inst_tag ? ds_inst_tag->value : NULL,
                            ds_inst_tag ? ds_inst_tag->len : 0u,
                            ds_inst, sizeof(ds_inst));
                        int uid_mismatch =
                            (ds_cls_rc < 0 || (ds_cls_rc > 0 && strcmp(ds_cls, norm_cls) != 0)) ||
                            (ds_inst_rc < 0 || (ds_inst_rc > 0 && strcmp(ds_inst, norm_inst) != 0));
                        if (uid_mismatch) {
                            status_code = 0xA900u;
                        } else {
                            int32_t ins_rc = SALUS_PACS_OK;
                            if (ds_cls_rc == 0) ins_rc = set_tag_locked(&rx_ds, "00080016", "UI", norm_cls);
                            if (ins_rc == SALUS_PACS_OK && ds_inst_rc == 0) {
                                ins_rc = set_tag_locked(&rx_ds, "00080018", "UI", norm_inst);
                            }
                            if (ins_rc != SALUS_PACS_OK) {
                                status_code = 0xA700u;
                            } else {
                                char* out_path = (char*)malloc(strlen(srv->store_dir) + strlen(norm_inst) + 8u);
                                if (!out_path) {
                                    status_code = 0xA700u;
                                } else {
                                    int conflict = 0;
                                    snprintf(out_path, strlen(srv->store_dir) + strlen(norm_inst) + 8u,
                                             "%s/%s.dcm", srv->store_dir, norm_inst);
                                    if (write_part10_non_overwriting_locked(&rx_ds, out_path, ts_uid, &conflict) == SALUS_PACS_OK) {
                                        pthread_mutex_lock(&srv->mu);
                                        srv->received_count += 1;
                                        pthread_mutex_unlock(&srv->mu);
                                        status_code = 0x0000u;
                                    } else if (conflict) {
                                        status_code = 0xC001u;
                                    } else {
                                        status_code = 0xA700u;
                                    }
                                    free(out_path);
                                }
                            }
                        }
                    }
                    free_dataset_tags_locked(&rx_ds);
                }
            }
            if (aborted_store) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            ByteBuf tail = {NULL, 0u, 0u}, rsp = {NULL, 0u, 0u};
            uint8_t cf_b[2], mid_b[2], dst_b[2], st_b[2];
            write_u16_le_mem(cf_b, 0x8001u);
            write_u16_le_mem(mid_b, msg_id);
            write_u16_le_mem(dst_b, 0x0101u);
            write_u16_le_mem(st_b, status_code);
            (void)encode_cmd_elem(&tail, 0x0002u, "UI", resp_cls, strlen(resp_cls));
            (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0120u, "US", mid_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0900u, "US", st_b, 2u);
            if (resp_inst[0] != '\0') {
                (void)encode_cmd_elem(&tail, 0x1000u, "UI", resp_inst, strlen(resp_inst));
            }
            (void)finish_command_set(&tail, &rsp);
            (void)send_pdata_fragments(&t, rx_pc, 1, rsp.data, rsp.len, send_pdu_limit, now_ms() + 10000LL);
            free(tail.data);
            free(rsp.data);
        } else {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            free_dataset_tags_locked(&cmd);
            free(ds_bytes.data);
            break;
        }
        free_dataset_tags_locked(&cmd);
        free(ds_bytes.data);
    }
    free(pc_map);
    transport_close(&t);
}

static int parse_bind_host(const char* raw_host, char* bare_buf, size_t bare_cap) {
    if (!raw_host || raw_host[0] == '\0' || !bare_buf || bare_cap < 4u) return 0;
    size_t n = strlen(raw_host);
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)raw_host[i];
        if (c <= 0x20u || c == 0x7Fu) return 0;
    }
    const char* start = raw_host;
    size_t len = n;
    int bracketed = 0;
    if (raw_host[0] == '[') {
        if (n <= 2u || raw_host[n - 1u] != ']') return 0;
        start = raw_host + 1;
        len = n - 2u;
        bracketed = 1;
    } else if (strchr(raw_host, '[') != NULL || strchr(raw_host, ']') != NULL) {
        return 0;
    }
    if (len == 0u || len >= bare_cap) return 0;
    memcpy(bare_buf, start, len);
    bare_buf[len] = '\0';
    if (strchr(bare_buf, '[') != NULL || strchr(bare_buf, ']') != NULL) return 0;

    char ip_only[512];
    const char* pct = strchr(bare_buf, '%');
    size_t ip_len = pct ? (size_t)(pct - bare_buf) : len;
    if (pct && pct[1] == '\0') return 0;
    if (ip_len == 0u || ip_len >= sizeof(ip_only)) return 0;
    memcpy(ip_only, bare_buf, ip_len);
    ip_only[ip_len] = '\0';

    struct in_addr ipv4;
    struct in6_addr ipv6;
    if (!bracketed && !pct && inet_pton(AF_INET, ip_only, &ipv4) == 1) return 1;
    if (inet_pton(AF_INET6, ip_only, &ipv6) == 1) return 1;
    if (bracketed || pct || strchr(bare_buf, ':') != NULL) return 0;
    return 1;
}

static void* scp_conn_worker(void* arg) {
    ScpConnArg* ca = (ScpConnArg*)arg;
    DimseServerSlot* srv = ca->srv;
    int cfd = ca->cfd;
    free(ca);
    scp_handle_connection(srv, cfd);
    pthread_mutex_lock(&srv->mu);
    srv->active_conns -= 1;
    pthread_cond_broadcast(&srv->conn_cv);
    pthread_mutex_unlock(&srv->mu);
    return NULL;
}

static void* scp_accept_loop(void* arg) {
    DimseServerSlot* srv = (DimseServerSlot*)arg;
    while (!scp_stop_requested(srv)) {
        struct pollfd pfds[2];
        pfds[0].fd = srv->listen_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = srv->wake_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        int rc = poll(pfds, 2, 200);
        if (rc <= 0) continue;
        if (pfds[1].revents & POLLIN) break;
        if (pfds[0].revents & POLLIN) {
            int cfd = accept(srv->listen_fd, NULL, NULL);
            if (cfd < 0) continue;

            pthread_mutex_lock(&srv->mu);
            if (srv->stop_requested || srv->active_conns >= SALUS_PACS_MAX_SCP_CONCURRENCY) {
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
                continue;
            }
            srv->active_conns += 1;
            pthread_mutex_unlock(&srv->mu);

            ScpConnArg* ca = (ScpConnArg*)malloc(sizeof(ScpConnArg));
            pthread_attr_t attr;
            if (!ca || pthread_attr_init(&attr) != 0) {
                free(ca);
                pthread_mutex_lock(&srv->mu);
                srv->active_conns -= 1;
                pthread_cond_broadcast(&srv->conn_cv);
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
                continue;
            }
            (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            ca->srv = srv;
            ca->cfd = cfd;
            pthread_t worker_th;
            int prc = pthread_create(&worker_th, &attr, scp_conn_worker, ca);
            (void)pthread_attr_destroy(&attr);
            if (prc != 0) {
                free(ca);
                pthread_mutex_lock(&srv->mu);
                srv->active_conns -= 1;
                pthread_cond_broadcast(&srv->conn_cv);
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
            }
        }
    }
    return NULL;
}

static int32_t start_scp_common(const char* bind_host, const char* ae_title, int32_t port, const char* store_dir,
                                int use_tls, int require_ae_cert_match,
                                const char* cert_pem, const char* key_pem, const char* ca_pem) {
    char bare_host[512];
    if (!parse_bind_host(bind_host, bare_host, sizeof(bare_host)) ||
        !is_valid_ae(ae_title) || port < 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    int has_store = (store_dir && store_dir[0] != '\0');
    if (has_store) {
        struct stat st;
        if (strlen(store_dir) >= 1024u || stat(store_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            return SALUS_PACS_ERR_INVALID;
        }
    }
    if (require_ae_cert_match && (!use_tls || !ca_pem || !*ca_pem)) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (use_tls) {
#if defined(SALUS_PACS_NO_TLS)
        (void)cert_pem; (void)key_pem; (void)ca_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!cert_pem || !*cert_pem || !key_pem || !*key_pem) return SALUS_PACS_ERR_INVALID;
#endif
    }

#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* tls_ctx = NULL;
    if (use_tls) {
        tls_ctx = SSL_CTX_new(TLS_server_method());
        if (!tls_ctx) return SALUS_PACS_ERR_IO;
        if (SSL_CTX_set_min_proto_version(tls_ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_use_certificate_chain_file(tls_ctx, cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(tls_ctx, key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(tls_ctx) != 1) {
            SSL_CTX_free(tls_ctx);
            return SALUS_PACS_ERR_INVALID;
        }
        if (ca_pem && *ca_pem) {
            if (SSL_CTX_load_verify_locations(tls_ctx, ca_pem, NULL) != 1) {
                SSL_CTX_free(tls_ctx);
                return SALUS_PACS_ERR_INVALID;
            }
            SSL_CTX_set_verify(tls_ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
        }
    }
#endif

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;
    if (getaddrinfo(bare_host, port_str, &hints, &res) != 0 || !res) {
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    int lfd = -1;
    for (struct addrinfo* rp = res; rp != NULL; rp = rp->ai_next) {
        int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        int yes = 1;
        (void)setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(sfd, rp->ai_addr, rp->ai_addrlen) == 0 && listen(sfd, 32) == 0) {
            lfd = sfd;
            break;
        }
        close(sfd);
    }
    freeaddrinfo(res);
    if (lfd < 0) {
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    struct sockaddr_storage bound_addr;
    socklen_t alen = sizeof(bound_addr);
    if (getsockname(lfd, (struct sockaddr*)&bound_addr, &alen) != 0) {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    int32_t bound_port = 0;
    if (bound_addr.ss_family == AF_INET) {
        bound_port = (int32_t)ntohs(((const struct sockaddr_in*)&bound_addr)->sin_port);
    } else if (bound_addr.ss_family == AF_INET6) {
        bound_port = (int32_t)ntohs(((const struct sockaddr_in6*)&bound_addr)->sin6_port);
    } else {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    pthread_mutex_lock(&g_srv_mu);
    int found = -1;
    for (int i = 0; i < MAX_SERVERS; ++i) {
        if (!g_srv[i].in_use) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        pthread_mutex_unlock(&g_srv_mu);
        close(fds[0]); close(fds[1]); close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_FULL;
    }
    DimseServerSlot* s = &g_srv[found];
    uint32_t next_gen = (s->gen & 0x7FFFFFu) + 1u;
    if (next_gen == 0u || next_gen > 0x7FFFFFu) next_gen = 1u;
    memset(s, 0, sizeof(*s));
    s->in_use = 1;
    s->gen = next_gen;
    snprintf(s->ae_title, sizeof(s->ae_title), "%s", ae_title);
    if (has_store) snprintf(s->store_dir, sizeof(s->store_dir), "%s", store_dir);
    s->has_store = has_store;
    s->tls_enabled = use_tls;
    s->require_ae_cert_match = require_ae_cert_match;
    s->listen_fd = lfd;
    s->wake_pipe[0] = fds[0];
    s->wake_pipe[1] = fds[1];
    s->port = bound_port;
    s->stop_requested = 0;
    s->active_conns = 0;
    s->received_count = 0;
#if !defined(SALUS_PACS_NO_TLS)
    s->tls_ctx = tls_ctx;
#endif
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->conn_cv, NULL);
    int32_t handle = encode_srv_handle(found, next_gen);
    if (pthread_create(&s->thread, NULL, scp_accept_loop, s) != 0) {
        pthread_cond_destroy(&s->conn_cv);
        pthread_mutex_destroy(&s->mu);
        s->in_use = 0;
        pthread_mutex_unlock(&g_srv_mu);
        close(fds[0]); close(fds[1]); close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    pthread_mutex_unlock(&g_srv_mu);
    (void)pthread_once(&g_srv_atexit_once, register_srv_atexit_once);
    return handle;
}

int32_t salus_rt_dimse_echo_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port) {
    return start_scp_common(bind_host, ae_title, port, "", 0, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port) {
    return start_scp_common("127.0.0.1", ae_title, port, "", 0, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port,
                                            const char* store_dir) {
    return start_scp_common(bind_host, ae_title, port, store_dir, 0, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start(const char* ae_title, int32_t port, const char* store_dir) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, 0, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start_tls_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                const char* store_dir,
                                                const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common(bind_host, ae_title, port, store_dir, 1, 0, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_tls(const char* ae_title, int32_t port, const char* store_dir,
                                           const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, 1, 0, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_mtls_ae_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                    const char* store_dir,
                                                    const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common(bind_host, ae_title, port, store_dir, 1, 1, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_mtls_ae(const char* ae_title, int32_t port, const char* store_dir,
                                               const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, 1, 1, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_scp_port(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    int32_t p = s ? s->port : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_srv_mu);
    return p;
}

int32_t salus_rt_dimse_scp_received_count(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    if (!s) {
        pthread_mutex_unlock(&g_srv_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    pthread_mutex_lock(&s->mu);
    int32_t c = s->received_count;
    pthread_mutex_unlock(&s->mu);
    pthread_mutex_unlock(&g_srv_mu);
    return c;
}

int32_t salus_rt_dimse_scp_stop(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    if (!s) {
        pthread_mutex_unlock(&g_srv_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    pthread_mutex_lock(&s->mu);
    s->stop_requested = 1;
    pthread_mutex_unlock(&s->mu);
    const char wake = 'x';
    if (write(s->wake_pipe[1], &wake, 1) < 0) {}
    pthread_t th = s->thread;
    /* Mark closing immediately to prevent ABA reuse while joining without releasing slot early */
    s->closing = 1;
    pthread_mutex_unlock(&g_srv_mu);

    (void)pthread_join(th, NULL);

    pthread_mutex_lock(&s->mu);
    while (s->active_conns > 0) {
        pthread_cond_wait(&s->conn_cv, &s->mu);
    }
    pthread_mutex_unlock(&s->mu);

    pthread_mutex_lock(&g_srv_mu);
    close(s->listen_fd);
    close(s->wake_pipe[0]);
    close(s->wake_pipe[1]);
#if !defined(SALUS_PACS_NO_TLS)
    if (s->tls_ctx) SSL_CTX_free(s->tls_ctx);
#endif
    pthread_cond_destroy(&s->conn_cv);
    pthread_mutex_destroy(&s->mu);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_srv_mu);
    return SALUS_PACS_OK;
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    return salus_rt_dimse_scp_stop(server_handle);
}

static void pacs_stop_all_servers_atexit(void) {
    for (int i = 0; i < MAX_SERVERS; ++i) {
        int32_t handle = 0;
        pthread_mutex_lock(&g_srv_mu);
        if (g_srv[i].in_use && !g_srv[i].closing && g_srv[i].gen > 0u) {
            handle = encode_srv_handle(i, g_srv[i].gen);
        }
        pthread_mutex_unlock(&g_srv_mu);
        if (handle > 0) {
            (void)salus_rt_dimse_scp_stop(handle);
        }
    }
}

static int scu_connect_assoc(const char* host, int32_t port,
                             const char* calling_ae, const char* called_ae,
                             const char* abstract_uid,
                             int use_tls, const char* ca_pem,
                             const char* client_cert_pem, const char* client_key_pem,
                             int64_t deadline,
                             DimseTransport* out_t, char out_ts[65], uint32_t* out_max_pdu) {
    if (!host || !*host || !is_valid_ae(calling_ae) || !is_valid_ae(called_ae) ||
        port <= 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    char bare_host[512];
    if (!parse_bind_host(host, bare_host, sizeof(bare_host))) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (use_tls) {
#if defined(SALUS_PACS_NO_TLS)
        (void)ca_pem; (void)client_cert_pem; (void)client_key_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!ca_pem || !*ca_pem) return SALUS_PACS_ERR_INVALID;
        int has_cert = (client_cert_pem && *client_cert_pem);
        int has_key = (client_key_pem && *client_key_pem);
        if (has_cert != has_key) return SALUS_PACS_ERR_INVALID;
#endif
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    if (getaddrinfo(bare_host, port_s, &hints, &res) != 0 || !res) {
        return SALUS_PACS_ERR_IO;
    }

    int fd = -1;
    for (struct addrinfo* rp = res; rp != NULL; rp = rp->ai_next) {
        int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        if (set_nonblocking_and_nosigpipe(sfd) != 0) {
            close(sfd);
            continue;
        }
        int crc = connect(sfd, rp->ai_addr, rp->ai_addrlen);
        if (crc == 0) {
            fd = sfd;
            break;
        }
        if (errno == EINPROGRESS) {
            if (wait_fd_rw(sfd, 1, deadline) == 0) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(sfd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    fd = sfd;
                    break;
                }
            }
        }
        close(sfd);
    }
    freeaddrinfo(res);
    if (fd < 0) return SALUS_PACS_ERR_IO;

    memset(out_t, 0, sizeof(*out_t));
    out_t->fd = fd;
    out_t->wake_fd = -1;

#if !defined(SALUS_PACS_NO_TLS)
    if (use_tls) {
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) {
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
        if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_load_verify_locations(ctx, ca_pem, NULL) != 1) {
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_INVALID;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        if (client_cert_pem && *client_cert_pem) {
            if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
                SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
                SSL_CTX_check_private_key(ctx) != 1) {
                SSL_CTX_free(ctx);
                transport_close(out_t);
                return SALUS_PACS_ERR_INVALID;
            }
        }
        SSL* ssl = SSL_new(ctx);
        if (!ssl || SSL_set_fd(ssl, fd) != 1) {
            if (ssl) SSL_free(ssl);
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
        unsigned char ipbuf[16];
        int is_ip = (inet_pton(AF_INET, bare_host, ipbuf) == 1 || inet_pton(AF_INET6, bare_host, ipbuf) == 1);
        if (!is_ip) (void)SSL_set_tlsext_host_name(ssl, bare_host);
        int id_ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), bare_host)
                          : X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), bare_host, 0);
        if (id_ok != 1) {
            SSL_free(ssl);
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_INVALID;
        }
        out_t->ctx = ctx;
        out_t->ssl = ssl;
        while (1) {
            if (now_ms() >= deadline) {
                transport_close(out_t);
                return SALUS_PACS_ERR_IO;
            }
            ERR_clear_error();
            int rc = SSL_connect(ssl);
            if (rc == 1) break;
            int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw(fd, err == SSL_ERROR_WANT_WRITE, deadline) != 0) {
                    transport_close(out_t);
                    return SALUS_PACS_ERR_IO;
                }
                continue;
            }
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
    }
#endif

    ByteBuf rq = {NULL, 0u, 0u}, ac = {NULL, 0u, 0u};
    if (build_assoc_rq(calling_ae, called_ae, abstract_uid, &rq) != 0 ||
        transport_write_all(out_t, rq.data, rq.len, deadline) != 0) {
        free(rq.data);
        transport_close(out_t);
        return SALUS_PACS_ERR_IO;
    }
    free(rq.data);
    uint8_t ptype = 0u;
    int ac_rx = read_pdu(out_t, &ptype, &ac, deadline);
    if (ac_rx != 0 || ptype != 0x02u ||
        parse_assoc_ac(ac.data, ac.len, 1u, out_ts, out_max_pdu) != 0) {
        if (ac_rx == -2) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(out_t, 0x07u, ab, deadline);
        }
        free(ac.data);
        transport_close(out_t);
        return SALUS_PACS_ERR_IO;
    }
    free(ac.data);
    return SALUS_PACS_OK;
}

static void scu_release_and_close(DimseTransport* t, int64_t deadline_ms) {
    uint8_t z[4] = {0u, 0u, 0u, 0u};
    if (send_simple_pdu(t, 0x05u, z, deadline_ms) == 0) {
        ByteBuf rp = {NULL, 0u, 0u};
        uint8_t ptype = 0u;
        (void)read_pdu(t, &ptype, &rp, deadline_ms);
        free(rp.data);
    }
    transport_close(t);
}

static int validate_scu_response_cmd(const DicomDataset* rsp_cmd, uint16_t expected_cf,
                                     uint16_t expected_msg_id, const char* expected_sop_cls,
                                     const char* expected_sop_inst) {
    const DicomTag* cf_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0100u);
    const DicomTag* dst_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0800u);
    const DicomTag* mid_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0120u);
    const DicomTag* st_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0900u);
    if (!cf_tag || cf_tag->len != 2u || !dst_tag || dst_tag->len != 2u ||
        !mid_tag || mid_tag->len != 2u || !st_tag || st_tag->len != 2u) {
        return -1;
    }
    uint16_t rsp_cf = read_u16_le_mem(cf_tag->value);
    uint16_t rsp_mid = read_u16_le_mem(mid_tag->value);
    uint16_t rsp_st = read_u16_le_mem(st_tag->value);
    if (rsp_cf != expected_cf || rsp_mid != expected_msg_id || rsp_st != 0x0000u) return -1;

    const DicomTag* cls_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0002u);
    if (cls_tag) {
        char norm_cls[80];
        if (normalize_uid_bytes_copy(cls_tag->value, cls_tag->len, norm_cls, sizeof(norm_cls)) <= 0 ||
            strcmp(norm_cls, expected_sop_cls) != 0) {
            return -1;
        }
    }
    if (expected_sop_inst) {
        const DicomTag* inst_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x1000u);
        if (inst_tag) {
            char norm_inst[80];
            if (normalize_uid_bytes_copy(inst_tag->value, inst_tag->len, norm_inst, sizeof(norm_inst)) <= 0 ||
                strcmp(norm_inst, expected_sop_inst) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int32_t scu_c_echo_impl(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int use_tls, const char* ca_pem,
                               const char* client_cert_pem, const char* client_key_pem,
                               int32_t timeout_ms) {
    if (timeout_ms <= 0) return SALUS_PACS_ERR_INVALID;
    int64_t deadline = now_ms() + (int64_t)timeout_ms;
    DimseTransport t;
    char ts_uid[65];
    uint32_t max_pdu = DEFAULT_MAX_PDU_SIZE;
    int32_t crc = scu_connect_assoc(host, port, calling_ae, called_ae, kDicomVerificationSop,
                                    use_tls, ca_pem, client_cert_pem, client_key_pem,
                                    deadline, &t, ts_uid, &max_pdu);
    if (crc != SALUS_PACS_OK) return crc;

    ByteBuf tail = {NULL, 0u, 0u}, cmd_rq = {NULL, 0u, 0u}, ds_rx = {NULL, 0u, 0u};
    uint8_t cf_b[2], mid_b[2], dst_b[2];
    write_u16_le_mem(cf_b, 0x0030u);
    write_u16_le_mem(mid_b, 1u);
    write_u16_le_mem(dst_b, 0x0101u);
    (void)encode_cmd_elem(&tail, 0x0002u, "UI", kDicomVerificationSop, strlen(kDicomVerificationSop));
    (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0110u, "US", mid_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
    (void)finish_command_set(&tail, &cmd_rq);
    free(tail.data);

    if (send_pdata_fragments(&t, 1u, 1, cmd_rq.data, cmd_rq.len, max_pdu, deadline) != 0) {
        free(cmd_rq.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(cmd_rq.data);

    uint8_t allowed_pc[256];
    memset(allowed_pc, 0, sizeof(allowed_pc));
    allowed_pc[1u] = 1u;
    uint8_t rx_pc = 0u;
    DicomDataset rsp_cmd;
    int has_ds = 0;
    int cmd_invalid = 0;
    memset(&rsp_cmd, 0, sizeof(rsp_cmd));
    int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &rsp_cmd, &ds_rx, &has_ds, &cmd_invalid, 0, deadline);
    if (rx != 0 || cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u) {
        if (rx == -3) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        } else if (rx == -2 || (rx == 0 && (cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        }
        free_dataset_tags_locked(&rsp_cmd);
        free(ds_rx.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(ds_rx.data);
    int ok = (validate_scu_response_cmd(&rsp_cmd, 0x8030u, 1u, kDicomVerificationSop, NULL) == 0);
    free_dataset_tags_locked(&rsp_cmd);
    scu_release_and_close(&t, deadline);
    return ok ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
}

static int clone_dataset_locked(const DicomDataset* src, DicomDataset* dst) {
    memset(dst, 0, sizeof(*dst));
    dst->in_use = 1;
    dst->gen = src->gen;
    if (src->count == 0u) return 0;
    dst->tags = (DicomTag*)calloc(src->count, sizeof(DicomTag));
    if (!dst->tags) return -1;
    dst->cap = src->count;
    for (size_t i = 0u; i < src->count; ++i) {
        const DicomTag* st = &src->tags[i];
        DicomTag* dt = &dst->tags[dst->count];
        dt->group = st->group;
        dt->elem = st->elem;
        memcpy(dt->tag_hex, st->tag_hex, sizeof(dt->tag_hex));
        memcpy(dt->vr, st->vr, sizeof(dt->vr));
        dt->len = st->len;
        if (st->value) {
            dt->value = (char*)malloc(st->len + 1u);
            if (!dt->value) {
                free_dataset_tags_locked(dst);
                return -1;
            }
            if (st->len > 0u) memcpy(dt->value, st->value, st->len);
            dt->value[st->len] = '\0';
        }
        dst->count++;
        if (st->seq_count > 0u) {
            dt->seq_items = (DicomDataset*)calloc(st->seq_count, sizeof(DicomDataset));
            if (!dt->seq_items) {
                free_dataset_tags_locked(dst);
                return -1;
            }
            dt->seq_cap = st->seq_count;
            for (size_t k = 0u; k < st->seq_count; ++k) {
                DicomDataset tmp_item;
                if (clone_dataset_locked(&st->seq_items[k], &tmp_item) != 0) {
                    free_dataset_tags_locked(dst);
                    return -1;
                }
                dt->seq_items[dt->seq_count++] = tmp_item;
            }
        }
    }
    size_t ncap = 64u;
    while (ncap < dst->count * 2u) ncap *= 2u;
    if (tag_index_rebuild(dst, ncap) != 0) {
        free_dataset_tags_locked(dst);
        return -1;
    }
    return 0;
}

static int32_t scu_c_store_impl(const char* host, int32_t port,
                                const char* calling_ae, const char* called_ae,
                                int32_t dataset_handle,
                                int use_tls, const char* ca_pem,
                                const char* client_cert_pem, const char* client_key_pem,
                                int32_t timeout_ms) {
    if (timeout_ms <= 0) return SALUS_PACS_ERR_INVALID;
    int64_t deadline = now_ms() + (int64_t)timeout_ms;
    char sop_class[65], sop_inst[65];
    DicomDataset snap;
    memset(&snap, 0, sizeof(snap));

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(dataset_handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* sc_tag = find_tag_locked(ds, 0x0008u, 0x0016u);
    const DicomTag* si_tag = find_tag_locked(ds, 0x0008u, 0x0018u);
    int sc_rc = sc_tag
        ? normalize_uid_bytes_copy(sc_tag->value, sc_tag->len, sop_class, sizeof(sop_class))
        : 0;
    if (sc_rc < 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (sc_rc == 0) snprintf(sop_class, sizeof(sop_class), "%s", kDicomCtStorageSop);

    int si_rc = si_tag
        ? normalize_uid_bytes_copy(si_tag->value, si_tag->len, sop_inst, sizeof(sop_inst))
        : 0;
    if (si_rc < 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (si_rc == 0) {
        uint8_t uid_key[32];
        if (copy_uid_key(uid_key) != 0) {
            pthread_mutex_unlock(&g_pacs_mu);
            return SALUS_PACS_ERR_IO;
        }
        char seed_buf[64];
        snprintf(seed_buf, sizeof(seed_buf), "%p:%u", (const void*)ds, (unsigned)ds->gen);
        format_hmac_uid(uid_key, "cstore-default", seed_buf, sop_inst);
        salus_sha256_wipe(uid_key, sizeof(uid_key));
    }
    if (!is_valid_uid_str(sop_class) || !is_valid_uid_str(sop_inst)) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (clone_dataset_locked(ds, &snap) != 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    if ((sc_rc == 0 && set_tag_locked(&snap, "00080016", "UI", sop_class) != SALUS_PACS_OK) ||
        (si_rc == 0 && set_tag_locked(&snap, "00080018", "UI", sop_inst) != SALUS_PACS_OK)) {
        free_dataset_tags_locked(&snap);
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    pthread_mutex_unlock(&g_pacs_mu);

    DimseTransport t;
    char ts_uid[65];
    uint32_t max_pdu = DEFAULT_MAX_PDU_SIZE;
    int32_t crc = scu_connect_assoc(host, port, calling_ae, called_ae, sop_class,
                                    use_tls, ca_pem, client_cert_pem, client_key_pem,
                                    deadline, &t, ts_uid, &max_pdu);
    if (crc != SALUS_PACS_OK) {
        free_dataset_tags_locked(&snap);
        return crc;
    }

    int use_explicit = (strcmp(ts_uid, kDicomTsExplicitLe) == 0);

    ByteBuf ds_encoded = {NULL, 0u, 0u};
    OutSink s_enc = {NULL, &ds_encoded};
    if (encode_dataset_body(&snap, use_explicit, 1, 0, &s_enc) != 0) {
        free(ds_encoded.data);
        free_dataset_tags_locked(&snap);
        scu_release_and_close(&t, deadline);
        return SALUS_PACS_ERR_IO;
    }
    free_dataset_tags_locked(&snap);

    ByteBuf tail = {NULL, 0u, 0u}, cmd_rq = {NULL, 0u, 0u}, ds_rx = {NULL, 0u, 0u};
    uint8_t cf_b[2], mid_b[2], pri_b[2], dst_b[2];
    write_u16_le_mem(cf_b, 0x0001u);
    write_u16_le_mem(mid_b, 1u);
    write_u16_le_mem(pri_b, 0u);
    write_u16_le_mem(dst_b, 0x0001u);
    (void)encode_cmd_elem(&tail, 0x0002u, "UI", sop_class, strlen(sop_class));
    (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0110u, "US", mid_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0700u, "US", pri_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
    (void)encode_cmd_elem(&tail, 0x1000u, "UI", sop_inst, strlen(sop_inst));
    (void)finish_command_set(&tail, &cmd_rq);
    free(tail.data);

    int tx_err = send_pdata_fragments(&t, 1u, 1, cmd_rq.data, cmd_rq.len, max_pdu, deadline) != 0 ||
                 send_pdata_fragments(&t, 1u, 0, ds_encoded.data, ds_encoded.len, max_pdu, deadline) != 0;
    free(cmd_rq.data);
    free(ds_encoded.data);
    if (tx_err) {
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }

    uint8_t allowed_pc[256];
    memset(allowed_pc, 0, sizeof(allowed_pc));
    allowed_pc[1u] = 1u;
    uint8_t rx_pc = 0u;
    DicomDataset rsp_cmd;
    int has_ds = 0;
    int cmd_invalid = 0;
    memset(&rsp_cmd, 0, sizeof(rsp_cmd));
    int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &rsp_cmd, &ds_rx, &has_ds, &cmd_invalid, 0, deadline);
    if (rx != 0 || cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u) {
        if (rx == -3) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        } else if (rx == -2 || (rx == 0 && (cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        }
        free_dataset_tags_locked(&rsp_cmd);
        free(ds_rx.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(ds_rx.data);
    int ok = (validate_scu_response_cmd(&rsp_cmd, 0x8001u, 1u, sop_class, sop_inst) == 0);
    free_dataset_tags_locked(&rsp_cmd);
    scu_release_and_close(&t, deadline);
    return ok ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
}

int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, 0, NULL, NULL, NULL, timeout_ms);
}

int32_t salus_rt_dimse_c_echo_tls(const char* host, int32_t port,
                                  const char* calling_ae, const char* called_ae,
                                  const char* ca_pem, const char* client_cert_pem,
                                  const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, 1, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

int32_t salus_rt_dimse_c_store(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int32_t dataset_handle, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, 0, NULL, NULL, NULL, timeout_ms);
}

int32_t salus_rt_dimse_c_store_tls(const char* host, int32_t port,
                                   const char* calling_ae, const char* called_ae,
                                   int32_t dataset_handle,
                                   const char* ca_pem, const char* client_cert_pem,
                                   const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, 1, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

#if defined(SALUS_ENABLE_PACS_FUZZ_HOOKS)
int32_t salus_rt_pacs_fuzz_ul_assoc_ac(const uint8_t* data, size_t len) {
    if (!data && len > 0u) return SALUS_PACS_ERR_INVALID;
    static const uint8_t empty = 0u;
    const uint8_t* ptr = data ? data : &empty;
    char ts_uid[65];
    uint32_t max_pdu = 0u;
    return (parse_assoc_ac(ptr, len, 1u, ts_uid, &max_pdu) == 0) ? SALUS_PACS_OK : SALUS_PACS_ERR_BAD_DICM;
}

int32_t salus_rt_pacs_fuzz_dataset_span(const uint8_t* data, size_t len, int32_t explicit_vr) {
    if (!data && len > 0u) return SALUS_PACS_ERR_INVALID;
    static const uint8_t empty = 0u;
    const uint8_t* ptr = data ? data : &empty;
    DicomDataset ds;
    memset(&ds, 0, sizeof(ds));
    SpanReader sr = {ptr, len, 0u};
    int32_t rc = parse_dataset_span(&sr, explicit_vr != 0, 0, 0, 0, &ds, NULL, NULL);
    free_dataset_tags_locked(&ds);
    return rc;
}

#endif
