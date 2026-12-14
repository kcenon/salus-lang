/* Opt-in kcenon::network backend for runtime/abi/salus_rt_net.h.
 *
 * Tracks kcenon/network_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 *
 * Implements HTTP/1.1 & HTTPS/mTLS client requests directly via
 * kcenon::network::facade::http_facade::send_request and TLS 1.3 / mTLS
 * listener/stream primitives governed by kcenon::network::transport_security
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_net.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_NETWORK) && SALUS_USE_KCENON_NETWORK

#include <kcenon/network/facade/http_facade.h>
#include <kcenon/network/http/http_types.h>
#include <kcenon/network/result.h>
#include <kcenon/network/transport_security.h>

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kMaxSlots = 64;
constexpr int32_t kMaxTimeoutMs = SALUS_NET_MAX_TIMEOUT_MS;
constexpr int32_t kMaxIoBytes = SALUS_NET_MAX_IO_BYTES;

void ensure_sigpipe_ignored() noexcept {
#if defined(SIGPIPE)
    static const bool ignored = []() noexcept {
        std::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)ignored;
#endif
}

bool has_crlf_or_ctl(const char* s, bool forbid_space) noexcept {
    if (!s) return false;
    for (const auto* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        if (*p == '\r' || *p == '\n' || *p < 0x20 || *p == 0x7F) return true;
        if (forbid_space && (*p == ' ' || *p == '\t')) return true;
    }
    return false;
}

bool validate_utf8_stream_prefix(
    const unsigned char* s,
    std::size_t len,
    std::size_t& out_valid_len,
    std::size_t& out_pending_len) noexcept {
    std::size_t i = 0;
    while (i < len) {
        const unsigned char c = s[i];
        if (c == 0x00) return false;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return false;
        const std::size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        const std::size_t avail = len - i;
        const std::size_t check = (avail < w) ? avail : w;
        for (std::size_t k = 1; k < check; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return false;
        }
        if (check >= 2u) {
            const unsigned char second = s[i + 1];
            if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
                (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
                return false;
            }
        }
        if (avail < w) {
            out_valid_len = i;
            out_pending_len = avail;
            return true;
        }
        i += w;
    }
    out_valid_len = len;
    out_pending_len = 0;
    return true;
}

bool is_valid_utf8_no_nul(const unsigned char* s, std::size_t len) noexcept {
    std::size_t valid_len = 0;
    std::size_t pending_len = 0;
    return validate_utf8_stream_prefix(s, len, valid_len, pending_len) && pending_len == 0;
}

int32_t map_http_facade_error(int err_code, bool is_tls) noexcept {
    switch (err_code) {
        case kcenon::network::error_code::timed_out:
            return SALUS_NET_ERR_TIMEOUT;
        case kcenon::network::error_code::invalid_argument:
            return SALUS_NET_ERR_INVALID;
        case kcenon::network::error_code::tls_policy_rejected:
            return SALUS_NET_ERR_TLS_VERIFY;
        case kcenon::network::error_code::tls_handshake_failed:
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        case kcenon::network::error_code::protocol_violation:
        case kcenon::network::error_code::message_too_large:
            return SALUS_NET_ERR_HTTP_PARSE;
        case kcenon::network::error_code::io_error:
            return SALUS_NET_ERR_IO;
        case kcenon::network::error_code::connection_closed:
        case kcenon::network::error_code::connection_refused:
        case kcenon::network::error_code::name_resolution_failed:
        case kcenon::network::error_code::not_connected:
            return SALUS_NET_ERR_CONNECT;
        default:
            return is_tls ? SALUS_NET_ERR_TLS_HANDSHAKE : SALUS_NET_ERR_CONNECT;
    }
}

const char* http_reason_phrase(int32_t code) noexcept {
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

struct TlsSlot {
    std::mutex mu;
    bool is_listener = false;
    int fd = -1;
    int32_t port = 0;
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    std::string utf8_carry;
    std::string version_buf;

    ~TlsSlot() {
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
            ssl = nullptr;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        if (ctx) {
            SSL_CTX_free(ctx);
            ctx = nullptr;
        }
    }
};

struct HttpRespSlot {
    int32_t status = 0;
    std::string body;
};

struct NetRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<TlsSlot>, kMaxSlots> tls_slots;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<HttpRespSlot>, kMaxSlots> resp_slots;
};

NetRegistry& registry() noexcept {
    static auto* const state = new NetRegistry();
    return *state;
}

std::shared_ptr<TlsSlot> lookup_tls(int32_t handle) noexcept {
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.tls_slots.get_locked(handle);
}

std::shared_ptr<HttpRespSlot> lookup_resp(int32_t handle) noexcept {
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.resp_slots.get_locked(handle);
}

int32_t alloc_resp(int32_t status, std::string body) {
    auto slot = std::make_shared<HttpRespSlot>();
    slot->status = status;
    slot->body = std::move(body);
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.resp_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
}

kcenon::network::transport_security make_security(
    const char* host,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile) {
    kcenon::network::tls_policy_config cfg{};
    cfg.profile = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN)
        ? kcenon::network::tls_profile::standard_tls12
        : kcenon::network::tls_profile::messaging_tls13;
    cfg.verify_peer = true;
    cfg.reject_keylog_env = true;
    if (host && *host) cfg.server_name = host;
    if (ca_pem && *ca_pem) cfg.ca_bundle_path = ca_pem;
    if (client_cert_pem && *client_cert_pem) cfg.cert_chain_path = client_cert_pem;
    if (client_key_pem && *client_key_pem) cfg.private_key_path = client_key_pem;
    return kcenon::network::transport_security::tls_strict(std::move(cfg));
}

bool set_fd_timeout(int fd, int32_t timeout_ms) noexcept {
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) return false;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) return false;
    return true;
}

int wait_fd(int fd, short events, int32_t timeout_ms) noexcept {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms);
}

int32_t apply_min_tls_version(SSL_CTX* ctx, int32_t tls_profile) noexcept {
    const long min_ver = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN)
        ? TLS1_2_VERSION
        : TLS1_3_VERSION;
    return SSL_CTX_set_min_proto_version(ctx, min_ver) == 1
        ? SALUS_NET_OK
        : SALUS_NET_ERR_TLS_HANDSHAKE;
}

int32_t remaining_ms(std::chrono::steady_clock::time_point deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return 0;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return (ms < 1) ? 1 : ((ms > kMaxTimeoutMs) ? kMaxTimeoutMs : static_cast<int32_t>(ms));
}

int32_t drive_ssl_handshake_deadline(
    SSL* ssl,
    int fd,
    bool is_accept,
    std::chrono::steady_clock::time_point deadline) noexcept {
    const int orig_flags = ::fcntl(fd, F_GETFL, 0);
    if (orig_flags >= 0) {
        (void)::fcntl(fd, F_SETFL, orig_flags | O_NONBLOCK);
    }
    int32_t rc = SALUS_NET_OK;
    for (;;) {
        ERR_clear_error();
        errno = 0;
        const int r = is_accept ? SSL_accept(ssl) : SSL_connect(ssl);
        if (r == 1) break;
        const int err = SSL_get_error(ssl, r);
        if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
            if (!is_accept && SSL_get_verify_result(ssl) != X509_V_OK) {
                rc = SALUS_NET_ERR_TLS_VERIFY;
            } else {
                rc = SALUS_NET_ERR_TLS_HANDSHAKE;
            }
            break;
        }
        const int32_t rem = remaining_ms(deadline);
        if (rem <= 0) {
            rc = SALUS_NET_ERR_TIMEOUT;
            break;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
        pfd.revents = 0;
        const int pr = ::poll(&pfd, 1, rem);
        if (pr == 0) {
            rc = SALUS_NET_ERR_TIMEOUT;
            break;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = SALUS_NET_ERR_TLS_HANDSHAKE;
            break;
        }
    }
    if (orig_flags >= 0) {
        (void)::fcntl(fd, F_SETFL, orig_flags);
    }
    return rc;
}

} // namespace

extern "C" {

const char* salus_rt_net_backend_name(void) {
    return "kcenon::network";
}

int32_t salus_rt_tls_listen(
    const char* host,
    int32_t port,
    const char* cert_pem,
    const char* key_pem,
    const char* client_ca_pem,
    int32_t tls_profile) {
    if (!host || !*host || port < 0 || port > 65535 || !cert_pem || !*cert_pem || !key_pem || !*key_pem) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        (void)make_security(host, client_ca_pem, cert_pem, key_pem, tls_profile);

        SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
        if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
        if (apply_min_tls_version(ctx, tls_profile) != SALUS_NET_OK ||
            SSL_CTX_use_certificate_chain_file(ctx, cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
        if (client_ca_pem && *client_ca_pem) {
            if (SSL_CTX_load_verify_locations(ctx, client_ca_pem, nullptr) != 1) {
                SSL_CTX_free(ctx);
                return SALUS_NET_ERR_TLS_VERIFY;
            }
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
        }

        ensure_sigpipe_ignored();
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_IO;
        }
        int opt = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        if (std::strcmp(host, "localhost") == 0) {
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_INVALID;
        }
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(fd, 16) != 0) {
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_IO;
        }
        socklen_t alen = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &alen) != 0) {
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_IO;
        }

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = true;
        slot->fd = fd;
        slot->port = static_cast<int32_t>(ntohs(addr.sin_port));
        slot->ctx = ctx;

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.tls_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

int32_t salus_rt_tls_listener_port(int32_t listener_handle) {
    auto slot = lookup_tls(listener_handle);
    if (!slot || !slot->is_listener) return SALUS_NET_ERR_NOT_FOUND;
    return slot->port;
}

int32_t salus_rt_tls_accept(int32_t listener_handle, int32_t timeout_ms) {
    if (timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return SALUS_NET_ERR_INVALID;
    auto listener = lookup_tls(listener_handle);
    if (!listener || !listener->is_listener) return SALUS_NET_ERR_NOT_FOUND;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        const int prc = wait_fd(listener->fd, POLLIN, timeout_ms);
        if (prc == 0) return SALUS_NET_ERR_TIMEOUT;
        if (prc < 0) return SALUS_NET_ERR_IO;

        int cfd = ::accept(listener->fd, nullptr, nullptr);
        if (cfd < 0) return SALUS_NET_ERR_IO;

        SSL* ssl = SSL_new(listener->ctx);
        if (!ssl) {
            ::close(cfd);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
        SSL_set_fd(ssl, cfd);
        const int32_t hs_rc = drive_ssl_handshake_deadline(ssl, cfd, true, deadline);
        if (hs_rc != SALUS_NET_OK) {
            SSL_free(ssl);
            ::close(cfd);
            return hs_rc;
        }
        (void)set_fd_timeout(cfd, timeout_ms);

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = false;
        slot->fd = cfd;
        slot->ssl = ssl;
        const char* ver = SSL_get_version(ssl);
        slot->version_buf = ver ? ver : "";

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.tls_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

int32_t salus_rt_tls_connect(
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms) {
    if (!host || !*host || !ca_pem || !*ca_pem || port <= 0 || port > 65535 ||
        timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        (void)make_security(host, ca_pem, client_cert_pem, client_key_pem, tls_profile);

        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
        if (apply_min_tls_version(ctx, tls_profile) != SALUS_NET_OK) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
        if (ca_pem && *ca_pem) {
            if (SSL_CTX_load_verify_locations(ctx, ca_pem, nullptr) != 1) {
                SSL_CTX_free(ctx);
                return SALUS_NET_ERR_TLS_VERIFY;
            }
        } else {
            (void)SSL_CTX_set_default_verify_paths(ctx);
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        if (client_cert_pem && *client_cert_pem && client_key_pem && *client_key_pem) {
            if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
                SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
                SSL_CTX_check_private_key(ctx) != 1) {
                SSL_CTX_free(ctx);
                return SALUS_NET_ERR_TLS_HANDSHAKE;
            }
        }

        struct addrinfo hints;
        std::memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = nullptr;
        char port_str[16];
        std::snprintf(port_str, sizeof(port_str), "%d", port);
        if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_CONNECT;
        }

        int fd = -1;
        bool timed_out = false;
        for (struct addrinfo* p = res; p; p = p->ai_next) {
            const int32_t rem = remaining_ms(deadline);
            if (rem <= 0) {
                timed_out = true;
                break;
            }
            fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (fd < 0) continue;
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            int crc = ::connect(fd, p->ai_addr, p->ai_addrlen);
            if (crc < 0 && errno == EINPROGRESS) {
                const int wrc = wait_fd(fd, POLLOUT, rem);
                if (wrc == 0) {
                    ::close(fd);
                    fd = -1;
                    timed_out = true;
                    break;
                }
                if (wrc > 0) {
                    int so_err = 0;
                    socklen_t slen = sizeof(so_err);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                        crc = 0;
                    }
                }
            }
            if (crc == 0) {
                if (flags >= 0) (void)::fcntl(fd, F_SETFL, flags);
                (void)set_fd_timeout(fd, timeout_ms);
                break;
            }
            ::close(fd);
            fd = -1;
        }
        freeaddrinfo(res);
        if (fd < 0) {
            SSL_CTX_free(ctx);
            return timed_out ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_CONNECT;
        }

        SSL* ssl = SSL_new(ctx);
        if (!ssl) {
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
        (void)SSL_set_tlsext_host_name(ssl, host);
        X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
        struct in_addr ip4;
        struct in6_addr ip6;
        if (inet_pton(AF_INET, host, &ip4) == 1 || inet_pton(AF_INET6, host, &ip6) == 1) {
            (void)X509_VERIFY_PARAM_set1_ip_asc(param, host);
        } else {
            (void)X509_VERIFY_PARAM_set1_host(param, host, 0);
        }
        SSL_set_fd(ssl, fd);
        const int32_t hs_rc = drive_ssl_handshake_deadline(ssl, fd, false, deadline);
        if (hs_rc != SALUS_NET_OK) {
            SSL_free(ssl);
            ::close(fd);
            SSL_CTX_free(ctx);
            return hs_rc;
        }
        if (SSL_get_verify_result(ssl) != X509_V_OK) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = false;
        slot->fd = fd;
        slot->ctx = ctx;
        slot->ssl = ssl;
        const char* ver = SSL_get_version(ssl);
        slot->version_buf = ver ? ver : "";

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.tls_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
    } catch (...) {
        return SALUS_NET_ERR_CONNECT;
    }
}

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms) {
    if (!data || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return SALUS_NET_ERR_INVALID;
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        const std::size_t total = std::strlen(data);
        std::size_t sent = 0;
        while (sent < total) {
            int32_t rem = remaining_ms(deadline);
            if (rem <= 0) return SALUS_NET_ERR_TIMEOUT;
            const int wrc = wait_fd(slot->fd, POLLOUT, rem);
            if (wrc == 0) return SALUS_NET_ERR_TIMEOUT;
            if (wrc < 0) return SALUS_NET_ERR_IO;
            rem = remaining_ms(deadline);
            if (rem <= 0) return SALUS_NET_ERR_TIMEOUT;
            (void)set_fd_timeout(slot->fd, rem);
            ERR_clear_error();
            errno = 0;
            const std::size_t rem_bytes = total - sent;
            const int chunk = static_cast<int>(rem_bytes > 65536u ? 65536u : rem_bytes);
            const int n = SSL_write(slot->ssl, data + sent, chunk);
            if (n <= 0) {
                const int ssl_err = SSL_get_error(slot->ssl, n);
                if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ ||
                    (ssl_err == SSL_ERROR_SYSCALL &&
                     (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT || errno == EINTR))) {
                    if (remaining_ms(deadline) <= 0) return SALUS_NET_ERR_TIMEOUT;
                    continue;
                }
                return SALUS_NET_ERR_IO;
            }
            sent += static_cast<std::size_t>(n);
        }
        return static_cast<int32_t>(sent);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    if (max_bytes <= 0 || max_bytes > kMaxIoBytes || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return "";
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const std::size_t cap = static_cast<std::size_t>(max_bytes);
        if (slot->utf8_carry.size() >= cap) {
            /* Preserve buffered UTF-8 prefix for a subsequent call with max_bytes >= 4. */
            return "";
        }
        std::string buf(cap, '\0');
        std::size_t total = slot->utf8_carry.size();
        if (total > 0) {
            std::memcpy(buf.data(), slot->utf8_carry.data(), total);
        }
        std::size_t valid_len = 0;
        std::size_t pending_len = 0;
        bool invalid_utf8 = false;
        bool preserve_pending_on_empty = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

        while (total < cap) {
            const int32_t step_ms = remaining_ms(deadline);
            if (step_ms <= 0) {
                preserve_pending_on_empty = true;
                break;
            }
            (void)set_fd_timeout(slot->fd, step_ms);
            ERR_clear_error();
            errno = 0;
            const int n = SSL_read(slot->ssl, buf.data() + total, static_cast<int>(cap - total));
            if (n <= 0) {
                const int ssl_err = SSL_get_error(slot->ssl, n);
                if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE ||
                    (ssl_err == SSL_ERROR_SYSCALL &&
                     (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT || errno == EINTR))) {
                    preserve_pending_on_empty = true;
                }
                break;
            }
            total += static_cast<std::size_t>(n);
            if (!validate_utf8_stream_prefix(
                    reinterpret_cast<const unsigned char*>(buf.data()), total, valid_len, pending_len)) {
                invalid_utf8 = true;
                valid_len = 0;
                pending_len = 0;
                preserve_pending_on_empty = false;
                break;
            }
            if (valid_len > 0) break;
            if (total >= cap && pending_len > 0) {
                preserve_pending_on_empty = true;
                break;
            }
        }

        if (invalid_utf8 || valid_len == 0) {
            if (!invalid_utf8 && preserve_pending_on_empty && total > 0 && total <= 3u) {
                slot->utf8_carry.assign(buf.data(), total);
            } else {
                slot->utf8_carry.clear();
            }
            return "";
        }
        if (pending_len > 0 && pending_len <= 3u) {
            slot->utf8_carry.assign(buf.data() + valid_len, pending_len);
        } else {
            slot->utf8_carry.clear();
        }
        buf.resize(valid_len);
        static thread_local std::string tls_read_buf;
        tls_read_buf = std::move(buf);
        return tls_read_buf.c_str();
    } catch (...) {
        return "";
    }
}

const char* salus_rt_tls_protocol_version(int32_t stream_handle) {
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener) return "";
    std::lock_guard<std::mutex> lock(slot->mu);
    static thread_local std::string tls_ver_buf;
    tls_ver_buf = slot->version_buf;
    return tls_ver_buf.c_str();
}

int32_t salus_rt_tls_close(int32_t handle) {
    std::shared_ptr<TlsSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.tls_slots.take_locked(handle, removed)) return SALUS_NET_ERR_NOT_FOUND;
    }
    return SALUS_NET_OK;
}

int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (!method || !*method || !host || !*host || port <= 0 || port > 65535 ||
        !path || !*path || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(method, true) || has_crlf_or_ctl(host, true) ||
        has_crlf_or_ctl(path, true) || has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        kcenon::network::facade::http_facade::client_config cfg{};
        cfg.host = host;
        cfg.port = static_cast<std::uint16_t>(port);
        cfg.use_tls = false;
        cfg.use_ssl = false;
        cfg.path = path;
        cfg.timeout = std::chrono::milliseconds(timeout_ms);
        cfg.max_body_bytes = static_cast<std::size_t>(kMaxIoBytes);
        cfg.transport_sec = kcenon::network::transport_security::plaintext();
        cfg.explicit_security = true;

        kcenon::network::http::http_request req{};
        req.method = method;
        req.target = path;
        req.set_header("Host", std::string(host) + ":" + std::to_string(port));
        req.set_header("Content-Type", ct);
        req.set_header("Connection", "close");
        if (body && *body) {
            req.set_body(body);
            req.set_header("Content-Length", std::to_string(req.body.size()));
        } else {
            req.set_header("Content-Length", "0");
        }

        auto res = kcenon::network::facade::http_facade::send_request(cfg, req);
        if (res.is_err()) {
            return map_http_facade_error(res.error().code, false);
        }
        if (res.value().body.size() >= static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        std::string resp_body(res.value().body.begin(), res.value().body.end());
        if (!is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(resp_body.data()), resp_body.size())) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        return alloc_resp(static_cast<int32_t>(res.value().status_code), std::move(resp_body));
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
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
    if (!method || !*method || !host || !*host || port <= 0 || port > 65535 ||
        !path || !*path || !ca_pem || !*ca_pem || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(method, true) || has_crlf_or_ctl(host, true) ||
        has_crlf_or_ctl(path, true) || has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        kcenon::network::facade::http_facade::client_config cfg{};
        cfg.host = host;
        cfg.port = static_cast<std::uint16_t>(port);
        cfg.use_tls = true;
        cfg.use_ssl = true;
        cfg.path = path;
        cfg.timeout = std::chrono::milliseconds(timeout_ms);
        cfg.max_body_bytes = static_cast<std::size_t>(kMaxIoBytes);
        cfg.security = kcenon::network::tls_profile::messaging_tls13;
        cfg.transport_sec = make_security(host, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13);
        cfg.explicit_security = true;

        kcenon::network::http::http_request req{};
        req.method = method;
        req.target = path;
        req.set_header("Host", std::string(host) + ":" + std::to_string(port));
        req.set_header("Content-Type", ct);
        req.set_header("Connection", "close");
        if (body && *body) {
            req.set_body(body);
            req.set_header("Content-Length", std::to_string(req.body.size()));
        } else {
            req.set_header("Content-Length", "0");
        }

        auto res = kcenon::network::facade::http_facade::send_request(cfg, req);
        if (res.is_err()) {
            return map_http_facade_error(res.error().code, true);
        }
        if (res.value().body.size() >= static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        std::string resp_body(res.value().body.begin(), res.value().body.end());
        if (!is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(resp_body.data()), resp_body.size())) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        return alloc_resp(static_cast<int32_t>(res.value().status_code), std::move(resp_body));
    } catch (...) {
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
}

int32_t salus_rt_http_response_status(int32_t resp_handle) {
    auto slot = lookup_resp(resp_handle);
    if (!slot) return SALUS_NET_ERR_NOT_FOUND;
    return slot->status;
}

const char* salus_rt_http_response_body(int32_t resp_handle) {
    auto slot = lookup_resp(resp_handle);
    if (!slot) return "";
    static thread_local std::string tls_body_buf;
    tls_body_buf = slot->body;
    return tls_body_buf.c_str();
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    std::shared_ptr<HttpRespSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.resp_slots.take_locked(resp_handle, removed)) return SALUS_NET_ERR_NOT_FOUND;
    }
    return SALUS_NET_OK;
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* b = body ? body : "";
    const std::size_t blen = std::strlen(b);
    const bool bodyless = (status_code >= 100 && status_code <= 199) || status_code == 204 || status_code == 304;
    if (bodyless && blen > 0) {
        return SALUS_NET_ERR_INVALID;
    }
    ensure_sigpipe_ignored();
    try {
        const char* reason = http_reason_phrase(status_code);
        std::string resp = bodyless
            ? ("HTTP/1.1 " + std::to_string(status_code) + " " + reason + "\r\n"
               "Connection: close\r\n\r\n")
            : ("HTTP/1.1 " + std::to_string(status_code) + " " + reason + "\r\n"
               "Content-Type: " + std::string(ct) + "\r\n"
               "Content-Length: " + std::to_string(blen) + "\r\n"
               "Connection: close\r\n\r\n" + std::string(b));
        return salus_rt_tls_write_str(tls_stream_handle, resp.c_str(), timeout_ms);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_NETWORK */
