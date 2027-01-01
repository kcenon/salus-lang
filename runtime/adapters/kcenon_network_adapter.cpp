/* Opt-in kcenon::network backend for runtime/abi/salus_rt_net.h.
 *
 * Tracks kcenon/network_system 'main' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF).
 *
 * Implements HTTP/1.1 & HTTPS/mTLS client requests directly via
 * kcenon::network::facade::http_facade::send_request and TLS 1.3 / mTLS
 * listener/stream primitives governed by kcenon::network::transport_security
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_net.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_NETWORK) && SALUS_USE_KCENON_NETWORK

#include "kcenon_bounded_http.hpp"
#include <kcenon/network/facade/http_facade.h>
#include <kcenon/network/http/http_types.h>
#include <kcenon/network/result.h>
#include <kcenon/network/transport_security.h>
#if defined(SALUS_ENABLE_NET_FUZZ_HOOKS)
#include "http/http1_parser.h"
#include <span>
#endif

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

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef SALUS_RESOLVE_GETADDRINFO
#define SALUS_RESOLVE_GETADDRINFO ::getaddrinfo
#endif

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
    int32_t idle_timeout_ms = 0;
    std::chrono::steady_clock::time_point last_activity = std::chrono::steady_clock::now();
    bool idle_expired = false;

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
    std::vector<uint8_t> body_bytes;
    std::string body_text;
    bool body_is_utf8 = false;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string headers_crlf;

    ~HttpRespSlot() {
        if (!body_bytes.empty()) {
            OPENSSL_cleanse(body_bytes.data(), body_bytes.size());
        }
        if (!body_text.empty()) {
            OPENSSL_cleanse(body_text.data(), body_text.size());
        }
        if (!headers_crlf.empty()) {
            OPENSSL_cleanse(headers_crlf.data(), headers_crlf.size());
        }
        for (auto& kv : headers) {
            salus::kcenon_net_http::cleanse_string(kv.first);
            salus::kcenon_net_http::cleanse_string(kv.second);
        }
    }
};

struct NetTlsState {
    int32_t read_bytes_handle = 0;
    std::string read_bytes_hex;
    int32_t read_str_handle = 0;
    std::string read_str_buf;
    std::string resp_body_buf;
    std::string resp_hdr_val_buf;
    std::string resp_hdrs_buf;
    std::string resp_hex_buf;

    ~NetTlsState() {
        clear_resp_buffers();
    }

    void clear_bytes() noexcept {
        read_bytes_handle = 0;
        read_bytes_hex.clear();
    }

    void clear_str() noexcept {
        read_str_handle = 0;
        read_str_buf.clear();
    }

    void clear_resp_buffers() noexcept {
        salus::kcenon_net_http::cleanse_string(resp_body_buf);
        salus::kcenon_net_http::cleanse_string(resp_hdr_val_buf);
        salus::kcenon_net_http::cleanse_string(resp_hdrs_buf);
        salus::kcenon_net_http::cleanse_string(resp_hex_buf);
    }
};

NetTlsState& net_tls_state() noexcept {
    static thread_local NetTlsState st;
    return st;
}

std::string encode_hex_str(const uint8_t* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2u, '\0');
    for (std::size_t i = 0u; i < len; ++i) {
        out[i * 2u] = kHex[(data[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

struct NetRegistry {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<TlsSlot>, kMaxSlots> tls_slots;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<HttpRespSlot>, kMaxSlots> resp_slots;

        ~Inner() {
            std::array<std::shared_ptr<TlsSlot>, kMaxSlots> rem_tls{};
            std::array<std::shared_ptr<HttpRespSlot>, kMaxSlots> rem_resp{};
            {
                std::lock_guard<std::mutex> lock(mu);
                rem_tls = tls_slots.drain_locked();
                rem_resp = resp_slots.drain_locked();
            }
            rem_tls.fill({});
            rem_resp.fill({});
        }
    };
    union Storage {
        Inner inner;
        Storage() : inner() {}
        ~Storage() {}
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
    } storage;

    std::mutex& mu = storage.inner.mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<TlsSlot>, kMaxSlots>& tls_slots =
        storage.inner.tls_slots;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<HttpRespSlot>, kMaxSlots>& resp_slots =
        storage.inner.resp_slots;

    ~NetRegistry();
};

std::atomic<bool> g_net_registry_destroyed{false};

NetRegistry::~NetRegistry() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_net_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

NetRegistry& registry() noexcept {
    static NetRegistry state;
    return state;
}

void close_all_tls_atexit() noexcept {
    if (!salus::rt::exit_quiesce_registry().quiesce_all_pools()) return;
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return;
    std::array<std::shared_ptr<TlsSlot>, kMaxSlots> rem_tls{};
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        rem_tls = reg.tls_slots.drain_locked();
    }
    rem_tls.fill({});
}

void ensure_tls_atexit_registered() noexcept {
    static std::once_flag s_tls_atexit_once;
    std::call_once(s_tls_atexit_once, []() noexcept {
        (void)std::atexit(close_all_tls_atexit);
    });
}

std::shared_ptr<TlsSlot> lookup_tls(int32_t handle) noexcept {
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.tls_slots.get_locked(handle);
}

std::shared_ptr<HttpRespSlot> lookup_resp(int32_t handle) noexcept {
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.resp_slots.get_locked(handle);
}

int32_t alloc_resp_ex(
    int32_t status,
    std::vector<uint8_t> body_bytes,
    bool body_is_utf8,
    std::vector<std::pair<std::string, std::string>> headers) {
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_IO;
    auto slot = std::make_shared<HttpRespSlot>();
    slot->status = status;
    slot->body_is_utf8 = body_is_utf8;
    if (body_is_utf8) {
        slot->body_text.assign(reinterpret_cast<const char*>(body_bytes.data()), body_bytes.size());
    }
    slot->body_bytes = std::move(body_bytes);
    for (const auto& kv : headers) {
        slot->headers_crlf += kv.first;
        slot->headers_crlf += ": ";
        slot->headers_crlf += kv.second;
        slot->headers_crlf += "\r\n";
    }
    slot->headers = std::move(headers);
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.resp_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
}

bool is_tchar_byte(unsigned char c) noexcept {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool iequals_ascii_sv(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool is_forbidden_override_header(std::string_view name, bool forbid_ct, bool forbid_auth = false) noexcept {
    return iequals_ascii_sv(name, "host") ||
           iequals_ascii_sv(name, "content-length") ||
           iequals_ascii_sv(name, "transfer-encoding") ||
           iequals_ascii_sv(name, "connection") ||
           (forbid_ct && iequals_ascii_sv(name, "content-type")) ||
           (forbid_auth && iequals_ascii_sv(name, "authorization"));
}

bool parse_extra_headers(
    const char* extra_headers_crlf,
    bool forbid_ct,
    std::vector<std::pair<std::string, std::string>>& out_headers,
    bool forbid_auth = false) {
    out_headers.clear();
    if (!extra_headers_crlf || *extra_headers_crlf == '\0') return true;
    const std::size_t len = std::strlen(extra_headers_crlf);
    if (len > static_cast<std::size_t>(SALUS_NET_MAX_EXTRA_HEADER_BYTES)) return false;
    std::size_t pos = 0;
    while (pos < len) {
        std::size_t line_end = pos;
        bool saw_crlf = false;
        while (line_end < len) {
            const char c = extra_headers_crlf[line_end];
            if (c == '\r') {
                if (line_end + 1 < len && extra_headers_crlf[line_end + 1] == '\n') {
                    saw_crlf = true;
                    break;
                }
                return false;
            }
            if (c == '\n') return false;
            ++line_end;
        }
        const std::string_view line(extra_headers_crlf + pos, line_end - pos);
        if (line.empty()) return false;
        if (line.front() == ' ' || line.front() == '\t') return false;
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) return false;
        const std::string_view name = line.substr(0, colon);
        for (unsigned char c : name) {
            if (!is_tchar_byte(c)) return false;
        }
        if (is_forbidden_override_header(name, forbid_ct, forbid_auth)) return false;
        std::string_view val = line.substr(colon + 1);
        for (unsigned char c : val) {
            if (c != '\t' && (c < 0x20u || c == 0x7Fu)) return false;
        }
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
        while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.remove_suffix(1);
        if (out_headers.size() >= static_cast<std::size_t>(SALUS_NET_MAX_EXTRA_HEADERS)) return false;
        out_headers.emplace_back(std::string(name), std::string(val));
        pos = saw_crlf ? (line_end + 2) : len;
    }
    return true;
}

int hex_nibble_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool decode_hex_bytes(const char* hex, std::vector<uint8_t>& out_bytes) {
    out_bytes.clear();
    if (!hex || *hex == '\0') return true;
    const std::size_t hlen = std::strlen(hex);
    if ((hlen % 2u) != 0u || (hlen / 2u) > static_cast<std::size_t>(kMaxIoBytes)) return false;
    out_bytes.reserve(hlen / 2u);
    for (std::size_t i = 0; i < hlen; i += 2u) {
        const int hi = hex_nibble_val(hex[i]);
        const int lo = hex_nibble_val(hex[i + 1u]);
        if (hi < 0 || lo < 0) {
            out_bytes.clear();
            return false;
        }
        out_bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string encode_hex_bytes(const std::vector<uint8_t>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(bytes.size() * 2u, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[i * 2u] = kHex[(bytes[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = kHex[bytes[i] & 0x0Fu];
    }
    return out;
}

struct ParsedHost {
    std::string bare_host;
    std::string ip_only;
    bool is_ip = false;
    bool is_ipv6 = false;
};

std::optional<ParsedHost> parse_host_target(const char* raw_host) {
    if (!raw_host || *raw_host == '\0') return std::nullopt;
    std::string_view sv(raw_host);
    bool bracketed = false;
    if (sv.front() == '[') {
        if (sv.size() <= 2 || sv.back() != ']') return std::nullopt;
        sv.remove_prefix(1);
        sv.remove_suffix(1);
        bracketed = true;
    } else if (sv.find('[') != std::string_view::npos || sv.find(']') != std::string_view::npos) {
        return std::nullopt;
    }
    if (sv.empty() || sv.size() >= 512 ||
        sv.find('[') != std::string_view::npos || sv.find(']') != std::string_view::npos) {
        return std::nullopt;
    }

    ParsedHost out{};
    out.bare_host.assign(sv.data(), sv.size());
    const auto pct = sv.find('%');
    if (pct != std::string_view::npos) {
        if (pct == 0 || pct + 1 == sv.size()) return std::nullopt;
        out.ip_only.assign(sv.data(), pct);
    } else {
        out.ip_only = out.bare_host;
    }

    struct in_addr ip4{};
    struct in6_addr ip6{};
    if (!bracketed && pct == std::string_view::npos && ::inet_pton(AF_INET, out.ip_only.c_str(), &ip4) == 1) {
        out.is_ip = true;
        out.is_ipv6 = false;
        return out;
    }
    if (::inet_pton(AF_INET6, out.ip_only.c_str(), &ip6) == 1) {
        out.is_ip = true;
        out.is_ipv6 = true;
        return out;
    }
    if (bracketed || pct != std::string_view::npos || sv.find(':') != std::string_view::npos) {
        return std::nullopt;
    }
    return out;
}

std::string format_http_host_header(const ParsedHost& parsed, int32_t port) {
    if (parsed.is_ipv6) {
        return "[" + parsed.ip_only + "]:" + std::to_string(port);
    }
    return parsed.bare_host + ":" + std::to_string(port);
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
    if (const auto parsed = parse_host_target(host); parsed && !parsed->is_ip) {
        cfg.server_name = parsed->bare_host;
    }
    if (ca_pem && *ca_pem && std::strcmp(ca_pem, SALUS_TLS_SYSTEM_CA_SENTINEL) != 0) {
        cfg.ca_bundle_path = ca_pem;
    }
    if (client_cert_pem && *client_cert_pem) cfg.cert_chain_path = client_cert_pem;
    if (client_key_pem && *client_key_pem) cfg.private_key_path = client_key_pem;
    return kcenon::network::transport_security::tls_strict(std::move(cfg));
}

void configure_nonblocking_socket(int fd) noexcept {
    ensure_sigpipe_ignored();
#if defined(SO_NOSIGPIPE)
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

int32_t apply_min_tls_version(SSL_CTX* ctx, int32_t tls_profile) noexcept {
    if (const char* keylog = std::getenv("SSLKEYLOGFILE"); keylog && *keylog) {
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    const long min_ver = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN)
        ? TLS1_2_VERSION
        : TLS1_3_VERSION;
    if (SSL_CTX_set_min_proto_version(ctx, min_ver) != 1) {
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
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

int32_t remaining_ms(std::chrono::steady_clock::time_point deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return 0;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return (ms < 1) ? 1 : ((ms > kMaxTimeoutMs) ? kMaxTimeoutMs : static_cast<int32_t>(ms));
}

int32_t poll_fd_deadline(int fd, short events, std::chrono::steady_clock::time_point deadline) noexcept {
    for (;;) {
        const int32_t rem = remaining_ms(deadline);
        if (rem <= 0) return SALUS_NET_ERR_TIMEOUT;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        const int pr = ::poll(&pfd, 1, rem);
        if (pr == 0) return SALUS_NET_ERR_TIMEOUT;
        if (pr < 0) {
            if (errno == EINTR) continue;
            return SALUS_NET_ERR_IO;
        }
        return SALUS_NET_OK;
    }
}

int32_t drive_ssl_handshake_deadline(
    SSL* ssl,
    int fd,
    bool is_accept,
    std::chrono::steady_clock::time_point deadline) noexcept {
    configure_nonblocking_socket(fd);
    for (;;) {
        if (remaining_ms(deadline) <= 0) return SALUS_NET_ERR_TIMEOUT;
        ERR_clear_error();
        errno = 0;
        const int r = is_accept ? SSL_accept(ssl) : SSL_connect(ssl);
        if (r == 1) return SALUS_NET_OK;
        const int err = SSL_get_error(ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            const short ev = (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
            const int32_t prc = poll_fd_deadline(fd, ev, deadline);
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

int32_t drive_ssl_write_all_deadline(
    SSL* ssl,
    int fd,
    const char* data,
    std::size_t total,
    std::chrono::steady_clock::time_point deadline) noexcept {
    if (total > static_cast<std::size_t>(kMaxIoBytes)) return SALUS_NET_ERR_INVALID;
    std::size_t sent = 0;
    while (sent < total) {
        const std::size_t rem_bytes = total - sent;
        const int chunk = static_cast<int>(rem_bytes > 65536u ? 65536u : rem_bytes);
        for (;;) {
            if (remaining_ms(deadline) <= 0) return SALUS_NET_ERR_TIMEOUT;
            ERR_clear_error();
            errno = 0;
            const int n = SSL_write(ssl, data + sent, chunk);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                break;
            }
            const int ssl_err = SSL_get_error(ssl, n);
            if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ) {
                const short ev = (ssl_err == SSL_ERROR_WANT_WRITE) ? POLLOUT : POLLIN;
                const int32_t prc = poll_fd_deadline(fd, ev, deadline);
                if (prc != SALUS_NET_OK) return prc;
                continue;
            }
            if (ssl_err == SSL_ERROR_SYSCALL && n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
                    const int32_t prc = poll_fd_deadline(fd, POLLOUT, deadline);
                    if (prc != SALUS_NET_OK) return prc;
                    continue;
                }
            }
            return SALUS_NET_ERR_IO;
        }
    }
    return static_cast<int32_t>(sent);
}

int drive_ssl_read_once_deadline(
    SSL* ssl,
    int fd,
    char* buf,
    int max_len,
    std::chrono::steady_clock::time_point deadline,
    bool& out_timed_out,
    bool& out_clean_eof) noexcept {
    out_timed_out = false;
    out_clean_eof = false;
    for (;;) {
        if (remaining_ms(deadline) <= 0) {
            out_timed_out = true;
            return -1;
        }
        ERR_clear_error();
        errno = 0;
        const int n = SSL_read(ssl, buf, max_len);
        if (n > 0) return n;
        const int ssl_err = SSL_get_error(ssl, n);
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            out_clean_eof = true;
            return 0;
        }
        if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
            const short ev = (ssl_err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT;
            const int32_t prc = poll_fd_deadline(fd, ev, deadline);
            if (prc == SALUS_NET_ERR_TIMEOUT) {
                out_timed_out = true;
                return -1;
            }
            if (prc != SALUS_NET_OK) return -1;
            continue;
        }
        if (ssl_err == SSL_ERROR_SYSCALL) {
            if (n == 0 && errno == 0) return 0;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)) {
                const int32_t prc = poll_fd_deadline(fd, POLLIN, deadline);
                if (prc == SALUS_NET_ERR_TIMEOUT) {
                    out_timed_out = true;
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

struct DnsResolveJob {
    std::mutex mu;
    std::condition_variable cv;
    struct addrinfo* res = nullptr;
    int gai_rc = 0;
    bool done = false;

    ~DnsResolveJob() {
        if (res) {
            ::freeaddrinfo(res);
            res = nullptr;
        }
    }
};

int32_t resolve_addrinfo_deadline(
    const std::string& bare_host,
    const char* port_str,
    std::chrono::steady_clock::time_point deadline,
    struct addrinfo** out_res) noexcept {
    *out_res = nullptr;
    if (remaining_ms(deadline) <= 0) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    struct addrinfo numeric_hints{};
    numeric_hints.ai_family = AF_UNSPEC;
    numeric_hints.ai_socktype = SOCK_STREAM;
    numeric_hints.ai_flags = AI_NUMERICHOST;
    struct addrinfo* num_res = nullptr;
    if (::getaddrinfo(bare_host.c_str(), port_str, &numeric_hints, &num_res) == 0 && num_res) {
        *out_res = num_res;
        return SALUS_NET_OK;
    }
    if (num_res) ::freeaddrinfo(num_res);

    try {
        auto job = std::make_shared<DnsResolveJob>();
        std::string host_copy = bare_host;
        std::string port_copy = port_str;
        std::thread([job, host = std::move(host_copy), port = std::move(port_copy)]() noexcept {
            struct addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* res = nullptr;
            const int rc = SALUS_RESOLVE_GETADDRINFO(host.c_str(), port.c_str(), &hints, &res);
            std::lock_guard<std::mutex> lk(job->mu);
            job->gai_rc = rc;
            job->res = (rc == 0) ? res : nullptr;
            if (rc != 0 && res) ::freeaddrinfo(res);
            job->done = true;
            job->cv.notify_one();
        }).detach();

        std::unique_lock<std::mutex> lk(job->mu);
        if (!job->cv.wait_until(lk, deadline, [&]() { return job->done; })) {
            return SALUS_NET_ERR_TIMEOUT;
        }
        if (job->gai_rc != 0 || !job->res) {
            return SALUS_NET_ERR_CONNECT;
        }
        *out_res = job->res;
        job->res = nullptr;
        return SALUS_NET_OK;
    } catch (...) {
        return SALUS_NET_ERR_CONNECT;
    }
}

int32_t effective_stream_deadline_locked(
    TlsSlot& slot,
    int32_t timeout_ms,
    std::chrono::steady_clock::time_point& out_deadline,
    std::optional<std::chrono::steady_clock::time_point>& out_idle_deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    out_deadline = now + std::chrono::milliseconds(timeout_ms);
    out_idle_deadline.reset();
    if (slot.idle_expired) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    if (slot.idle_timeout_ms > 0) {
        const auto idle_dl = slot.last_activity + std::chrono::milliseconds(slot.idle_timeout_ms);
        if (now >= idle_dl) {
            slot.idle_expired = true;
            return SALUS_NET_ERR_TIMEOUT;
        }
        out_idle_deadline = idle_dl;
        if (idle_dl < out_deadline) {
            out_deadline = idle_dl;
        }
    }
    return SALUS_NET_OK;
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
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_IO;
    try {
        const auto parsed = parse_host_target(host);
        if (!parsed) return SALUS_NET_ERR_INVALID;
        (void)make_security(parsed->bare_host.c_str(), client_ca_pem, cert_pem, key_pem, tls_profile);

        SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
        if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
        const int32_t prof_rc = apply_min_tls_version(ctx, tls_profile);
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
        if (client_ca_pem && *client_ca_pem) {
            if (SSL_CTX_load_verify_locations(ctx, client_ca_pem, nullptr) != 1) {
                SSL_CTX_free(ctx);
                return SALUS_NET_ERR_TLS_VERIFY;
            }
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
        }

        ensure_sigpipe_ignored();
        char port_str[16];
        std::snprintf(port_str, sizeof(port_str), "%d", port);
        struct addrinfo hints;
        std::memset(&hints, 0, sizeof(hints));
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_family = AF_UNSPEC;
        hints.ai_flags = AI_PASSIVE;
        struct addrinfo* res = nullptr;
        if (::getaddrinfo(parsed->bare_host.c_str(), port_str, &hints, &res) != 0 || !res) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_CONNECT;
        }

        int fd = -1;
        for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
            fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (fd < 0) continue;
            int opt = 1;
            (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
            if (::bind(fd, p->ai_addr, p->ai_addrlen) == 0 && ::listen(fd, 16) == 0) {
                break;
            }
            ::close(fd);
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
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&bound), &bound_len) != 0) {
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_CONNECT;
        }
        int32_t actual_port = port;
        if (bound.ss_family == AF_INET) {
            actual_port = static_cast<int32_t>(
                ntohs(reinterpret_cast<const struct sockaddr_in*>(&bound)->sin_port));
        } else if (bound.ss_family == AF_INET6) {
            actual_port = static_cast<int32_t>(
                ntohs(reinterpret_cast<const struct sockaddr_in6*>(&bound)->sin6_port));
        }

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = true;
        slot->fd = fd;
        slot->port = actual_port;
        slot->ctx = ctx;

        if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_IO;
        auto& reg = registry();
        ensure_tls_atexit_registered();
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
        int cfd = -1;
        for (;;) {
            const int32_t prc = poll_fd_deadline(listener->fd, POLLIN, deadline);
            if (prc != SALUS_NET_OK) return prc;
            cfd = ::accept(listener->fd, nullptr, nullptr);
            if (cfd >= 0) break;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
                if (remaining_ms(deadline) <= 0) return SALUS_NET_ERR_TIMEOUT;
                continue;
            }
            return SALUS_NET_ERR_IO;
        }
        configure_nonblocking_socket(cfd);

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

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = false;
        slot->fd = cfd;
        slot->ssl = ssl;
        const char* ver = SSL_get_version(ssl);
        slot->version_buf = ver ? ver : "";

        if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_IO;
        auto& reg = registry();
        ensure_tls_atexit_registered();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.tls_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

struct OwnedTlsConn {
    int fd = -1;
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    std::string version_buf;

    void reset() noexcept {
        if (ssl) {
            if (!SSL_in_init(ssl)) {
                SSL_shutdown(ssl);
            }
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
        version_buf.clear();
    }

    ~OwnedTlsConn() {
        reset();
    }
};

int32_t connect_tls_deadline_raw(
    const ParsedHost& parsed,
    const char* host,
    int32_t port,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    std::chrono::steady_clock::time_point deadline,
    OwnedTlsConn& out_conn) {
    out_conn.reset();
    const bool has_cert = (client_cert_pem && *client_cert_pem);
    const bool has_key = (client_key_pem && *client_key_pem);
    if (has_cert != has_key) {
        return SALUS_NET_ERR_INVALID;
    }
    (void)make_security(host, ca_pem, client_cert_pem, client_key_pem, tls_profile);

    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return SALUS_NET_ERR_TLS_HANDSHAKE;
    const int32_t prof_rc = apply_min_tls_version(ctx, tls_profile);
    if (prof_rc != SALUS_NET_OK) {
        SSL_CTX_free(ctx);
        return prof_rc;
    }
    if (ca_pem && *ca_pem && std::strcmp(ca_pem, SALUS_TLS_SYSTEM_CA_SENTINEL) != 0) {
        if (SSL_CTX_load_verify_locations(ctx, ca_pem, nullptr) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
    } else {
        if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    if (has_cert && has_key) {
        if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_HANDSHAKE;
        }
    }

    struct addrinfo* res = nullptr;
    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%d", port);
    const int32_t dns_rc = resolve_addrinfo_deadline(parsed.bare_host, port_str, deadline, &res);
    if (dns_rc != SALUS_NET_OK || !res) {
        SSL_CTX_free(ctx);
        return dns_rc == SALUS_NET_ERR_TIMEOUT ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_CONNECT;
    }

    int fd = -1;
    bool timed_out = false;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        if (remaining_ms(deadline) <= 0) {
            timed_out = true;
            break;
        }
        fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        configure_nonblocking_socket(fd);
        int crc = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (crc < 0 && errno == EINPROGRESS) {
            const int32_t wrc = poll_fd_deadline(fd, POLLOUT, deadline);
            if (wrc == SALUS_NET_ERR_TIMEOUT) {
                ::close(fd);
                fd = -1;
                timed_out = true;
                break;
            }
            if (wrc == SALUS_NET_OK) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                    crc = 0;
                }
            }
        }
        if (crc == 0) break;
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
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    if (!param) {
        SSL_free(ssl);
        ::close(fd);
        SSL_CTX_free(ctx);
        return SALUS_NET_ERR_TLS_VERIFY;
    }
    if (parsed.is_ip) {
        /* RFC 6066 section 3 forbids literal IPv4/IPv6 addresses in TLS SNI HostName. */
        if (X509_VERIFY_PARAM_set1_ip_asc(param, parsed.ip_only.c_str()) != 1) {
            SSL_free(ssl);
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
    } else {
        if (SSL_set_tlsext_host_name(ssl, parsed.bare_host.c_str()) != 1 ||
            X509_VERIFY_PARAM_set1_host(param, parsed.bare_host.c_str(), 0) != 1) {
            SSL_free(ssl);
            ::close(fd);
            SSL_CTX_free(ctx);
            return SALUS_NET_ERR_TLS_VERIFY;
        }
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
    out_conn.fd = fd;
    out_conn.ctx = ctx;
    out_conn.ssl = ssl;
    const char* ver = SSL_get_version(ssl);
    out_conn.version_buf = ver ? ver : "";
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
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_CONNECT;
    if (!host || !*host || !ca_pem || !*ca_pem || port <= 0 || port > 65535 ||
        timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        const auto parsed = parse_host_target(host);
        if (!parsed) return SALUS_NET_ERR_INVALID;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        OwnedTlsConn conn;
        const int32_t rc = connect_tls_deadline_raw(
            *parsed, host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline, conn);
        if (rc != SALUS_NET_OK) return rc;

        auto slot = std::make_shared<TlsSlot>();
        slot->is_listener = false;
        slot->fd = conn.fd;
        slot->ctx = conn.ctx;
        slot->ssl = conn.ssl;
        slot->version_buf = std::move(conn.version_buf);
        conn.fd = -1;
        conn.ctx = nullptr;
        conn.ssl = nullptr;

        if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_CONNECT;
        auto& reg = registry();
        ensure_tls_atexit_registered();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.tls_slots.alloc_locked(std::move(slot), SALUS_NET_ERR_FULL);
    } catch (...) {
        return SALUS_NET_ERR_CONNECT;
    }
}

int32_t tls_write_bytes_deadline(
    int32_t stream_handle,
    const char* data,
    std::size_t total,
    int32_t timeout_ms) {
    if (!data && total > 0) return SALUS_NET_ERR_INVALID;
    if (timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs || total > static_cast<std::size_t>(kMaxIoBytes)) {
        return SALUS_NET_ERR_INVALID;
    }
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::chrono::steady_clock::time_point deadline{};
        std::optional<std::chrono::steady_clock::time_point> idle_dl;
        const int32_t id_rc = effective_stream_deadline_locked(*slot, timeout_ms, deadline, idle_dl);
        if (id_rc != SALUS_NET_OK) return id_rc;
        const int32_t rc = drive_ssl_write_all_deadline(slot->ssl, slot->fd, data ? data : "", total, deadline);
        if (rc > 0 || (rc == 0 && total == 0)) {
            slot->last_activity = std::chrono::steady_clock::now();
        } else if (idle_dl && std::chrono::steady_clock::now() >= *idle_dl) {
            slot->idle_expired = true;
        }
        return rc;
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

int32_t salus_rt_tls_set_idle_timeout(int32_t stream_handle, int32_t idle_timeout_ms) {
    if (idle_timeout_ms <= 0 || idle_timeout_ms > kMaxTimeoutMs) return SALUS_NET_ERR_INVALID;
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;
    std::lock_guard<std::mutex> lock(slot->mu);
    slot->idle_timeout_ms = idle_timeout_ms;
    slot->last_activity = std::chrono::steady_clock::now();
    slot->idle_expired = false;
    return SALUS_NET_OK;
}

int32_t salus_rt_tls_write_str(int32_t stream_handle, const char* data, int32_t timeout_ms) {
    if (!data || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return SALUS_NET_ERR_INVALID;
    return tls_write_bytes_deadline(stream_handle, data, std::strlen(data), timeout_ms);
}

int32_t salus_rt_tls_write_bytes_hex(int32_t stream_handle, const char* hex_bytes, int32_t timeout_ms) {
    if (!hex_bytes || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) return SALUS_NET_ERR_INVALID;
    try {
        std::vector<uint8_t> raw;
        if (!decode_hex_bytes(hex_bytes, raw)) return SALUS_NET_ERR_INVALID;
        return tls_write_bytes_deadline(
            stream_handle, reinterpret_cast<const char*>(raw.data()), raw.size(), timeout_ms);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

int32_t salus_rt_tls_read_bytes_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    auto& st = net_tls_state();
    st.clear_bytes();
    if (max_bytes <= 0 || max_bytes > kMaxIoBytes || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::chrono::steady_clock::time_point deadline{};
        std::optional<std::chrono::steady_clock::time_point> idle_dl;
        const int32_t id_rc = effective_stream_deadline_locked(*slot, timeout_ms, deadline, idle_dl);
        if (id_rc != SALUS_NET_OK) return id_rc;
        const std::size_t cap = static_cast<std::size_t>(max_bytes);
        if (!slot->utf8_carry.empty()) {
            const std::size_t take = std::min(slot->utf8_carry.size(), cap);
            st.read_bytes_hex = encode_hex_str(
                reinterpret_cast<const uint8_t*>(slot->utf8_carry.data()), take);
            slot->utf8_carry.erase(0u, take);
            slot->last_activity = std::chrono::steady_clock::now();
            st.read_bytes_handle = stream_handle;
            return static_cast<int32_t>(take);
        }
        std::vector<uint8_t> buf(cap);
        bool timed_out = false;
        bool clean_eof = false;
        const int n = drive_ssl_read_once_deadline(
            slot->ssl, slot->fd, reinterpret_cast<char*>(buf.data()), max_bytes, deadline, timed_out, clean_eof);
        if (n > 0) {
            slot->last_activity = std::chrono::steady_clock::now();
            st.read_bytes_hex = encode_hex_str(buf.data(), static_cast<std::size_t>(n));
            st.read_bytes_handle = stream_handle;
            return static_cast<int32_t>(n);
        }
        if (idle_dl && std::chrono::steady_clock::now() >= *idle_dl) {
            slot->idle_expired = true;
        }
        if (n == 0) return clean_eof ? 0 : SALUS_NET_ERR_IO;
        return timed_out ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
    } catch (...) {
        st.clear_bytes();
        return SALUS_NET_ERR_IO;
    }
}

const char* salus_rt_tls_last_read_hex(int32_t stream_handle) {
    const auto& st = net_tls_state();
    if (st.read_bytes_handle != stream_handle || st.read_bytes_hex.empty()) return "";
    return st.read_bytes_hex.c_str();
}

int32_t salus_rt_tls_read_str_fetch(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    auto& st = net_tls_state();
    st.clear_str();
    if (max_bytes <= 0 || max_bytes > kMaxIoBytes || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    auto slot = lookup_tls(stream_handle);
    if (!slot || slot->is_listener || !slot->ssl) return SALUS_NET_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::chrono::steady_clock::time_point deadline{};
        std::optional<std::chrono::steady_clock::time_point> idle_dl;
        const int32_t id_rc = effective_stream_deadline_locked(*slot, timeout_ms, deadline, idle_dl);
        if (id_rc != SALUS_NET_OK) return id_rc;
        const std::size_t cap = static_cast<std::size_t>(max_bytes);
        if (slot->utf8_carry.size() >= cap) {
            /* Preserve buffered UTF-8 prefix for a subsequent call with max_bytes >= 4. */
            return SALUS_NET_ERR_INVALID;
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
        bool saw_eof = false;
        bool saw_clean_eof = false;
        bool saw_timeout = false;
        bool saw_io_err = false;

        while (total < cap) {
            bool timed_out = false;
            bool clean_eof = false;
            const int n = drive_ssl_read_once_deadline(
                slot->ssl, slot->fd, buf.data() + total, static_cast<int>(cap - total),
                deadline, timed_out, clean_eof);
            if (n < 0) {
                if (timed_out) {
                    saw_timeout = true;
                    preserve_pending_on_empty = true;
                } else {
                    saw_io_err = true;
                }
                break;
            }
            if (n == 0) {
                saw_eof = true;
                saw_clean_eof = clean_eof;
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

        if (invalid_utf8) {
            slot->utf8_carry.clear();
            return SALUS_NET_ERR_UTF8;
        }
        if (valid_len == 0) {
            if (preserve_pending_on_empty && total > 0 && total <= 3u) {
                slot->utf8_carry.assign(buf.data(), total);
                return saw_timeout ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_INVALID;
            }
            slot->utf8_carry.clear();
            if (saw_timeout) {
                if (idle_dl && std::chrono::steady_clock::now() >= *idle_dl) slot->idle_expired = true;
                return SALUS_NET_ERR_TIMEOUT;
            }
            if (saw_eof) {
                return !saw_clean_eof ? SALUS_NET_ERR_IO : ((total > 0u) ? SALUS_NET_ERR_UTF8 : 0);
            }
            return saw_io_err ? SALUS_NET_ERR_IO : SALUS_NET_ERR_IO;
        }
        if (pending_len > 0 && pending_len <= 3u) {
            slot->utf8_carry.assign(buf.data() + valid_len, pending_len);
        } else {
            slot->utf8_carry.clear();
        }
        slot->last_activity = std::chrono::steady_clock::now();
        buf.resize(valid_len);
        st.read_str_buf = std::move(buf);
        st.read_str_handle = stream_handle;
        return static_cast<int32_t>(valid_len);
    } catch (...) {
        st.clear_str();
        return SALUS_NET_ERR_IO;
    }
}

const char* salus_rt_tls_last_read_str(int32_t stream_handle) {
    const auto& st = net_tls_state();
    if (st.read_str_handle != stream_handle || st.read_str_buf.empty()) return "";
    return st.read_str_buf.c_str();
}

const char* salus_rt_tls_read_str(int32_t stream_handle, int32_t max_bytes, int32_t timeout_ms) {
    const int32_t rc = salus_rt_tls_read_str_fetch(stream_handle, max_bytes, timeout_ms);
    return (rc > 0) ? salus_rt_tls_last_read_str(stream_handle) : "";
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
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_NOT_FOUND;
    std::shared_ptr<TlsSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.tls_slots.take_locked(handle, removed)) return SALUS_NET_ERR_NOT_FOUND;
    }
    auto& st = net_tls_state();
    if (st.read_bytes_handle == handle) st.clear_bytes();
    if (st.read_str_handle == handle) st.clear_str();
    return SALUS_NET_OK;
}

int32_t send_http_impl(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    bool use_tls,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms) {
    if (!method || !*method || !host || !*host || port <= 0 || port > 65535 ||
        !path || !*path || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    if (use_tls && (!ca_pem || !*ca_pem ||
                    (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN))) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(method, true) || has_crlf_or_ctl(host, true) ||
        has_crlf_or_ctl(path, true) || has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    try {
        std::vector<std::pair<std::string, std::string>> extra_hdrs;
        if (!parse_extra_headers(extra_headers_crlf, true, extra_hdrs)) {
            return SALUS_NET_ERR_INVALID;
        }
        std::vector<uint8_t> bin_body;
        if (binary_body != 0) {
            if (!decode_hex_bytes(body_or_hex, bin_body)) {
                return SALUS_NET_ERR_INVALID;
            }
        } else if (body_or_hex && std::strlen(body_or_hex) > static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_INVALID;
        }

        const auto parsed = parse_host_target(host);
        if (!parsed) return SALUS_NET_ERR_INVALID;
        kcenon::network::facade::http_facade::client_config cfg{};
        cfg.host = parsed->bare_host;
        cfg.port = static_cast<std::uint16_t>(port);
        cfg.use_tls = use_tls;
        cfg.use_ssl = use_tls;
        cfg.path = path;
        cfg.timeout = std::chrono::milliseconds(timeout_ms);
        cfg.max_body_bytes = static_cast<std::size_t>(kMaxIoBytes);
        if (use_tls) {
            cfg.security = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN)
                ? kcenon::network::tls_profile::standard_tls12
                : kcenon::network::tls_profile::messaging_tls13;
            cfg.transport_sec = make_security(host, ca_pem, client_cert_pem, client_key_pem, tls_profile);
        } else {
            cfg.transport_sec = kcenon::network::transport_security::plaintext();
        }
        cfg.explicit_security = true;

        kcenon::network::http::http_request req{};
        req.method = method;
        req.target = path;
        req.set_header("Host", format_http_host_header(*parsed, port));
        req.set_header("Content-Type", ct);
        for (const auto& kv : extra_hdrs) {
            req.headers.emplace_back(kv.first, kv.second);
        }
        if (binary_body != 0) {
            req.body = std::move(bin_body);
        } else if (body_or_hex && *body_or_hex) {
            req.set_body(body_or_hex);
        }
        req.set_header("Content-Length", std::to_string(req.body.size()));
        req.set_header("Connection", "close");

        auto res = kcenon::network::facade::http_facade::send_request(cfg, req);
        if (res.is_err()) {
            return map_http_facade_error(res.error().code, use_tls);
        }
        if (res.value().body.size() >= static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        const bool is_utf8 = is_valid_utf8_no_nul(res.value().body.data(), res.value().body.size());
        if (binary_body == 0 && !is_utf8) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        return alloc_resp_ex(
            static_cast<int32_t>(res.value().status_code),
            std::move(res.value().body),
            is_utf8,
            std::move(res.value().headers));
    } catch (...) {
        return use_tls ? SALUS_NET_ERR_TLS_HANDSHAKE : SALUS_NET_ERR_IO;
    }
}

struct DnsResolveJob {
    std::mutex mu;
    std::condition_variable cv;
    struct addrinfo* res = nullptr;
    int gai_rc = 0;
    bool done = false;

    ~DnsResolveJob() {
        if (res) {
            ::freeaddrinfo(res);
            res = nullptr;
        }
    }
};

int32_t resolve_addrinfo_deadline(
    const std::string& bare_host,
    const char* port_str,
    std::chrono::steady_clock::time_point deadline,
    struct addrinfo** out_res) noexcept {
    *out_res = nullptr;
    if (remaining_ms(deadline) <= 0) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    struct addrinfo numeric_hints{};
    numeric_hints.ai_family = AF_UNSPEC;
    numeric_hints.ai_socktype = SOCK_STREAM;
    numeric_hints.ai_flags = AI_NUMERICHOST;
    struct addrinfo* num_res = nullptr;
    if (::getaddrinfo(bare_host.c_str(), port_str, &numeric_hints, &num_res) == 0 && num_res) {
        *out_res = num_res;
        return SALUS_NET_OK;
    }
    if (num_res) ::freeaddrinfo(num_res);

    try {
        auto job = std::make_shared<DnsResolveJob>();
        std::string host_copy = bare_host;
        std::string port_copy = port_str;
        std::thread([job, host = std::move(host_copy), port = std::move(port_copy)]() noexcept {
            struct addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* res = nullptr;
            const int rc = SALUS_RESOLVE_GETADDRINFO(host.c_str(), port.c_str(), &hints, &res);
            std::lock_guard<std::mutex> lk(job->mu);
            job->gai_rc = rc;
            job->res = (rc == 0) ? res : nullptr;
            if (rc != 0 && res) ::freeaddrinfo(res);
            job->done = true;
            job->cv.notify_one();
        }).detach();

        std::unique_lock<std::mutex> lk(job->mu);
        if (!job->cv.wait_until(lk, deadline, [&]() { return job->done; })) {
            return SALUS_NET_ERR_TIMEOUT;
        }
        if (job->gai_rc != 0 || !job->res) {
            return SALUS_NET_ERR_CONNECT;
        }
        *out_res = job->res;
        job->res = nullptr;
        return SALUS_NET_OK;
    } catch (...) {
        return SALUS_NET_ERR_CONNECT;
    }
}

int32_t effective_stream_deadline_locked(
    TlsSlot& slot,
    int32_t timeout_ms,
    std::chrono::steady_clock::time_point& out_deadline,
    std::optional<std::chrono::steady_clock::time_point>& out_idle_deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    out_deadline = now + std::chrono::milliseconds(timeout_ms);
    out_idle_deadline.reset();
    if (slot.idle_expired) {
        return SALUS_NET_ERR_TIMEOUT;
    }
    if (slot.idle_timeout_ms > 0) {
        const auto idle_dl = slot.last_activity + std::chrono::milliseconds(slot.idle_timeout_ms);
        if (now >= idle_dl) {
            slot.idle_expired = true;
            return SALUS_NET_ERR_TIMEOUT;
        }
        out_idle_deadline = idle_dl;
        if (idle_dl < out_deadline) {
            out_deadline = idle_dl;
        }
    }
    return SALUS_NET_OK;
}

} // namespace

extern "C" {

int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return send_http_impl(
        method, host, port, path, content_type, nullptr, body, 0,
        false, nullptr, nullptr, nullptr, SALUS_TLS_PROFILE_TLS13, timeout_ms);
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
    return send_http_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        false, nullptr, nullptr, nullptr, SALUS_TLS_PROFILE_TLS13, timeout_ms);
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
    return send_http_impl(
        method, host, port, path, content_type, nullptr, body, 0,
        true, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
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
    return send_http_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        true, ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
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
    return send_http_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        true, ca_pem, client_cert_pem, client_key_pem, tls_profile, timeout_ms);
}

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
    int32_t timeout_ms) {
    if (!method || !*method || !host || !*host || port <= 0 || port > 65535 ||
        !path || !*path || !ca_pem || !*ca_pem || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs ||
        max_header_bytes < 1 || max_header_bytes > kMaxIoBytes ||
        max_response_body_bytes < 0 || max_response_body_bytes > kMaxIoBytes) {
        return SALUS_NET_ERR_INVALID;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    const bool has_bearer = (bearer_token_secret && *bearer_token_secret);
    if (has_bearer && has_crlf_or_ctl(bearer_token_secret, true)) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(method, true) || has_crlf_or_ctl(host, true) ||
        has_crlf_or_ctl(path, true) || has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    std::string req_wire;
    try {
        std::vector<std::pair<std::string, std::string>> extra_hdrs;
        if (!parse_extra_headers(extra_headers_crlf, true, extra_hdrs, has_bearer)) {
            return SALUS_NET_ERR_INVALID;
        }
        std::vector<uint8_t> bin_body;
        if (binary_body != 0) {
            if (!decode_hex_bytes(body_or_hex, bin_body)) return SALUS_NET_ERR_INVALID;
        } else if (body_or_hex && std::strlen(body_or_hex) > static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_INVALID;
        }
        const auto parsed = parse_host_target(host);
        if (!parsed) return SALUS_NET_ERR_INVALID;

        const std::size_t body_len = (binary_body != 0)
            ? bin_body.size()
            : ((body_or_hex && *body_or_hex) ? std::strlen(body_or_hex) : 0u);
        const std::size_t bearer_len = has_bearer ? std::strlen(bearer_token_secret) : 0u;
        req_wire.reserve(bearer_len + body_len + 512u);
        req_wire += method;
        req_wire += ' ';
        req_wire += path;
        req_wire += " HTTP/1.1\r\nHost: ";
        req_wire += format_http_host_header(*parsed, port);
        req_wire += "\r\nContent-Type: ";
        req_wire += ct;
        req_wire += "\r\n";
        if (has_bearer) {
            req_wire += "Authorization: Bearer ";
            req_wire.append(bearer_token_secret, bearer_len);
            req_wire += "\r\n";
        }
        for (const auto& kv : extra_hdrs) {
            req_wire += kv.first;
            req_wire += ": ";
            req_wire += kv.second;
            req_wire += "\r\n";
        }
        req_wire += "Content-Length: ";
        req_wire += std::to_string(body_len);
        req_wire += "\r\nConnection: close\r\n\r\n";
        if (binary_body != 0 && !bin_body.empty()) {
            req_wire.append(reinterpret_cast<const char*>(bin_body.data()), bin_body.size());
            salus::kcenon_net_http::cleanse_bytes(bin_body);
        } else if (body_len > 0u) {
            req_wire.append(body_or_hex, body_len);
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        OwnedTlsConn conn;
        const int32_t crc = connect_tls_deadline_raw(
            *parsed, host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline, conn);
        if (crc != SALUS_NET_OK) {
            salus::kcenon_net_http::cleanse_string(req_wire);
            return crc;
        }
        const int32_t wrc = drive_ssl_write_all_deadline(
            conn.ssl, conn.fd, req_wire.data(), req_wire.size(), deadline);
        salus::kcenon_net_http::cleanse_string(req_wire);
        if (wrc < 0) {
            return wrc;
        }
        return salus::kcenon_net_http::read_bounded_https_response(
            conn.ssl,
            conn.fd,
            salus::kcenon_net_http::is_method_head(method),
            binary_body != 0,
            static_cast<std::size_t>(max_header_bytes),
            static_cast<std::size_t>(max_response_body_bytes),
            deadline,
            drive_ssl_read_once_deadline,
            is_valid_utf8_no_nul,
            alloc_resp_ex);
    } catch (...) {
        salus::kcenon_net_http::cleanse_string(req_wire);
        return SALUS_NET_ERR_TLS_HANDSHAKE;
    }
}

int32_t salus_rt_http_response_status(int32_t resp_handle) {
    auto slot = lookup_resp(resp_handle);
    if (!slot) return SALUS_NET_ERR_NOT_FOUND;
    return slot->status;
}

const char* salus_rt_http_response_body(int32_t resp_handle) {
    try {
        auto slot = lookup_resp(resp_handle);
        if (!slot || !slot->body_is_utf8) return "";
        auto& st = net_tls_state();
        st.resp_body_buf = slot->body_text;
        return st.resp_body_buf.c_str();
    } catch (...) {
        return "";
    }
}

const char* salus_rt_http_response_header(int32_t resp_handle, const char* name) {
    if (!name || !*name) return "";
    try {
        auto slot = lookup_resp(resp_handle);
        if (!slot) return "";
        const std::string_view want(name);
        auto& st = net_tls_state();
        for (const auto& kv : slot->headers) {
            if (iequals_ascii_sv(kv.first, want)) {
                st.resp_hdr_val_buf = kv.second;
                return st.resp_hdr_val_buf.c_str();
            }
        }
        return "";
    } catch (...) {
        return "";
    }
}

const char* salus_rt_http_response_headers(int32_t resp_handle) {
    try {
        auto slot = lookup_resp(resp_handle);
        if (!slot) return "";
        auto& st = net_tls_state();
        st.resp_hdrs_buf = slot->headers_crlf;
        return st.resp_hdrs_buf.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_http_response_body_len(int32_t resp_handle) {
    auto slot = lookup_resp(resp_handle);
    if (!slot) return SALUS_NET_ERR_NOT_FOUND;
    return static_cast<int32_t>(slot->body_bytes.size());
}

const char* salus_rt_http_response_body_hex(int32_t resp_handle) {
    try {
        auto slot = lookup_resp(resp_handle);
        if (!slot || slot->body_bytes.empty()) return "";
        auto& st = net_tls_state();
        st.resp_hex_buf = encode_hex_bytes(slot->body_bytes);
        return st.resp_hex_buf.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return SALUS_NET_ERR_NOT_FOUND;
    std::shared_ptr<HttpRespSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.resp_slots.take_locked(resp_handle, removed)) return SALUS_NET_ERR_NOT_FOUND;
    }
    net_tls_state().clear_resp_buffers();
    return SALUS_NET_OK;
}

int32_t salus_rt_http_response_active_count(void) {
    if (g_net_registry_destroyed.load(std::memory_order_acquire)) return 0;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    int32_t count = 0;
    for (const auto& s : reg.resp_slots.slots) {
        if (s) ++count;
    }
    return count;
}

int32_t salus_rt_http_send_response_ex(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || timeout_ms <= 0 || timeout_ms > kMaxTimeoutMs) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && *content_type) ? content_type : "application/json";
    if (has_crlf_or_ctl(ct, false)) {
        return SALUS_NET_ERR_INVALID;
    }
    std::vector<std::pair<std::string, std::string>> extra_hdrs;
    if (!parse_extra_headers(extra_headers_crlf, true, extra_hdrs)) {
        return SALUS_NET_ERR_INVALID;
    }
    std::vector<uint8_t> bin_body;
    const char* raw_body = nullptr;
    std::size_t blen = 0;
    if (binary_body != 0) {
        if (!decode_hex_bytes(body_or_hex, bin_body)) {
            return SALUS_NET_ERR_INVALID;
        }
        blen = bin_body.size();
        raw_body = reinterpret_cast<const char*>(bin_body.data());
    } else {
        raw_body = body_or_hex ? body_or_hex : "";
        blen = std::strlen(raw_body);
        if (blen > static_cast<std::size_t>(kMaxIoBytes)) {
            return SALUS_NET_ERR_INVALID;
        }
    }
    const bool bodyless = (status_code >= 100 && status_code <= 199) || status_code == 204 || status_code == 304;
    if (bodyless && blen > 0) {
        return SALUS_NET_ERR_INVALID;
    }
    ensure_sigpipe_ignored();
    try {
        const char* reason = http_reason_phrase(status_code);
        std::string resp = "HTTP/1.1 " + std::to_string(status_code) + " " + reason + "\r\n";
        if (!bodyless) {
            resp += "Content-Type: " + std::string(ct) + "\r\n";
        }
        for (const auto& kv : extra_hdrs) {
            resp += kv.first + ": " + kv.second + "\r\n";
        }
        if (!bodyless) {
            resp += "Content-Length: " + std::to_string(blen) + "\r\n";
        }
        resp += "Connection: close\r\n\r\n";
        if (blen > 0 && raw_body) {
            resp.append(raw_body, blen);
        }
        return tls_write_bytes_deadline(tls_stream_handle, resp.data(), resp.size(), timeout_ms);
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return salus_rt_http_send_response_ex(tls_stream_handle, status_code, content_type, nullptr, body, 0, timeout_ms);
}

#if defined(SALUS_ENABLE_NET_FUZZ_HOOKS)
int32_t salus_rt_kcenon_net_fuzz_http1(const uint8_t* data, size_t size) {
    if (!data && size > 0) return SALUS_NET_ERR_INVALID;
    static const uint8_t empty_byte = 0;
    const uint8_t* ptr = data ? data : &empty_byte;

    try {
        // 1. Direct fuzzing of kcenon::network::http_internal::http1_response_parser
        //    (status line, header folding/CL/TE conflict, chunked transfer encoding, trailers).
        for (int mode = 0; mode < 2; ++mode) {
            kcenon::network::http_internal::http1_response_parser resp_parser{};
            resp_parser.set_expect_no_body(mode == 1);
            const auto res = resp_parser.feed(std::span<const std::uint8_t>(ptr, size));
            if (res.is_ok() && resp_parser.is_complete()) {
                const auto& r = resp_parser.response();
                (void)r.status_code;
                (void)r.headers.size();
                kcenon::network::http_internal::http_response ser{};
                ser.status_code = (r.status_code >= 100 && r.status_code <= 599) ? r.status_code : 200;
                ser.reason = r.reason.empty() ? "OK" : r.reason;
                ser.body = r.body;
                (void)kcenon::network::http_internal::serialize_http1_response(ser);
            }
        }

        // Incremental 1..13-byte chunk feeding over structured chunked envelope to exercise state machine.
        std::string chunked_probe = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
        chunked_probe.append(reinterpret_cast<const char*>(ptr), size);
        kcenon::network::http_internal::http1_response_parser inc_parser{};
        const size_t step = (size > 0 && (ptr[0] % 7u) != 0u) ? ((ptr[0] % 7u) + 1u) : 5u;
        for (size_t off = 0; off < chunked_probe.size(); off += step) {
            const size_t n = std::min(step, chunked_probe.size() - off);
            const auto span_chunk = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(chunked_probe.data() + off), n);
            const auto r = inc_parser.feed(span_chunk);
            if (r.is_err() || r.value()) break;
        }

        // 2. Request parser, request serializer, and RFC 9218 HTTP Priority parser.
        kcenon::network::http_internal::http1_request_parser req_parser{};
        const auto req_res = req_parser.feed(std::span<const std::uint8_t>(ptr, size));
        if (req_res.is_ok() && req_parser.is_complete()) {
            kcenon::network::http_internal::http_request ser_req = req_parser.request();
            (void)kcenon::network::http_internal::serialize_http1_request(ser_req);
        }
        const std::string_view sv(reinterpret_cast<const char*>(ptr), size);
        (void)kcenon::network::http::parse_http_priority(sv);

        // 3. Adapter host target parser, CRLF validator, and UTF-8 scalar stream validator.
        std::size_t valid_len = 0;
        std::size_t pending_len = 0;
        (void)validate_utf8_stream_prefix(ptr, size, valid_len, pending_len);
        (void)is_valid_utf8_no_nul(ptr, size);

        std::string host_cand(reinterpret_cast<const char*>(ptr), std::min<size_t>(size, 600u));
        for (char& c : host_cand) {
            if (c == '\0') c = 'A';
        }
        (void)has_crlf_or_ctl(host_cand.c_str(), false);
        (void)has_crlf_or_ctl(host_cand.c_str(), true);
        if (const auto parsed = parse_host_target(host_cand.c_str())) {
            (void)format_http_host_header(*parsed, 8443);
        }
    } catch (...) {
        return SALUS_NET_ERR_IO;
    }
    return SALUS_NET_OK;
}
#endif /* SALUS_ENABLE_NET_FUZZ_HOOKS */

} // extern "C"

#endif /* SALUS_USE_KCENON_NETWORK */
