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

#if defined(SALUS_USE_KCENON_NETWORK) && SALUS_USE_KCENON_NETWORK

#include <kcenon/network/facade/http_facade.h>
#include <kcenon/network/http/http_types.h>
#include <kcenon/network/transport_security.h>

#include <arpa/inet.h>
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
constexpr int32_t kMaxTimeoutMs = 300000;

void ensure_sigpipe_ignored() noexcept {
#if defined(SIGPIPE)
    static const bool ignored = []() noexcept {
        std::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)ignored;
#endif
}

bool has_crlf(const char* s) noexcept {
    if (!s) return false;
    for (; *s; ++s) {
        if (*s == '\r' || *s == '\n') return true;
    }
    return false;
}

struct TlsSlot {
    std::mutex mu;
    bool is_listener = false;
    int fd = -1;
    int32_t port = 0;
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    std::string read_buf;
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
    std::vector<std::shared_ptr<TlsSlot>> tls_slots{kMaxSlots};
    std::vector<std::shared_ptr<HttpRespSlot>> resp_slots{kMaxSlots};
};

NetRegistry& registry() noexcept {
    static auto* const state = new NetRegistry();
    return *state;
}

std::shared_ptr<TlsSlot> lookup_tls(int32_t handle) noexcept {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSlots) return nullptr;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.tls_slots[static_cast<std::size_t>(handle - 1)];
}

std::shared_ptr<HttpRespSlot> lookup_resp(int32_t handle) noexcept {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSlots) return nullptr;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.resp_slots[static_cast<std::size_t>(handle - 1)];
}

int32_t alloc_resp(int32_t status, std::string body) {
    auto slot = std::make_shared<HttpRespSlot>();
    slot->status = status;
    slot->body = std::move(body);
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    for (std::size_t i = 0; i < reg.resp_slots.size(); ++i) {
        if (!reg.resp_slots[i]) {
            reg.resp_slots[i] = std::move(slot);
            return static_cast<int32_t>(i + 1);
        }
    }
    return SALUS_NET_ERR_FULL;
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
        for (std::size_t i = 0; i < reg.tls_slots.size(); ++i) {
            if (!reg.tls_slots[i]) {
                reg.tls_slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_NET_ERR_FULL;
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
        int prc = wait_fd(listener->fd, POLLIN, timeout_ms);
        if (prc == 0) return SALUS_NET_ERR_TIMEOUT;
        if (prc < 0) return SALUS_NET_ERR_IO;

        int cfd = ::accept(listener->fd, nullptr, nullptr);
        if (cfd < 0) return SALUS_NET_ERR_IO;
        (void)set_fd_timeout(cfd, timeout_ms);

        SSL* ssl = SSL_new(listener->ctx);
        if (!ssl) {
            ::close(cfd);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) != 1) {
            SSL_free(ssl);
            ::close(cfd);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = false;
        slot->fd = cfd;
        slot->ssl = ssl;
        const char* ver = SSL_get_version(ssl);
        slot->version_buf = ver ? ver : "";

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.tls_slots.size(); ++i) {
            if (!reg.tls_slots[i]) {
                reg.tls_slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_NET_ERR_FULL;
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
    if (!host || !*host || port <= 0 || port > 65535 || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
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
        for (struct addrinfo* p = res; p; p = p->ai_next) {
            fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (fd < 0) continue;
            (void)set_fd_timeout(fd, timeout_ms);
            if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
            ::close(fd);
            fd = -1;
        }
        freeaddrinfo(res);
        if (fd < 0) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_CONNECT;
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
        if (SSL_connect(ssl) != 1) {
            const long vr = SSL_get_verify_result(ssl);
            SSL_free(ssl);
            ::close(fd);
            SSL_CTX_free(ctx);
            return (vr != X509_V_OK) ? SALUS_NET_ERR_TLS_VERIFY : SALUS_NET_ERR_TLS_HANDSHAKE;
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
        for (std::size_t i = 0; i < reg.tls_slots.size(); ++i) {
            if (!reg.tls_slots[i]) {
                reg.tls_slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_NET_ERR_FULL;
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
        (void)set_fd_timeout(slot->fd, timeout_ms);
        const std::size_t total = std::strlen(data);
        std::size_t sent = 0;
        while (sent < total) {
            const int n = SSL_write(slot->ssl, data + sent, static_cast<int>(total - sent));
            if (n <= 0) return SALUS_NET_ERR_IO;
            sent += static_cast<std::size_t>(n);
        }
        return static_cast<int32_t>(sent);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    if (max_bytes <= 0 || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return "";
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        (void)set_fd_timeout(slot->fd, timeout_ms);
        std::string buf(static_cast<std::size_t>(max_bytes), '\0');
        const int n = SSL_read(slot->ssl, buf.data(), max_bytes);
        if (n <= 0) {
            slot->read_buf.clear();
            return "";
        }
        buf.resize(static_cast<std::size_t>(n));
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
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSlots) return SALUS_NET_ERR_NOT_FOUND;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    const auto idx = static_cast<std::size_t>(handle - 1);
    if (!reg.tls_slots[idx]) return SALUS_NET_ERR_NOT_FOUND;
    reg.tls_slots[idx].reset();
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
    try {
        kcenon::network::facade::http_facade::client_config cfg{};
        cfg.host = host;
        cfg.port = static_cast<std::uint16_t>(port);
        cfg.use_tls = false;
        cfg.use_ssl = false;
        cfg.path = path;
        cfg.timeout = std::chrono::milliseconds(timeout_ms);
        cfg.transport_sec = kcenon::network::transport_security::plaintext();
        cfg.explicit_security = true;

        kcenon::network::http::http_request req{};
        req.method = method;
        req.target = path;
        req.set_header("Host", std::string(host) + ":" + std::to_string(port));
        req.set_header("Connection", "close");
        if (content_type && *content_type) {
            req.set_header("Content-Type", content_type);
        }
        if (body && *body) {
            req.set_body(body);
            req.set_header("Content-Length", std::to_string(req.body.size()));
        }

        auto res = kcenon::network::facade::http_facade::send_request(cfg, req);
        if (res.is_err()) {
            return SALUS_NET_ERR_CONNECT;
        }
        return alloc_resp(
            static_cast<int32_t>(res.value().status_code),
            std::string(res.value().body.begin(), res.value().body.end()));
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
        !path || !*path || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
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
        cfg.security = kcenon::network::tls_profile::messaging_tls13;
        cfg.transport_sec = make_security(host, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13);
        cfg.explicit_security = true;

        kcenon::network::http::http_request req{};
        req.method = method;
        req.target = path;
        req.set_header("Host", std::string(host) + ":" + std::to_string(port));
        req.set_header("Connection", "close");
        if (content_type && *content_type) {
            req.set_header("Content-Type", content_type);
        }
        if (body && *body) {
            req.set_body(body);
            req.set_header("Content-Length", std::to_string(req.body.size()));
        }

        auto res = kcenon::network::facade::http_facade::send_request(cfg, req);
        if (res.is_err()) {
            return SALUS_NET_ERR_TLS_VERIFY;
        }
        return alloc_resp(
            static_cast<int32_t>(res.value().status_code),
            std::string(res.value().body.begin(), res.value().body.end()));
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
    if (resp_handle < 1 || static_cast<std::size_t>(resp_handle) > kMaxSlots) {
        return SALUS_NET_ERR_NOT_FOUND;
    }
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    const auto idx = static_cast<std::size_t>(resp_handle - 1);
    if (!reg.resp_slots[idx]) return SALUS_NET_ERR_NOT_FOUND;
    reg.resp_slots[idx].reset();
    return SALUS_NET_OK;
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || !content_type || !body ||
        has_crlf(content_type) ||
        timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    ensure_sigpipe_ignored();
    try {
        const std::size_t blen = std::strlen(body);
        std::string resp = "HTTP/1.1 " + std::to_string(status_code) + " OK\r\n"
                           "Content-Type: " + std::string(content_type) + "\r\n"
                           "Content-Length: " + std::to_string(blen) + "\r\n"
                           "Connection: close\r\n\r\n" + std::string(body);
        const int32_t rc = salus_rt_tls_write_str(tls_stream_handle, resp.c_str(), timeout_ms);
        return (rc >= 0) ? SALUS_NET_OK : rc;
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_NETWORK */
