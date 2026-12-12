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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#define MAX_TLS_SLOTS 64
#define MAX_RESP_SLOTS 64
#define MAX_TIMEOUT_MS 600000
#define MAX_IO_BYTES (4 * 1024 * 1024)

typedef struct {
    int in_use;
    int is_listener;
    int fd;
    int port;
    SSL_CTX* ctx;
    SSL* ssl;
    char* last_read;
    char proto[32];
} TlsSlot;

typedef struct {
    int in_use;
    int32_t status;
    char* body;
} HttpRespSlot;

static TlsSlot g_tls[MAX_TLS_SLOTS];
static HttpRespSlot g_resp[MAX_RESP_SLOTS];

static int valid_timeout(int32_t timeout_ms) {
    return timeout_ms >= 1 && timeout_ms <= MAX_TIMEOUT_MS;
}

static int wait_fd(int fd, short events, int32_t timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc == 0) return SALUS_NET_ERR_TIMEOUT;
    if (rc < 0) return SALUS_NET_ERR_IO;
    return SALUS_NET_OK;
}

static int set_socket_timeouts(int fd, int32_t timeout_ms) {
#if defined(SIGPIPE)
    (void)signal(SIGPIPE, SIG_IGN);
#endif
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) return -1;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) return -1;
    return 0;
}

static int has_crlf_or_ctl(const char* s, int forbid_space) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p == '\r' || *p == '\n' || *p < 0x20 || *p == 0x7F) return 1;
        if (forbid_space && (*p == ' ' || *p == '\t')) return 1;
    }
    return 0;
}

static int tcp_connect_timeout(const char* host, int32_t port, int32_t timeout_ms) {
    if (!host || host[0] == '\0' || port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;

    struct addrinfo* res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        return SALUS_NET_ERR_CONNECT;
    }

    int fd = -1;
    for (struct addrinfo* p = res; p != NULL; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            int wrc = wait_fd(fd, POLLOUT, timeout_ms);
            if (wrc != SALUS_NET_OK) {
                close(fd);
                fd = -1;
                if (wrc == SALUS_NET_ERR_TIMEOUT) {
                    freeaddrinfo(res);
                    return SALUS_NET_ERR_TIMEOUT;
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
            if (flags >= 0) fcntl(fd, F_SETFL, flags);
            set_socket_timeouts(fd, timeout_ms);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return (fd >= 0) ? fd : SALUS_NET_ERR_CONNECT;
}

static int apply_tls_profile(SSL_CTX* ctx, int32_t tls_profile) {
    int min_ver = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN) ? TLS1_2_VERSION : TLS1_3_VERSION;
    if (!SSL_CTX_set_min_proto_version(ctx, min_ver)) return -1;
    return 0;
}

static int alloc_tls_slot(void) {
    for (int i = 0; i < MAX_TLS_SLOTS; ++i) {
        if (!g_tls[i].in_use) {
            memset(&g_tls[i], 0, sizeof(g_tls[i]));
            g_tls[i].in_use = 1;
            g_tls[i].fd = -1;
            return i + 1;
        }
    }
    return SALUS_NET_ERR_FULL;
}

static int alloc_resp_slot(int32_t status, char* body) {
    for (int i = 0; i < MAX_RESP_SLOTS; ++i) {
        if (!g_resp[i].in_use) {
            g_resp[i].in_use = 1;
            g_resp[i].status = status;
            g_resp[i].body = body;
            return i + 1;
        }
    }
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

    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
    if (apply_tls_profile(ctx, tls_profile) != 0 ||
        SSL_CTX_use_certificate_chain_file(ctx, cert_pem) != 1 ||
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
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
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

    struct sockaddr_storage bound;
    socklen_t bound_len = sizeof(bound);
    int actual_port = port;
    if (getsockname(fd, (struct sockaddr*)&bound, &bound_len) == 0) {
        if (bound.ss_family == AF_INET) {
            actual_port = ntohs(((struct sockaddr_in*)&bound)->sin_port);
        } else if (bound.ss_family == AF_INET6) {
            actual_port = ntohs(((struct sockaddr_in6*)&bound)->sin6_port);
        }
    }

    int handle = alloc_tls_slot();
    if (handle < 1) {
        close(fd);
        SSL_CTX_free(ctx);
        return handle;
    }
    TlsSlot* slot = &g_tls[handle - 1];
    slot->is_listener = 1;
    slot->fd = fd;
    slot->port = actual_port;
    slot->ctx = ctx;
    return handle;
}

int32_t salus_rt_tls_listener_port(int32_t listener_handle) {
    if (listener_handle < 1 || listener_handle > MAX_TLS_SLOTS) return SALUS_NET_ERR_NOT_FOUND;
    TlsSlot* slot = &g_tls[listener_handle - 1];
    if (!slot->in_use || !slot->is_listener) return SALUS_NET_ERR_NOT_FOUND;
    return slot->port;
}

int32_t salus_rt_tls_accept(int32_t listener_handle, int32_t timeout_ms) {
    if (!valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    if (listener_handle < 1 || listener_handle > MAX_TLS_SLOTS) return SALUS_NET_ERR_NOT_FOUND;
    TlsSlot* lslot = &g_tls[listener_handle - 1];
    if (!lslot->in_use || !lslot->is_listener) return SALUS_NET_ERR_NOT_FOUND;

    int wrc = wait_fd(lslot->fd, POLLIN, timeout_ms);
    if (wrc != SALUS_NET_OK) return wrc;

    int cfd = accept(lslot->fd, NULL, NULL);
    if (cfd < 0) return SALUS_NET_ERR_IO;
    set_socket_timeouts(cfd, timeout_ms);

    SSL* ssl = SSL_new(lslot->ctx);
    if (!ssl) {
        close(cfd);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    SSL_set_fd(ssl, cfd);
    if (SSL_accept(ssl) != 1) {
        SSL_free(ssl);
        close(cfd);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }

    int handle = alloc_tls_slot();
    if (handle < 1) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(cfd);
        return handle;
    }
    TlsSlot* slot = &g_tls[handle - 1];
    slot->is_listener = 0;
    slot->fd = cfd;
    slot->ssl = ssl;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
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
    if (!host || host[0] == '\0' || !ca_pem || ca_pem[0] == '\0' || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }

    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
    if (apply_tls_profile(ctx, tls_profile) != 0) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    if (SSL_CTX_load_verify_locations(ctx, ca_pem, NULL) != 1) {
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

    if (client_cert_pem && client_cert_pem[0] != '\0' && client_key_pem && client_key_pem[0] != '\0') {
        if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
    }

    int fd = tcp_connect_timeout(host, port, timeout_ms);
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
    SSL_set_tlsext_host_name(ssl, host);
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    struct in_addr ipv4;
    struct in6_addr ipv6;
    if (inet_pton(AF_INET, host, &ipv4) == 1 || inet_pton(AF_INET6, host, &ipv6) == 1) {
        X509_VERIFY_PARAM_set1_ip_asc(param, host);
    } else {
        X509_VERIFY_PARAM_set1_host(param, host, 0);
    }

    if (SSL_connect(ssl) != 1) {
        long verify_res = SSL_get_verify_result(ssl);
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return (verify_res != X509_V_OK) ? SALUS_NET_ERR_TLS_VERIFY : SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    if (SSL_get_verify_result(ssl) != X509_V_OK) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }

    int handle = alloc_tls_slot();
    if (handle < 1) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(fd);
        SSL_CTX_free(ctx);
        return handle;
    }
    TlsSlot* slot = &g_tls[handle - 1];
    slot->is_listener = 0;
    slot->fd = fd;
    slot->ctx = ctx;
    slot->ssl = ssl;
    const char* ver = SSL_get_version(ssl);
    snprintf(slot->proto, sizeof(slot->proto), "%s", ver ? ver : "unknown");
    return handle;
}

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms) {
    if (!data || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    if (stream_handle < 1 || stream_handle > MAX_TLS_SLOTS) return SALUS_NET_ERR_NOT_FOUND;
    TlsSlot* slot = &g_tls[stream_handle - 1];
    if (!slot->in_use || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;

    set_socket_timeouts(slot->fd, timeout_ms);
    size_t total = strlen(data);
    size_t sent = 0;
    while (sent < total) {
        int n = SSL_write(slot->ssl, data + sent, (int)(total - sent));
        if (n <= 0) return SALUS_NET_ERR_IO;
        sent += (size_t)n;
    }
    return (int32_t)sent;
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    if (!valid_timeout(timeout_ms) || max_bytes < 1 || max_bytes > MAX_IO_BYTES) return "";
    if (stream_handle < 1 || stream_handle > MAX_TLS_SLOTS) return "";
    TlsSlot* slot = &g_tls[stream_handle - 1];
    if (!slot->in_use || slot->is_listener || !slot->ssl) return "";

    set_socket_timeouts(slot->fd, timeout_ms);
    char* buf = (char*)malloc((size_t)max_bytes + 1);
    if (!buf) return "";
    int n = SSL_read(slot->ssl, buf, max_bytes);
    if (n <= 0) {
        free(buf);
        return "";
    }
    buf[n] = '\0';
    free(slot->last_read);
    slot->last_read = buf;
    return slot->last_read;
}

const char* salus_rt_tls_protocol_version(int32_t stream_handle) {
    if (stream_handle < 1 || stream_handle > MAX_TLS_SLOTS) return "";
    TlsSlot* slot = &g_tls[stream_handle - 1];
    if (!slot->in_use || slot->is_listener) return "";
    return slot->proto;
}

int32_t salus_rt_tls_close(int32_t handle) {
    if (handle < 1 || handle > MAX_TLS_SLOTS) return SALUS_NET_ERR_NOT_FOUND;
    TlsSlot* slot = &g_tls[handle - 1];
    if (!slot->in_use) return SALUS_NET_ERR_NOT_FOUND;
    if (slot->ssl) {
        SSL_shutdown(slot->ssl);
        SSL_free(slot->ssl);
    }
    if (slot->fd >= 0) close(slot->fd);
    if (slot->ctx) SSL_CTX_free(slot->ctx);
    free(slot->last_read);
    memset(slot, 0, sizeof(*slot));
    slot->fd = -1;
    return SALUS_NET_OK;
}

static int parse_http_response(const char* raw, size_t raw_len, int32_t* out_status, char** out_body) {
    const char* hdr_end = strstr(raw, "\r\n\r\n");
    if (!hdr_end) return SALUS_NET_ERR_HTTP_PARSE;
    int status = 0;
    if (sscanf(raw, "HTTP/%*d.%*d %d", &status) != 1 || status < 100 || status > 599) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    const char* body_start = hdr_end + 4;
    size_t body_len = raw_len - (size_t)(body_start - raw);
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
    const char* b = body ? body : "";
    size_t blen = strlen(b);
    size_t cap = blen + 512 + strlen(host) + strlen(path) + strlen(ct);
    char* req = (char*)malloc(cap);
    if (!req) return NULL;
    int n = snprintf(
        req, cap,
        "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
        method, path, host, port, ct, blen, b);
    if (n < 0 || (size_t)n >= cap) {
        free(req);
        return NULL;
    }
    *out_len = (size_t)n;
    return req;
}

int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (!method || !host || !path || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    size_t req_len = 0;
    char* req = build_http_request(method, host, port, path, content_type, body, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int fd = tcp_connect_timeout(host, port, timeout_ms);
    if (fd < 0) {
        free(req);
        return fd;
    }
    size_t sent = 0;
    while (sent < req_len) {
#ifdef MSG_NOSIGNAL
        ssize_t n = send(fd, req + sent, req_len - sent, MSG_NOSIGNAL);
#else
        ssize_t n = send(fd, req + sent, req_len - sent, 0);
#endif
        if (n <= 0) {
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
    while (len + 1 < MAX_IO_BYTES) {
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
        ssize_t n = recv(fd, resp + len, cap - len - 1, 0);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(fd);
    resp[len] = '\0';

    int32_t status = 0;
    char* parsed_body = NULL;
    int prc = parse_http_response(resp, len, &status, &parsed_body);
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
    if (!method || !host || !path || !ca_pem || !valid_timeout(timeout_ms)) return SALUS_NET_ERR_INVALID;
    size_t req_len = 0;
    char* req = build_http_request(method, host, port, path, content_type, body, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int32_t stream = salus_rt_tls_connect(
        host, port, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
    if (stream < 1) {
        free(req);
        return stream;
    }
    int32_t wrc = salus_rt_tls_write_str(stream, req, timeout_ms);
    free(req);
    if (wrc < 0) {
        salus_rt_tls_close(stream);
        return wrc;
    }

    TlsSlot* slot = &g_tls[stream - 1];
    size_t cap = 65536;
    size_t len = 0;
    char* resp = (char*)malloc(cap);
    if (!resp) {
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_IO;
    }
    while (len + 1 < MAX_IO_BYTES) {
        if (len + 4096 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > MAX_IO_BYTES) ncap = MAX_IO_BYTES;
            char* tmp = (char*)realloc(resp, ncap);
            if (!tmp) {
                free(resp);
                salus_rt_tls_close(stream);
                return SALUS_NET_ERR_IO;
            }
            resp = tmp;
            cap = ncap;
        }
        int n = SSL_read(slot->ssl, resp + len, (int)(cap - len - 1));
        if (n <= 0) break;
        len += (size_t)n;
    }
    salus_rt_tls_close(stream);
    resp[len] = '\0';

    int32_t status = 0;
    char* parsed_body = NULL;
    int prc = parse_http_response(resp, len, &status, &parsed_body);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot(status, parsed_body);
}

int32_t salus_rt_http_response_status(int32_t resp_handle) {
    if (resp_handle < 1 || resp_handle > MAX_RESP_SLOTS || !g_resp[resp_handle - 1].in_use) {
        return SALUS_NET_ERR_NOT_FOUND;
    }
    return g_resp[resp_handle - 1].status;
}

const char* salus_rt_http_response_body(int32_t resp_handle) {
    if (resp_handle < 1 || resp_handle > MAX_RESP_SLOTS || !g_resp[resp_handle - 1].in_use) {
        return "";
    }
    return g_resp[resp_handle - 1].body ? g_resp[resp_handle - 1].body : "";
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    if (resp_handle < 1 || resp_handle > MAX_RESP_SLOTS || !g_resp[resp_handle - 1].in_use) {
        return SALUS_NET_ERR_NOT_FOUND;
    }
    free(g_resp[resp_handle - 1].body);
    g_resp[resp_handle - 1].body = NULL;
    g_resp[resp_handle - 1].in_use = 0;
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
    size_t cap = blen + 256 + strlen(ct);
    char* wire = (char*)malloc(cap);
    if (!wire) return SALUS_NET_ERR_IO;
    const char* reason = (status_code == 201) ? "Created" : (status_code == 200 ? "OK" : "Status");
    int n = snprintf(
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
