/* Opt-in kcenon::logger + kcenon::monitoring backend for runtime/abi/salus_rt_observability.h.
 *
 * Tracks kcenon/logger_system and kcenon/monitoring_system 'main' branch by default
 * (configurable via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF).
 *
 * Enforces CL-04 (zero plaintext PHI/tokens in operational logs) and CL-10 (strict
 * separation between tamper-evident hash-chained audit logs and operational logs)
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_observability.h"
#include "../abi/salus_rt_sha256.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_LOGGER) && SALUS_USE_KCENON_LOGGER

#include <kcenon/logger/interfaces/log_entry.h>
#include <kcenon/logger/writers/file_writer.h>
#include <kcenon/monitoring/core/performance_monitor.h>

#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

constexpr std::size_t kMaxSinks = 64;
constexpr std::size_t kMaxPathLen = SALUS_OBS_MAX_PATH_LEN;
constexpr int64_t kMaxHistMs = SALUS_OBS_MAX_HIST_MS;
constexpr const char* kAuditMagic = "#SALUS_AUDIT_V2";
constexpr const char* kCheckpointMagic = "#SALUS_AUDIT_CHECKPOINT_V1";
constexpr const char* kCheckpointDomain = "SALUS_AUDIT_CHECKPOINT_V1";

bool read_audit_line_strict(std::FILE* f, char* buf, std::size_t cap, bool& bad_line, bool& io_err) noexcept {
    bad_line = false;
    io_err = false;
    std::size_t len = 0;
    int ch = 0;
    while ((ch = std::fgetc(f)) != EOF) {
        if (ch == '\0') { bad_line = true; return true; }
        if (ch == '\n') { buf[len] = '\0'; return true; }
        if (len + 1 >= cap) { bad_line = true; return true; }
        buf[len++] = static_cast<char>(ch);
    }
    if (std::ferror(f)) { io_err = true; return false; }
    if (len > 0) { buf[len] = '\0'; return true; }
    return false;
}

std::string compute_record_hash(
    const std::string& prev_hash,
    int64_t seq,
    int64_t ts_ms,
    const char* actor,
    const char* action,
    const char* resource_id) {
    char header[192];
    const int n = std::snprintf(
        header,
        sizeof(header),
        "%s|%lld|%lld|",
        prev_hash.c_str(),
        static_cast<long long>(seq),
        static_cast<long long>(ts_ms));
    const std::size_t hlen = (n > 0 && static_cast<std::size_t>(n) < sizeof(header))
        ? static_cast<std::size_t>(n)
        : (n > 0 ? sizeof(header) - 1 : 0);
    salus_sha256_ctx ctx;
    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(header), hlen);
    const char* a = actor ? actor : "";
    const char* act = action ? action : "";
    const char* res = resource_id ? resource_id : "";
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(a), std::strlen(a));
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>("|"), 1u);
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(act), std::strlen(act));
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>("|"), 1u);
    salus_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(res), std::strlen(res));
    uint8_t digest[32];
    salus_sha256_final(&ctx, digest);
    std::string out(64u, '\0');
    salus_sha256_to_hex(digest, sizeof(digest), out.data());
    salus_sha256_wipe(digest, sizeof(digest));
    return out;
}

bool file_has_audit_magic(const char* path) noexcept {
#if defined(__unix__) || defined(__APPLE__)
    const int rfd = ::open(path, O_RDONLY | O_NOFOLLOW);
    if (rfd < 0) return false;
    char hdr[16];
    const ssize_t n = ::read(rfd, hdr, 15);
    ::close(rfd);
    return n == 15 && std::memcmp(hdr, kAuditMagic, 15) == 0;
#else
    (void)path;
    return false;
#endif
}

bool ci_starts_with(const char* p, std::size_t rem, const char* lit, std::size_t lit_len) noexcept {
    if (rem < lit_len) return false;
    for (std::size_t i = 0; i < lit_len; ++i) {
        if (std::tolower(static_cast<unsigned char>(p[i])) !=
            std::tolower(static_cast<unsigned char>(lit[i]))) {
            return false;
        }
    }
    return true;
}

bool is_kr_rrn13_at(const char* msg, std::size_t n, std::size_t i) noexcept {
    if (i + 13 > n) return false;
    if (i > 0 && std::isalnum(static_cast<unsigned char>(msg[i - 1]))) return false;
    if (i + 13 < n && std::isalnum(static_cast<unsigned char>(msg[i + 13]))) return false;
    for (std::size_t k = 0; k < 13; ++k) {
        if (!std::isdigit(static_cast<unsigned char>(msg[i + k]))) return false;
    }
    const int mm = (msg[i + 2] - '0') * 10 + (msg[i + 3] - '0');
    const int dd = (msg[i + 4] - '0') * 10 + (msg[i + 5] - '0');
    const char g = msg[i + 6];
    return mm >= 1 && mm <= 12 && dd >= 1 && dd <= 31 && (g >= '1' && g <= '4');
}

bool is_ssn_at(const char* s, std::size_t n, std::size_t i) noexcept {
    if (i + 11 > n) return false;
    if (i > 0 && std::isdigit(static_cast<unsigned char>(s[i - 1]))) return false;
    if (i + 11 < n && std::isdigit(static_cast<unsigned char>(s[i + 11]))) return false;
    if (s[i + 3] != '-' || s[i + 6] != '-') return false;
    for (std::size_t k = 0; k < 11; ++k) {
        if (k == 3 || k == 6) continue;
        if (!std::isdigit(static_cast<unsigned char>(s[i + k]))) return false;
    }
    return true;
}

bool is_rrn_dash_at(const char* s, std::size_t n, std::size_t i) noexcept {
    if (i + 14 > n) return false;
    if (i > 0 && std::isdigit(static_cast<unsigned char>(s[i - 1]))) return false;
    if (i + 14 < n && std::isdigit(static_cast<unsigned char>(s[i + 14]))) return false;
    if (s[i + 6] != '-') return false;
    for (std::size_t k = 0; k < 14; ++k) {
        if (k == 6) continue;
        if (!std::isdigit(static_cast<unsigned char>(s[i + k]))) return false;
    }
    return true;
}

std::string normalize_path_key(const char* path) {
    if (!path) return {};
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(std::filesystem::path(path), ec);
    return ec ? std::string(path) : canon.string();
}

std::string escape_log_field(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20 || c == 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02x", static_cast<unsigned int>(c));
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool has_ctrl_or_pipe(const char* s) noexcept {
    if (!s || !*s) return true;
    for (; *s; ++s) {
        const auto c = static_cast<unsigned char>(*s);
        if (c == '\n' || c == '\r' || c == '|') return true;
    }
    return false;
}

bool is_unicode_phi_letter(std::uint32_t cp) noexcept {
    if (cp < 0x80u) return std::isalpha(static_cast<unsigned char>(cp)) != 0;
    if (cp == 0x00A0u) return false;
    if (cp >= 0x2000u && cp <= 0x206Fu) return false;
    if (cp >= 0x3000u && cp <= 0x303Fu) return false;
    if ((cp >= 0xFF01u && cp <= 0xFF0Fu) || (cp >= 0xFF1Au && cp <= 0xFF20u)) return false;
    return true;
}

int decode_utf8_cp(const unsigned char* s, std::size_t n, std::size_t pos, std::uint32_t& out_cp) noexcept {
    if (pos >= n) return 0;
    const unsigned char b0 = s[pos];
    if (b0 < 0x80u) {
        out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (b0 < 0xC2u || pos + 1u >= n) return 0;
        const unsigned char b1 = s[pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) return 0;
        out_cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6) | static_cast<std::uint32_t>(b1 & 0x3Fu);
        return 2;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= n) return 0;
        const unsigned char b1 = s[pos + 1u];
        const unsigned char b2 = s[pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 6) |
                                 static_cast<std::uint32_t>(b2 & 0x3Fu);
        if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
        out_cp = cp;
        return 3;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (b0 > 0xF4u || pos + 3u >= n) return 0;
        const unsigned char b1 = s[pos + 1u];
        const unsigned char b2 = s[pos + 2u];
        const unsigned char b3 = s[pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x07u) << 18) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 12) |
                                 (static_cast<std::uint32_t>(b2 & 0x3Fu) << 6) |
                                 static_cast<std::uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
        out_cp = cp;
        return 4;
    }
    return 0;
}

bool is_preceded_by_phi_letter(const char* s, std::size_t pos) noexcept {
    if (pos == 0u) return false;
    const auto* u = reinterpret_cast<const unsigned char*>(s);
    std::size_t start = pos - 1u;
    std::size_t back = 0u;
    while (start > 0u && back < 3u && (u[start] & 0xC0u) == 0x80u) {
        --start;
        ++back;
    }
    std::uint32_t cp_before = 0u;
    const int len_before = decode_utf8_cp(u, pos, start, cp_before);
    return len_before > 0 && start + static_cast<std::size_t>(len_before) == pos &&
           is_unicode_phi_letter(cp_before);
}

bool is_phi_apostrophe_inner(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos == 0u || pos + 1u >= n || !is_preceded_by_phi_letter(s, pos)) return false;
    const auto* u = reinterpret_cast<const unsigned char*>(s);
    std::uint32_t cp_after = 0u;
    const int len_after = decode_utf8_cp(u, n, pos + 1u, cp_after);
    return len_after > 0 && is_unicode_phi_letter(cp_after);
}

bool is_phi_stop_delim(char ch) noexcept {
    return ch == ',' || ch == ';' || ch == '|' || ch == '}' || ch == ']' || ch == ')' ||
           ch == '\r' || ch == '\n';
}

std::size_t match_escaped_htab_unit(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || s[pos] != '\\') return 0u;
    std::size_t bs = pos;
    while (bs < n && s[bs] == '\\') ++bs;
    if (bs >= n) return 0u;
    if (s[bs] == 't') return (bs - pos) + 1u;
    if ((s[bs] == 'u' || s[bs] == 'U') && bs + 4u < n &&
        s[bs + 1u] == '0' && s[bs + 2u] == '0' &&
        ((s[bs + 3u] == '0' && s[bs + 4u] == '9') ||
         (s[bs + 3u] == '2' && s[bs + 4u] == '0'))) {
        return (bs - pos) + 5u;
    }
    return 0u;
}

std::size_t match_auth_scheme_sep(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n) return 0u;
    if (s[pos] == ' ' || s[pos] == '\t') return 1u;
    return match_escaped_htab_unit(s, n, pos);
}

std::size_t match_spaced_ssn_at(const char* s, std::size_t n, std::size_t pos) noexcept {
    std::size_t p = pos;
    if (p + 3u > n) return 0u;
    for (std::size_t k = 0u; k < 3u; ++k) {
        if (!std::isdigit(static_cast<unsigned char>(s[p++]))) return 0u;
    }
    std::size_t ws1 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws1;
        } else {
            const std::size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws1;
        }
    }
    if (ws1 == 0u || p + 2u > n) return 0u;
    for (std::size_t k = 0u; k < 2u; ++k) {
        if (!std::isdigit(static_cast<unsigned char>(s[p++]))) return 0u;
    }
    std::size_t ws2 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws2;
        } else {
            const std::size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws2;
        }
    }
    if (ws2 == 0u || p + 4u > n) return 0u;
    for (std::size_t k = 0u; k < 4u; ++k) {
        if (!std::isdigit(static_cast<unsigned char>(s[p++]))) return 0u;
    }
    if (p < n && std::isalnum(static_cast<unsigned char>(s[p]))) return 0u;
    return p - pos;
}

bool is_phi_next_field(const char* s, std::size_t n, std::size_t pos) noexcept {
    std::size_t k = pos;
    while (k < n && (std::isalnum(static_cast<unsigned char>(s[k])) ||
                     s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
    }
    return (k > pos && k < n && s[k] == '=') ||
           ci_starts_with(s + pos, n - pos, "phi:", 4) ||
           (ci_starts_with(s + pos, n - pos, "bearer", 6) &&
            match_auth_scheme_sep(s, n, pos + 6u) > 0u) ||
           (ci_starts_with(s + pos, n - pos, "basic", 5) &&
            match_auth_scheme_sep(s, n, pos + 5u) > 0u) ||
           ci_starts_with(s + pos, n - pos, "pid|", 4) ||
           ci_starts_with(s + pos, n - pos, "nk1|", 4);
}

bool is_phi_boundary_after_quote(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || is_phi_stop_delim(s[pos])) return true;
    if (s[pos] == ' ' || s[pos] == '\t') {
        std::size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || is_phi_stop_delim(s[next]) || is_phi_next_field(s, n, next);
    }
    return false;
}

bool is_phi_strict_outer_close(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n) return true;
    const char ch = s[pos];
    if (ch == '\r' || ch == '\n') return true;
    if (ch == '}' || ch == ']' || ch == ')') {
        std::size_t next = pos;
        while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                            s[next] == ' ' || s[next] == '\t')) {
            ++next;
        }
        if (next >= n || s[next] == '\r' || s[next] == '\n' ||
            is_phi_next_field(s, n, next)) {
            return true;
        }
        if (s[next] == ',' || s[next] == ';' || s[next] == '|') {
            ++next;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            return next >= n || s[next] == '\r' || s[next] == '\n' ||
                   is_phi_next_field(s, n, next);
        }
        return false;
    }
    if (ch == ' ' || ch == '\t') {
        std::size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    if (ch == ',' || ch == ';' || ch == '|') {
        std::size_t next = pos + 1u;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    return false;
}

bool has_structured_json_sensitive_key_at_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept;

bool is_sensitive_field_start_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept {
    return ci_starts_with(s + pos, n - pos, "phi:", 4) ||
           ci_starts_with(s + pos, n - pos, "patientname=", 12) ||
           ci_starts_with(s + pos, n - pos, "patient_name=", 13) ||
           ci_starts_with(s + pos, n - pos, "pid|", 4) ||
           ci_starts_with(s + pos, n - pos, "nk1|", 4) ||
           (ci_starts_with(s + pos, n - pos, "bearer", 6) &&
            match_auth_scheme_sep(s, n, pos + 6u) > 0u) ||
           (ci_starts_with(s + pos, n - pos, "basic", 5) &&
            match_auth_scheme_sep(s, n, pos + 5u) > 0u) ||
           ci_starts_with(s + pos, n - pos, "ssn=", 4) ||
           ci_starts_with(s + pos, n - pos, "rrn=", 4) ||
           ci_starts_with(s + pos, n - pos, "rrn:", 4) ||
           has_structured_json_sensitive_key_at_impl(s, n, pos, allow_tail);
}

std::size_t match_escaped_ws_unit(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || s[pos] != '\\') return 0u;
    std::size_t bs = pos;
    while (bs < n && s[bs] == '\\') ++bs;
    if (bs >= n) return 0u;
    if (s[bs] == 'r' || s[bs] == 'n' || s[bs] == 't' || s[bs] == 'f') {
        return (bs - pos) + 1u;
    }
    if ((s[bs] == 'u' || s[bs] == 'U') && bs + 4u < n &&
        s[bs + 1u] == '0' && s[bs + 2u] == '0') {
        const char h = static_cast<char>(std::tolower(static_cast<unsigned char>(s[bs + 4u])));
        if ((s[bs + 3u] == '0' && (h == '9' || h == 'a' || h == 'c' || h == 'd')) ||
            (s[bs + 3u] == '2' && h == '0')) {
            return (bs - pos) + 5u;
        }
    }
    return 0u;
}

bool is_hl7_start_boundary_at(const char* s, std::size_t n, std::size_t pos) noexcept {
    (void)n;
    if (pos == 0u) return true;
    const char prev = s[pos - 1u];
    const char prev_l = static_cast<char>(std::tolower(static_cast<unsigned char>(prev)));
    return prev == '\r' || prev == '\n' || std::isspace(static_cast<unsigned char>(prev)) ||
           prev == ';' || prev == ',' || prev == '|' || prev == '}' ||
           prev == ']' || prev == ')' || prev == '"' || prev == '\'' ||
           prev == '=' || prev == ':' || prev == '(' || prev == '[' || prev == '{' ||
           (pos >= 2u && s[pos - 2u] == '\\' &&
            (prev == 'r' || prev == 'n' || prev == 't' || prev == 'f')) ||
           (pos >= 6u && s[pos - 6u] == '\\' &&
            (s[pos - 5u] == 'u' || s[pos - 5u] == 'U') &&
            s[pos - 4u] == '0' && s[pos - 3u] == '0' &&
            ((s[pos - 2u] == '0' &&
              (prev_l == '9' || prev_l == 'a' || prev_l == 'c' || prev_l == 'd')) ||
             (s[pos - 2u] == '2' && prev_l == '0')));
}

bool is_restart_sensitive_field_at_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept {
    if (pos >= n || !is_sensitive_field_start_impl(s, n, pos, allow_tail)) return false;
    if (ci_starts_with(s + pos, n - pos, "pid|", 4) ||
        ci_starts_with(s + pos, n - pos, "nk1|", 4)) {
        return is_hl7_start_boundary_at(s, n, pos);
    }
    return true;
}

bool is_restart_sensitive_field_at(const char* s, std::size_t n, std::size_t pos) noexcept {
    return is_restart_sensitive_field_at_impl(s, n, pos, true);
}

bool is_escaped_ws_sensitive_at(const char* s, std::size_t n, std::size_t pos,
                                std::size_t* checked_end) noexcept {
    if (pos >= n || s[pos] != '\\') return false;
    if (checked_end && pos < *checked_end) return false;
    std::size_t k = pos;
    bool saw_esc = false;
    while (k < n) {
        if (s[k] == '\\') {
            const std::size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = true;
                continue;
            }
            break;
        }
        if (saw_esc && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
            continue;
        }
        break;
    }
    if (!saw_esc) {
        if (checked_end) {
            std::size_t bs = pos;
            while (bs < n && s[bs] == '\\') ++bs;
            if (bs > *checked_end) *checked_end = bs;
        }
        return false;
    }
    if (k < n && is_restart_sensitive_field_at(s, n, k)) {
        return true;
    }
    if (checked_end && k > *checked_end) {
        *checked_end = k;
    }
    return false;
}

bool is_json_key_at(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || (s[pos] != '"' && s[pos] != '\'')) return false;
    const char q = s[pos];
    std::size_t j = pos + 1u;
    std::size_t len = 0u;
    while (j < n && s[j] != '\r' && s[j] != '\n' && s[j] != '|') {
        if (s[j] == '\\' && j + 1u < n && s[j + 1u] != '\r' && s[j + 1u] != '\n') {
            j += 2u;
            ++len;
            continue;
        }
        if (s[j] == q) {
            if (len == 0u) return false;
            ++j;
            while (j < n && (s[j] == ' ' || s[j] == '\t')) ++j;
            return j < n && s[j] == ':';
        }
        ++j;
        ++len;
    }
    return false;
}

bool is_hl7_bracket_close(const char* s, std::size_t n, std::size_t pos) noexcept {
    std::size_t next = pos;
    while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                        s[next] == ' ' || s[next] == '\t')) {
        ++next;
    }
    if (next >= n || s[next] == '\r' || s[next] == '\n' ||
        is_phi_next_field(s, n, next)) {
        return true;
    }
    if (s[next] == ',' || s[next] == ';') {
        ++next;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               is_phi_next_field(s, n, next) || is_json_key_at(s, n, next);
    }
    return false;
}

bool is_hl7_comma_close(const char* s, std::size_t n, std::size_t pos) noexcept {
    std::size_t next = pos + 1u;
    while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
    return next >= n || s[next] == '\r' || s[next] == '\n' ||
           ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
            is_hl7_bracket_close(s, n, next)) ||
           is_phi_next_field(s, n, next) ||
           is_json_key_at(s, n, next);
}

bool is_hl7_outer_quote_close(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return true;
    if (s[pos] == '}' || s[pos] == ']' || s[pos] == ')') {
        return is_hl7_bracket_close(s, n, pos);
    }
    if (s[pos] == ' ' || s[pos] == '\t') {
        std::size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        if (next < n && (s[next] == ',' || s[next] == ';')) {
            return is_hl7_comma_close(s, n, next);
        }
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_hl7_bracket_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    if (s[pos] == ',' || s[pos] == ';') {
        return is_hl7_comma_close(s, n, pos);
    }
    return false;
}

bool is_closing_line_quote_at(const char* s, std::size_t n, std::size_t pos,
                              char line_quote) noexcept {
    if (line_quote == '\0' || pos >= n || s[pos] != line_quote) return false;
    std::size_t qrun = 1u;
    while (pos + qrun < n && s[pos + qrun] == line_quote) ++qrun;
    const std::size_t after = pos + qrun;
    if ((qrun % 2u) == 1u) {
        return after >= n || std::isspace(static_cast<unsigned char>(s[after])) ||
               is_phi_stop_delim(s[after]);
    }
    return after >= n || s[after] == '\r' || s[after] == '\n' || is_phi_stop_delim(s[after]);
}

bool is_esc_outer_close_boundary(const char* s, std::size_t n, std::size_t pos,
                                 char line_quote) noexcept {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' || is_phi_stop_delim(s[pos]) ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_boundary_after_quote(s, n, pos)) {
        return true;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || std::isspace(static_cast<unsigned char>(s[pos + 1u])) ||
         is_phi_stop_delim(s[pos + 1u]) ||
         is_closing_line_quote_at(s, n, pos + 1u, line_quote))) {
        return true;
    }
    return false;
}

bool is_esc_strict_outer_close_boundary(const char* s, std::size_t n, std::size_t pos,
                                        char line_quote) noexcept {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_strict_outer_close(s, n, pos)) {
        return true;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || is_closing_line_quote_at(s, n, pos + 1u, line_quote) ||
         is_phi_strict_outer_close(s, n, pos + 1u))) {
        return true;
    }
    return false;
}

bool is_kv_assignment_at(const char* s, std::size_t n, std::size_t pos, char line_quote,
                         std::size_t* esc_checked_end) noexcept {
    std::size_t k = pos;
    while (k < n && (std::isalnum(static_cast<unsigned char>(s[k])) ||
                     s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
    }
    if (k == pos || k >= n || s[k] != '=') return false;
    const std::size_t v = k + 1u;
    if (v >= n || s[v] == '=' || std::isspace(static_cast<unsigned char>(s[v])) ||
        is_phi_stop_delim(s[v]) || match_escaped_ws_unit(s, n, v) > 0u) {
        return false;
    }
    std::size_t p = v;
    bool saw_quote = false;
    char first_q = '\0';
    std::size_t first_bs = 0u;
    while (p < n) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = true;
            ++p;
            continue;
        }
        if (s[p] == '\\') {
            std::size_t bs = 0u;
            while (p + bs < n && s[p + bs] == '\\') ++bs;
            if (p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = true;
                p += bs + 1u;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        std::size_t u = v;
        while (u < n && (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) ++u;
        if (u > v) {
            bool at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                std::size_t qbs = 0u;
                while (u + qbs < n && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && u + qbs < n && (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = true;
                }
            }
            if (at_quote_end || u >= n || std::isspace(static_cast<unsigned char>(s[u])) ||
                is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at(s, n, u)) {
                return false;
            }
        }
        return true;
    }
    if (p >= n || std::isspace(static_cast<unsigned char>(s[p])) ||
        is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at(s, n, p) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return false;
    }
    std::size_t qscan = p;
    while (qscan < n && s[qscan] != '\r' && s[qscan] != '\n') {
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_at(s, n, qscan, esc_checked_end) ||
            is_restart_sensitive_field_at(s, n, qscan)) {
            return false;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return false;
            }
            if (s[qscan] == '\\') {
                std::size_t cbs = 0u;
                while (qscan + cbs < n && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return true;
                }
                if ((cbs % 2u) == 0u) { qscan += cbs; continue; }
                if (qscan + cbs < n && s[qscan + cbs] != '\r' && s[qscan + cbs] != '\n') {
                    qscan += cbs + 1u;
                } else {
                    qscan += cbs;
                }
                continue;
            }
            if (line_quote != '\0' && s[qscan] == line_quote) {
                std::size_t qr = 1u;
                while (qscan + qr < n && s[qscan + qr] == line_quote) ++qr;
                qscan += qr;
                continue;
            }
        } else {
            if (s[qscan] == '\\' && qscan + 1u < n &&
                (s[qscan + 1u] == '\\' || s[qscan + 1u] == first_q)) {
                qscan += 2u;
                continue;
            }
            if (s[qscan] == first_q) {
                return true;
            }
        }
        ++qscan;
    }
    return false;
}

std::size_t match_esc_quote_unit_at(const char* s, std::size_t n, std::size_t pos,
                                    std::size_t min_bs, bool exact_bs, char esc_q,
                                    std::size_t q_mult, std::size_t tail_bs,
                                    std::size_t tail_count, bool* out_extra_quotes) noexcept {
    (void)exact_bs;
    if (out_extra_quotes) *out_extra_quotes = false;
    if (pos >= n || s[pos] != '\\') return 0u;
    std::size_t bs = 0u;
    while (pos + bs < n && bs <= min_bs && s[pos + bs] == '\\') ++bs;
    if (bs == 0u || bs != min_bs) return 0u;
    if (pos + bs >= n || s[pos + bs] != esc_q) return 0u;
    std::size_t q = 0u;
    while (pos + bs + q < n && q <= q_mult && s[pos + bs + q] == esc_q) ++q;
    if (q < q_mult) return 0u;
    std::size_t cur = pos + bs + q_mult;
    if (q > q_mult) {
        if (tail_count > 0u) return 0u;
        if (out_extra_quotes) *out_extra_quotes = true;
        return cur;
    }
    for (std::size_t t = 0u; t < tail_count; ++t) {
        if (cur >= n || s[cur] != '\\') return 0u;
        std::size_t tb = 0u;
        while (cur + tb < n && tb <= tail_bs && s[cur + tb] == '\\') ++tb;
        if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) return 0u;
        std::size_t tq = 0u;
        while (cur + tb + tq < n && tq <= q_mult && s[cur + tb + tq] == esc_q) ++tq;
        if (tq < q_mult) return 0u;
        cur += tb + q_mult;
        if (tq > q_mult) {
            if (t + 1u < tail_count) return 0u;
            if (out_extra_quotes) *out_extra_quotes = true;
            return cur;
        }
    }
    return cur;
}

struct EscQuoteSpec {
    std::size_t bs_run;
    char esc_q;
    std::size_t q_mult;
    std::size_t tail_bs;
    std::size_t tail_count;
    std::size_t unit_count;
    std::size_t last_unit_start;
    std::size_t after_open;
};

bool is_after_delim_json_key_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept;

bool is_escaped_ws_sensitive_bounded_at(const char* s, std::size_t n, std::size_t pos) noexcept {
    if (pos >= n || s[pos] != '\\') return false;
    std::size_t k = pos;
    bool saw_esc = false;
    std::size_t steps = 0u;
    while (k < n && steps < 16u) {
        if (s[k] == '\\') {
            const std::size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = true;
                ++steps;
                continue;
            }
            break;
        }
        if (saw_esc && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
            ++steps;
            continue;
        }
        break;
    }
    return saw_esc && k < n && is_restart_sensitive_field_at_impl(s, n, k, false);
}

bool is_kv_assignment_bounded_at(const char* s, std::size_t n, std::size_t pos, char line_quote) noexcept {
    std::size_t k = pos;
    std::size_t klen = 0u;
    while (k < n && klen < 64u &&
           (std::isalnum(static_cast<unsigned char>(s[k])) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
        ++klen;
    }
    if (k == pos || k >= n || s[k] != '=') return false;
    const std::size_t v = k + 1u;
    if (v >= n || s[v] == '=' || std::isspace(static_cast<unsigned char>(s[v])) ||
        is_phi_stop_delim(s[v]) || match_escaped_ws_unit(s, n, v) > 0u) {
        return false;
    }
    std::size_t p = v;
    bool saw_quote = false;
    char first_q = '\0';
    std::size_t first_bs = 0u;
    std::size_t p_steps = 0u;
    while (p < n && p_steps < 16u) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = true;
            ++p;
            ++p_steps;
            continue;
        }
        if (s[p] == '\\') {
            std::size_t bs = 0u;
            while (p + bs < n && bs <= 1024u && s[p + bs] == '\\') ++bs;
            if (bs <= 1024u && p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = true;
                p += bs + 1u;
                ++p_steps;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        std::size_t u = v;
        std::size_t u_steps = 0u;
        while (u < n && u_steps < 16u &&
               (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) {
            ++u;
            ++u_steps;
        }
        if (u > v) {
            bool at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                std::size_t qbs = 0u;
                while (u + qbs < n && qbs <= 1024u && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && qbs <= 1024u && u + qbs < n &&
                    (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = true;
                }
            }
            if (at_quote_end || u >= n || std::isspace(static_cast<unsigned char>(s[u])) ||
                is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at_impl(s, n, u, false)) {
                return false;
            }
        }
        return true;
    }
    if (p >= n || std::isspace(static_cast<unsigned char>(s[p])) ||
        is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at_impl(s, n, p, false) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return false;
    }
    std::size_t qscan = p;
    std::size_t qsteps = 0u;
    while (qscan < n && qsteps < 128u && s[qscan] != '\r' && s[qscan] != '\n') {
        ++qsteps;
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_bounded_at(s, n, qscan) ||
            is_restart_sensitive_field_at_impl(s, n, qscan, false)) {
            return false;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return false;
            }
            if (s[qscan] == '\\') {
                std::size_t cbs = 0u;
                while (qscan + cbs < n && cbs <= 1024u && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return true;
                }
                if ((cbs % 2u) == 0u) { qscan += cbs; continue; }
                if (qscan + cbs < n && s[qscan + cbs] != '\r' && s[qscan + cbs] != '\n') {
                    qscan += cbs + 1u;
                } else {
                    qscan += cbs;
                }
                continue;
            }
            if (line_quote != '\0' && s[qscan] == line_quote) {
                std::size_t qr = 1u;
                while (qscan + qr < n && qr < 17u && s[qscan + qr] == line_quote) ++qr;
                qscan += qr;
                continue;
            }
        } else {
            if (s[qscan] == '\\' && qscan + 1u < n &&
                (s[qscan + 1u] == '\\' || s[qscan + 1u] == first_q)) {
                qscan += 2u;
                continue;
            }
            if (s[qscan] == first_q) {
                return true;
            }
        }
        ++qscan;
    }
    return false;
}

bool is_esc_tail_close_at(const char* s, std::size_t n, std::size_t pos, char line_quote) noexcept {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return true;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return true;
    if (s[pos] == ' ' || s[pos] == '\t') return false;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key_impl(s, n, pos + 1u, false)) {
            return true;
        }
        std::size_t np = pos + 1u;
        std::size_t ws = 0u;
        while (np < n && ws < 16u && (s[np] == ' ' || s[np] == '\t')) {
            ++np;
            ++ws;
        }
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at_impl(s, n, np, false) ||
               is_kv_assignment_bounded_at(s, n, np, line_quote);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}

bool parse_esc_quote_open_at_impl(const char* s, std::size_t n, std::size_t i, char line_quote,
                                  bool allow_apostrophe_after_letter,
                                  std::size_t max_units, std::size_t* out_skip_until,
                                  bool allow_tail, EscQuoteSpec& out) noexcept {
    if (i >= n || s[i] != '\\') return false;
    std::size_t bs_run = 0u;
    while (i + bs_run < n && s[i + bs_run] == '\\') {
        ++bs_run;
        if (max_units > 0u && !out_skip_until && bs_run > 1024u) return false;
    }
    if (i + bs_run >= n || (s[i + bs_run] != '"' && s[i + bs_run] != '\'')) {
        return false;
    }
    if (max_units > 0u && bs_run > 1024u) {
        if (out_skip_until && i + bs_run > *out_skip_until) {
            *out_skip_until = i + bs_run;
        }
        return false;
    }
    const char esc_q = s[i + bs_run];
    const bool even_single_q =
        ((bs_run % 2u) == 0u && bs_run >= 2u && esc_q == '\'' && line_quote != '\'');
    if ((bs_run % 2u) != 1u && !even_single_q) {
        return false;
    }
    if (!allow_apostrophe_after_letter && esc_q == '\'' && is_preceded_by_phi_letter(s, i)) {
        return false;
    }
    std::size_t q_mult = 0u;
    while (i + bs_run + q_mult < n && s[i + bs_run + q_mult] == esc_q) {
        ++q_mult;
        if (max_units > 0u && !out_skip_until && q_mult > 16u) return false;
    }
    if (max_units > 0u && q_mult > 16u) {
        if (out_skip_until && i + bs_run + q_mult > 16u &&
            i + bs_run + q_mult - 16u > *out_skip_until) {
            *out_skip_until = i + bs_run + q_mult - 16u;
        }
        return false;
    }
    std::size_t tail_bs = 0u;
    std::size_t tail_count = 0u;
    std::size_t p = i + bs_run + q_mult;
    if (allow_tail && bs_run > 1u && p < n && s[p] == '\\') {
        std::size_t tb = 0u;
        while (p + tb < n && tb < bs_run && s[p + tb] == '\\') ++tb;
        if ((tb % 2u) == (bs_run % 2u) && tb < bs_run && p + tb < n && s[p + tb] == esc_q) {
            std::size_t tq = 0u;
            while (p + tb + tq < n && tq <= q_mult && s[p + tb + tq] == esc_q) ++tq;
            if (tq >= q_mult) {
                std::size_t cand_end = p;
                std::size_t cand_cnt = 0u;
                while (cand_end < n && s[cand_end] == '\\') {
                    std::size_t cb = 0u;
                    while (cand_end + cb < n && cb <= tb && s[cand_end + cb] == '\\') ++cb;
                    if (cb != tb || cand_end + cb >= n || s[cand_end + cb] != esc_q) break;
                    std::size_t cq = 0u;
                    while (cand_end + cb + cq < n && cq <= q_mult && s[cand_end + cb + cq] == esc_q) ++cq;
                    if (cq < q_mult) break;
                    cand_end += cb + q_mult;
                    ++cand_cnt;
                    if (max_units > 0u && cand_cnt > max_units) {
                        if (out_skip_until && cand_end > *out_skip_until) {
                            *out_skip_until = cand_end;
                        }
                        return false;
                    }
                    if (cq > q_mult) break;
                }
                if (cand_cnt > 0u && cand_end < n &&
                    !is_esc_tail_close_at(s, n, cand_end, line_quote)) {
                    tail_bs = tb;
                    tail_count = cand_cnt;
                    p = cand_end;
                }
            }
        }
    }
    std::size_t ring[16]{};
    const std::size_t ring_cap = (max_units > 0u && max_units <= 16u) ? max_units : 16u;
    ring[0] = i;
    std::size_t unit_count = 1u;
    std::size_t last_unit_start = i;
    for (;;) {
        bool extra_q = false;
        const std::size_t next_p = match_esc_quote_unit_at(
            s, n, p, bs_run, true, esc_q, q_mult, tail_bs, tail_count, &extra_q);
        if (next_p == 0u) break;
        if (max_units > 0u) {
            ring[unit_count % ring_cap] = p;
        }
        last_unit_start = p;
        p = next_p;
        ++unit_count;
        if (max_units > 0u && unit_count > max_units && !out_skip_until) {
            return false;
        }
        if (extra_q) break;
    }
    if (max_units > 0u && unit_count > max_units) {
        if (out_skip_until) {
            const std::size_t keep_pos = ring[unit_count % ring_cap];
            if (keep_pos > *out_skip_until) *out_skip_until = keep_pos;
        }
        return false;
    }
    out.bs_run = bs_run;
    out.esc_q = esc_q;
    out.q_mult = q_mult;
    out.tail_bs = tail_bs;
    out.tail_count = tail_count;
    out.unit_count = unit_count;
    out.last_unit_start = last_unit_start;
    out.after_open = p;
    return true;
}

bool parse_esc_quote_open_at_bounded(const char* s, std::size_t n, std::size_t i, char line_quote,
                                     bool allow_apostrophe_after_letter,
                                     std::size_t max_units, std::size_t* out_skip_until,
                                     EscQuoteSpec& out) noexcept {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, max_units, out_skip_until, true, out);
}

bool parse_esc_quote_open_at(const char* s, std::size_t n, std::size_t i, char line_quote,
                             bool allow_apostrophe_after_letter, EscQuoteSpec& out) noexcept {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, 0u, nullptr, true, out);
}

std::size_t skip_esc_ws_bounded(const char* s, std::size_t n, std::size_t pos) noexcept {
    while (pos < n) {
        if (s[pos] == ' ' || s[pos] == '\t') {
            ++pos;
            continue;
        }
        if (s[pos] == '\\') {
            const std::size_t wstep = match_escaped_ws_unit(s, n, pos);
            if (wstep > 0u) {
                pos += wstep;
                continue;
            }
        }
        break;
    }
    return pos;
}

bool is_esc_container_close_after(const char* s, std::size_t n, std::size_t pos) noexcept {
    const std::size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return false;
    if (s[p] == ':' || s[p] == '}' || s[p] == ']') return true;
    if (s[p] == ',') {
        const std::size_t q = skip_esc_ws_bounded(s, n, p + 1u);
        if (q >= n) return false;
        const char ch = s[q];
        return ch == '\\' || ch == '"' || ch == '\'' || ch == '{' || ch == '[' ||
               ch == '-' || (ch >= '0' && ch <= '9') || ch == 't' || ch == 'f' || ch == 'n';
    }
    return false;
}

bool is_after_delim_json_key(const char* s, std::size_t n, std::size_t pos) noexcept;

std::size_t skip_esc_closing_brackets_and_ws(const char* s, std::size_t n, std::size_t pos) noexcept {
    std::size_t steps = 0u;
    std::size_t p = skip_esc_ws_bounded(s, n, pos);
    while (p < n && steps < 64u && (s[p] == '}' || s[p] == ']')) {
        ++p;
        ++steps;
        p = skip_esc_ws_bounded(s, n, p);
    }
    return p;
}

bool is_esc_json_close_after(const char* s, std::size_t n, std::size_t pos, char line_quote) noexcept {
    std::size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return false;
    if (s[p] == ',') {
        return is_after_delim_json_key(s, n, p + 1u);
    }
    if (s[p] == '}' || s[p] == ']') {
        p = skip_esc_closing_brackets_and_ws(s, n, p);
        if (p < n && s[p] == '\\') {
            EscQuoteSpec ks{};
            if (parse_esc_quote_open_at_bounded(s, n, p, '\0', true, 16u, nullptr, ks)) {
                const std::size_t ap = skip_esc_closing_brackets_and_ws(s, n, ks.after_open);
                if (ap >= n || s[ap] == '\r' || s[ap] == '\n' ||
                    is_closing_line_quote_at(s, n, ap, line_quote) ||
                    (s[ap] == ',' && is_after_delim_json_key(s, n, ap + 1u))) {
                    return true;
                }
            }
        }
        if (p >= n || s[p] == '\r' || s[p] == '\n' ||
            is_closing_line_quote_at(s, n, p, line_quote)) {
            return true;
        }
        if (s[p] == ',') {
            return is_after_delim_json_key(s, n, p + 1u);
        }
    }
    return false;
}

bool skip_esc_quote_nonclose_backslash_run(const char* s, std::size_t n, std::size_t pos,
                                          std::size_t bs_run, char esc_q, std::size_t q_mult,
                                          std::size_t tail_bs, std::size_t tail_count,
                                          std::size_t unit_count, char line_quote,
                                          bool in_container, std::size_t& out_next) noexcept {
    std::size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    const bool has_next = (pos + cbs < n);
    if ((cbs % 2u) == (bs_run % 2u) && cbs < bs_run && has_next && s[pos + cbs] == esc_q) {
        out_next = pos;
        return true;
    }
    if (cbs > bs_run && (cbs % 2u) == (bs_run % 2u) && has_next && s[pos + cbs] == esc_q) {
        std::size_t eq = 0u;
        while (pos + cbs + eq < n && s[pos + cbs + eq] == esc_q) ++eq;
        if (eq >= q_mult) {
            std::size_t cur = pos + cbs + q_mult;
            std::size_t matched_tail = 0u;
            if (eq == q_mult && tail_count > 0u) {
                for (std::size_t t = 0u; t < tail_count; ++t) {
                    if (cur >= n || s[cur] != '\\') break;
                    std::size_t tb = 0u;
                    while (cur + tb < n && s[cur + tb] == '\\') ++tb;
                    if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) break;
                    std::size_t tq = 0u;
                    while (cur + tb + tq < n && s[cur + tb + tq] == esc_q) ++tq;
                    if (tq < q_mult) break;
                    cur += tb + q_mult;
                    if (tq == q_mult) ++matched_tail;
                    if (tq > q_mult) break;
                }
            }
            const std::size_t close_mod = ((bs_run % 2u) == 1u) ? (2u * (bs_run + 1u)) : (4u * bs_run);
            if (eq == q_mult && matched_tail == tail_count &&
                ((cbs - bs_run) % close_mod) == 0u) {
                std::size_t close_units = 1u;
                std::size_t after_units = cur;
                while (close_units < unit_count) {
                    bool nx_extra = false;
                    const std::size_t nx = match_esc_quote_unit_at(
                        s, n, after_units, bs_run, true, esc_q, q_mult,
                        tail_bs, tail_count, &nx_extra);
                    if (nx == 0u || nx_extra) break;
                    after_units = nx;
                    ++close_units;
                }
                if (close_units == unit_count &&
                    (is_esc_strict_outer_close_boundary(s, n, after_units, line_quote) ||
                     is_esc_json_close_after(s, n, after_units, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, after_units)))) {
                    out_next = after_units;
                    return true;
                }
                if (unit_count > 1u && (unit_count % 2u) == 1u && close_units == 1u &&
                    (is_esc_strict_outer_close_boundary(s, n, cur, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, cur)))) {
                    out_next = cur;
                    return true;
                }
            }
            out_next = cur;
            return false;
        }
    }
    if ((cbs % 2u) == 0u) {
        out_next = pos + cbs;
        return false;
    }
    if (has_next && s[pos + cbs] != '\r' && s[pos + cbs] != '\n') {
        out_next = pos + cbs + 1u;
    } else {
        out_next = pos + cbs;
    }
    return false;
}

bool is_esc_plain_close_after(const char* s, std::size_t n, std::size_t pos,
                              char line_quote) noexcept {
    if (is_esc_strict_outer_close_boundary(s, n, pos, line_quote)) return true;
    if (line_quote != '\0' && pos < n && s[pos] == '\\') {
        std::size_t bs = 0u;
        while (pos + bs < n && s[pos + bs] == '\\') ++bs;
        if ((bs % 2u) == 1u && pos + bs < n && s[pos + bs] == line_quote) {
            std::size_t q = 0u;
            while (pos + bs + q < n && s[pos + bs + q] == line_quote) ++q;
            if (is_esc_strict_outer_close_boundary(s, n, pos + bs + q, line_quote)) {
                return true;
            }
        }
    }
    return false;
}

std::size_t skip_plain_quote_backslash_run(const char* s, std::size_t n, std::size_t pos,
                                         char active_q, std::size_t run, char line_quote) noexcept {
    std::size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    if ((cbs % 2u) == 0u) {
        if (cbs >= 2u && line_quote != '\0' && active_q != line_quote &&
            pos + cbs < n && s[pos + cbs] == active_q) {
            std::size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            const std::size_t step = (run > 1u && eq >= run) ? run : 1u;
            if ((line_quote == '\'' && (cbs % 4u) != 0u) ||
                !is_esc_plain_close_after(s, n, pos + cbs + step, line_quote)) {
                return pos + cbs + step;
            }
        }
        return pos + cbs;
    }
    if (pos + cbs < n) {
        if (run > 1u && s[pos + cbs] == active_q) {
            std::size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            if (eq >= run) return pos + cbs + run;
        }
        if (line_quote != '\0' && line_quote != active_q && s[pos + cbs] == line_quote) {
            std::size_t lq = 0u;
            while (pos + cbs + lq < n && s[pos + cbs + lq] == line_quote) ++lq;
            if ((lq % 2u) == 0u) return pos + cbs + lq;
            if (lq > 1u) return pos + cbs + lq - 1u;
        }
        if (s[pos + cbs] != '\r' && s[pos + cbs] != '\n') {
            return pos + cbs + 1u;
        }
    }
    return pos + cbs;
}

std::size_t consume_json_key_ident_chars(const char* s, std::size_t n, std::size_t pos,
                                         std::size_t& klen) noexcept {
    while (pos < n && klen < 64u) {
        if (std::isalnum(static_cast<unsigned char>(s[pos])) ||
            s[pos] == '_' || s[pos] == '-' || s[pos] == '.') {
            ++pos;
            ++klen;
            continue;
        }
        if (s[pos] == '\\') {
            std::size_t cbs = 0u;
            while (pos + cbs < n && cbs <= 1024u && s[pos + cbs] == '\\') ++cbs;
            if (cbs >= 1u && cbs <= 1024u && pos + cbs + 5u <= n &&
                (s[pos + cbs] == 'u' || s[pos + cbs] == 'U')) {
                unsigned cp = 0u;
                bool hex_ok = true;
                for (std::size_t h = 0u; h < 4u; ++h) {
                    const char hc = s[pos + cbs + 1u + h];
                    unsigned nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = static_cast<unsigned>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + static_cast<unsigned>(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + static_cast<unsigned>(hc - 'A');
                    else { hex_ok = false; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu &&
                    (std::isalnum(static_cast<int>(cp)) || cp == '_' || cp == '-' || cp == '.')) {
                    pos += cbs + 5u;
                    ++klen;
                    continue;
                }
            }
        }
        break;
    }
    return pos;
}

bool is_after_delim_json_key_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept {
    pos = skip_esc_ws_bounded(s, n, pos);
    if (pos >= n) return false;
    if (s[pos] == '"' || s[pos] == '\'') {
        const char q = s[pos];
        std::size_t q_mult = 0u;
        while (pos + q_mult < n && q_mult < 16u && s[pos + q_mult] == q) ++q_mult;
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == q) return false;
        std::size_t k = pos + q_mult;
        std::size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, klen);
        if (klen == 0u || k + q_mult > n) return false;
        for (std::size_t u = 0u; u < q_mult; ++u) {
            if (s[k + u] != q) return false;
        }
        k += q_mult;
        if (k < n && s[k] == q) return false;
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    if (s[pos] == '\\') {
        EscQuoteSpec ks{};
        if (!parse_esc_quote_open_at_impl(s, n, pos, '\0', true, 16u, nullptr, allow_tail, ks)) return false;
        std::size_t k = ks.after_open;
        std::size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, klen);
        if (klen == 0u) return false;
        for (std::size_t u = 0u; u < ks.unit_count; ++u) {
            bool extra = false;
            const std::size_t nx = match_esc_quote_unit_at(
                s, n, k, ks.bs_run, true, ks.esc_q, ks.q_mult, ks.tail_bs, ks.tail_count, &extra);
            if (nx == 0u || extra) return false;
            k = nx;
        }
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    return false;
}

bool is_after_delim_json_key(const char* s, std::size_t n, std::size_t pos) noexcept {
    return is_after_delim_json_key_impl(s, n, pos, true);
}

struct StructuredJsonKey {
    std::size_t bs_run;
    char quote;
    std::size_t q_mult;
    std::size_t tail_bs;
    std::size_t tail_count;
    std::size_t unit_count;
    std::size_t after_colon;
    const char* tag;
    bool is_ssn;
};

bool match_json_sensitive_key_name(const char* s, std::size_t n, std::size_t kpos,
                                  std::size_t& out_end, const char*& out_tag, bool& out_is_ssn) noexcept {
    char decoded[14]{};
    std::size_t dec_len = 0u;
    std::size_t p = kpos;
    while (dec_len < 13u && p < n) {
        if (s[p] == '\\') {
            std::size_t cbs = 0u;
            while (p + cbs < n && cbs <= 1024u && s[p + cbs] == '\\') ++cbs;
            if (cbs == 0u || cbs > 1024u) break;
            if (p + cbs + 4u < n && (s[p + cbs] == 'u' || s[p + cbs] == 'U')) {
                uint32_t cp = 0u;
                bool hex_ok = true;
                for (std::size_t h = 0u; h < 4u; ++h) {
                    const char hc = s[p + cbs + 1u + h];
                    uint32_t nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = static_cast<uint32_t>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + static_cast<uint32_t>(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + static_cast<uint32_t>(hc - 'A');
                    else { hex_ok = false; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu &&
                    (std::isalpha(static_cast<unsigned char>(cp)) != 0 || cp == '_')) {
                    decoded[dec_len++] = static_cast<char>(std::tolower(static_cast<unsigned char>(cp)));
                    p += cbs + 5u;
                    continue;
                }
            }
            break;
        }
        if (std::isalpha(static_cast<unsigned char>(s[p])) != 0 || s[p] == '_') {
            decoded[dec_len++] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[p])));
            ++p;
            continue;
        }
        break;
    }
    const char* tag = nullptr;
    bool is_ssn = false;
    if (dec_len == 12u && std::memcmp(decoded, "patient_name", 12u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 11u && std::memcmp(decoded, "patientname", 11u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && std::memcmp(decoded, "phi", 3u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && std::memcmp(decoded, "ssn", 3u) == 0) {
        tag = "[REDACTED_SSN]";
        is_ssn = true;
    } else if (dec_len == 3u && std::memcmp(decoded, "rrn", 3u) == 0) {
        tag = "[REDACTED_RRN]";
    } else {
        return false;
    }
    out_end = p;
    out_tag = tag;
    out_is_ssn = is_ssn;
    return true;
}

bool match_structured_json_sensitive_key_impl(const char* s, std::size_t n, std::size_t pos,
                                              char line_quote, bool allow_tail,
                                              StructuredJsonKey* out,
                                              std::size_t* esc_key_skip_end,
                                              std::size_t* plain_key_skip_end) noexcept {
    if (pos >= n) return false;
    std::size_t bs_run = 0u;
    char quote = '\0';
    std::size_t q_mult = 0u;
    std::size_t tail_bs = 0u;
    std::size_t tail_count = 0u;
    std::size_t unit_count = 1u;
    std::size_t kpos = 0u;
    if (s[pos] == '\\') {
        if (esc_key_skip_end && pos < *esc_key_skip_end) return false;
        if (pos > 0u && s[pos - 1u] == '\\') return false;
        EscQuoteSpec spec{};
        if (!parse_esc_quote_open_at_impl(
                s, n, pos, line_quote, true, 16u, esc_key_skip_end, allow_tail, spec)) {
            return false;
        }
        if (spec.bs_run > 1024u || spec.q_mult > 16u) return false;
        bs_run = spec.bs_run;
        quote = spec.esc_q;
        q_mult = spec.q_mult;
        tail_bs = spec.tail_bs;
        tail_count = spec.tail_count;
        unit_count = spec.unit_count;
        kpos = spec.after_open;
    } else if (s[pos] == '"' || s[pos] == '\'') {
        if (plain_key_skip_end && pos < *plain_key_skip_end) return false;
        if (pos > 0u &&
            (s[pos - 1u] == '\\' || std::isalnum(static_cast<unsigned char>(s[pos - 1u])) ||
             s[pos - 1u] == '_')) {
            return false;
        }
        quote = s[pos];
        while (pos + q_mult < n && q_mult < 17u && s[pos + q_mult] == quote) ++q_mult;
        if (q_mult > 16u) {
            if (plain_key_skip_end) {
                std::size_t qend = pos + q_mult;
                while (qend < n && s[qend] == quote) ++qend;
                if (qend > 16u && qend - 16u > *plain_key_skip_end) {
                    *plain_key_skip_end = qend - 16u;
                }
            }
            return false;
        }
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == quote) return false;
        kpos = pos + q_mult;
    } else {
        return false;
    }
    const char* tag = nullptr;
    std::size_t key_end = 0u;
    bool is_ssn = false;
    if (!match_json_sensitive_key_name(s, n, kpos, key_end, tag, is_ssn)) {
        return false;
    }
    kpos = key_end;
    if (bs_run == 0u) {
        if (kpos + q_mult > n) return false;
        for (std::size_t u = 0u; u < q_mult; ++u) {
            if (s[kpos + u] != quote) return false;
        }
        kpos += q_mult;
        if (kpos < n && s[kpos] == quote) return false;
    } else {
        for (std::size_t u = 0u; u < unit_count; ++u) {
            bool extra = false;
            const std::size_t nx = match_esc_quote_unit_at(
                s, n, kpos, bs_run, true, quote, q_mult, tail_bs, tail_count, &extra);
            if (nx == 0u || extra) return false;
            kpos = nx;
        }
    }
    while (kpos < n) {
        if (s[kpos] == ' ' || s[kpos] == '\t' || s[kpos] == '\r' || s[kpos] == '\n') {
            ++kpos;
            continue;
        }
        if (bs_run > 0u && s[kpos] == '\\') {
            const std::size_t wstep = match_escaped_ws_unit(s, n, kpos);
            if (wstep > 0u) {
                kpos += wstep;
                continue;
            }
        }
        break;
    }
    if (kpos >= n || s[kpos] != ':') return false;
    if (out) {
        out->bs_run = bs_run;
        out->quote = quote;
        out->q_mult = q_mult;
        out->tail_bs = tail_bs;
        out->tail_count = tail_count;
        out->unit_count = unit_count;
        out->after_colon = kpos + 1u;
        out->tag = tag;
        out->is_ssn = is_ssn;
    }
    return true;
}

bool match_structured_json_sensitive_key(const char* s, std::size_t n, std::size_t pos,
                                         char line_quote, StructuredJsonKey* out,
                                         std::size_t* esc_key_skip_end,
                                         std::size_t* plain_key_skip_end) noexcept {
    return match_structured_json_sensitive_key_impl(
        s, n, pos, line_quote, true, out, esc_key_skip_end, plain_key_skip_end);
}

bool has_structured_json_sensitive_key_at_impl(const char* s, std::size_t n, std::size_t pos, bool allow_tail) noexcept {
    return match_structured_json_sensitive_key_impl(s, n, pos, '\0', allow_tail, nullptr, nullptr, nullptr);
}

bool is_token_quote_close_at(const char* s, std::size_t n, std::size_t pos, char line_quote,
                             std::size_t* esc_checked_end) noexcept {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return true;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return true;
    if (s[pos] == ' ' || s[pos] == '\t') return false;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key(s, n, pos + 1u)) return true;
        std::size_t np = pos + 1u;
        while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at(s, n, np) ||
               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}

std::size_t consume_token_value(const char* s, std::size_t n, std::size_t i,
                                char line_quote, bool allow_spaced_ssn,
                                std::size_t* esc_checked_end) noexcept {
    const std::size_t start = i;
    bool saw_esc_ws = false;
    bool saw_esc_non_tab = false;
    while (i < n) {
        if (s[i] == ' ' || s[i] == '\t') {
            ++i;
            continue;
        }
        if (s[i] == '\\') {
            if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end)) return start;
            const std::size_t wstep = match_escaped_ws_unit(s, n, i);
            if (wstep > 0u) {
                if (match_escaped_htab_unit(s, n, i) == 0u) saw_esc_non_tab = true;
                saw_esc_ws = true;
                i += wstep;
                continue;
            }
        }
        break;
    }
    if (i >= n || is_phi_stop_delim(s[i]) ||
        (saw_esc_ws && is_closing_line_quote_at(s, n, i, line_quote))) {
        return start;
    }
    if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end) ||
        is_restart_sensitive_field_at(s, n, i)) {
        return start;
    }
    if (saw_esc_non_tab && is_kv_assignment_at(s, n, i, line_quote, esc_checked_end)) {
        return start;
    }
    if (allow_spaced_ssn) {
        const std::size_t ssn_len = match_spaced_ssn_at(s, n, i);
        if (ssn_len > 0u) return i + ssn_len;
    }
    EscQuoteSpec esc{};
    if (parse_esc_quote_open_at(s, n, i, line_quote, true, esc)) {
        const std::size_t bs_run = esc.bs_run;
        const char esc_q = esc.esc_q;
        const std::size_t q_mult = esc.q_mult;
        const std::size_t tail_bs = esc.tail_bs;
        const std::size_t tail_count = esc.tail_count;
        const std::size_t unit_count = esc.unit_count;
        const std::size_t last_unit_start = esc.last_unit_start;
        const std::size_t after_open = esc.after_open;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
        }
        if (s[after_open] == ' ' || s[after_open] == '\t') {
            std::size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
            }
        }
        const bool balanced_sp =
            ((unit_count % 2u) == 0u && tail_count == 0u &&
             (s[after_open] == ' ' || s[after_open] == '\t'));
        std::size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                std::size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (s[j] == '\\') {
                bool extra_q = false;
                const std::size_t first_end = match_esc_quote_unit_at(
                    s, n, j, bs_run, false, esc_q, q_mult, tail_bs, tail_count, &extra_q);
                if (first_end > 0u) {
                    std::size_t c_end = first_end;
                    std::size_t last_close_start = j;
                    std::size_t close_units = 1u;
                    if (!extra_q) {
                        for (;;) {
                            bool nx_extra = false;
                            const std::size_t next_end = match_esc_quote_unit_at(
                                s, n, c_end, bs_run, false, esc_q, q_mult,
                                tail_bs, tail_count, &nx_extra);
                            if (next_end == 0u) break;
                            last_close_start = c_end;
                            c_end = next_end;
                            ++close_units;
                            if (nx_extra) break;
                        }
                    }
                    if (close_units >= unit_count) {
                        if ((unit_count % 2u) == 1u) {
                            if ((close_units % 2u) == 0u) {
                                if (is_esc_strict_outer_close_boundary(s, n, c_end, line_quote)) {
                                    return last_close_start;
                                }
                                j = c_end;
                                continue;
                            }
                            return c_end;
                        }
                        if ((close_units % 2u) == 1u) {
                            if (is_esc_outer_close_boundary(s, n, c_end, line_quote)) {
                                return last_close_start;
                            }
                            j = c_end;
                            continue;
                        }
                        if ((close_units % (2u * unit_count)) == 0u) {
                            j = c_end;
                            continue;
                        }
                        if (c_end >= n || std::isspace(static_cast<unsigned char>(s[c_end])) ||
                            is_esc_outer_close_boundary(s, n, c_end, line_quote)) {
                            return c_end;
                        }
                        j = c_end;
                        continue;
                    }
                    if (((unit_count > 1u && (unit_count % 2u) == 1u && close_units == 1u) ||
                         (unit_count > 2u && (unit_count % 4u) == 2u && close_units == 2u)) &&
                        is_esc_strict_outer_close_boundary(s, n, c_end, line_quote)) {
                        return c_end;
                    }
                    j = c_end;
                    continue;
                }
                std::size_t next_j = j;
                if (skip_esc_quote_nonclose_backslash_run(
                        s, n, j, bs_run, esc_q, q_mult, tail_bs, tail_count,
                        unit_count, line_quote, false, next_j)) {
                    return next_j;
                }
                j = next_j;
                continue;
            }
            if (line_quote != '\0' && s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                std::size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const std::size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || std::isspace(static_cast<unsigned char>(s[after])) ||
                     is_phi_stop_delim(s[after]))) {
                    return j + qrun - 1u;
                }
                if ((qrun % 2u) == 0u &&
                    (after >= n || s[after] == '\r' || s[after] == '\n' ||
                     is_phi_stop_delim(s[after]))) {
                    return after;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    if ((s[i] == '"' || s[i] == '\'') && s[i] != line_quote) {
        const char q = s[i];
        std::size_t run = 1u;
        while (i + run < n && s[i + run] == q) ++run;
        const std::size_t after_open = i + run;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return after_open;
        }
        if ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t')) {
            std::size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return after_open;
            }
        }
        const bool balanced_sp =
            ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        std::size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                std::size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (line_quote != '\0' && s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                std::size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const std::size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || std::isspace(static_cast<unsigned char>(s[after])) ||
                     is_phi_stop_delim(s[after]))) {
                    return j + qrun - 1u;
                }
                j += qrun;
                continue;
            }
            if (s[j] == '\\') {
                j = skip_plain_quote_backslash_run(s, n, j, q, run, line_quote);
                continue;
            }
            if (s[j] == q) {
                if (q == '\'' && run == 1u && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                std::size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == q) ++qrun;
                if (qrun >= run) {
                    if ((run % 2u) == 1u) {
                        if ((qrun % 2u) == 0u) {
                            if (is_esc_strict_outer_close_boundary(s, n, j + qrun, line_quote)) {
                                return j + qrun;
                            }
                            j += qrun;
                            continue;
                        }
                        return j + qrun;
                    }
                    if ((qrun % 2u) == 1u) {
                        if (is_esc_outer_close_boundary(s, n, j + qrun, line_quote)) {
                            return j + qrun - 1u;
                        }
                        j += qrun;
                        continue;
                    }
                    if ((qrun % (2u * run)) == 0u) {
                        j += qrun;
                        continue;
                    }
                    if (j + qrun >= n || std::isspace(static_cast<unsigned char>(s[j + qrun])) ||
                        is_esc_outer_close_boundary(s, n, j + qrun, line_quote)) {
                        return j + qrun;
                    }
                    j += qrun;
                    continue;
                }
                if (run > 1u && (run % 2u) == 1u && qrun == 1u &&
                    is_esc_strict_outer_close_boundary(s, n, j + 1u, line_quote)) {
                    return j + 1u;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    if (line_quote != '\0' && s[i] == line_quote) {
        std::size_t run = 1u;
        while (i + run < n && s[i + run] == line_quote) ++run;
        const std::size_t after_open = i + run;
        if ((run % 2u) == 1u) {
            if (is_token_quote_close_at(s, n, after_open, '\0', esc_checked_end)) {
                return i + run - 1u;
            }
            if (s[after_open] == ' ' || s[after_open] == '\t') {
                std::size_t next = after_open;
                while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
                if (is_token_quote_close_at(s, n, next, '\0', esc_checked_end) ||
                    is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                    is_restart_sensitive_field_at(s, n, next) ||
                    is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                    return i + run - 1u;
                }
            }
        } else {
            if (((run % 4u) == 0u && after_open < n && is_phi_stop_delim(s[after_open])) ||
                is_token_quote_close_at(s, n, after_open, '\0', esc_checked_end)) {
                return after_open;
            }
            if (s[after_open] == ' ' || s[after_open] == '\t') {
                std::size_t next = after_open;
                while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
                if (((run % 4u) == 0u && next < n && is_phi_stop_delim(s[next])) ||
                    is_token_quote_close_at(s, n, next, '\0', esc_checked_end) ||
                    is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                    is_restart_sensitive_field_at(s, n, next) ||
                    ((run % 4u) == 0u &&
                     is_kv_assignment_at(s, n, next, line_quote, esc_checked_end))) {
                    return after_open;
                }
            }
        }
        const bool balanced_sp =
            ((run % 4u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        std::size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                std::size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (s[j] == '\\') {
                j = skip_plain_quote_backslash_run(s, n, j, line_quote, run, '\0');
                continue;
            }
            if (s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                std::size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const std::size_t after = j + qrun;
                if ((run % 2u) == 0u && (qrun % (2u * run)) == 0u) {
                    j += qrun;
                    continue;
                }
                if ((run % 2u) == 1u && (qrun % 2u) == 0u &&
                    !is_esc_strict_outer_close_boundary(s, n, after, '\0')) {
                    j += qrun;
                    continue;
                }
                if (after >= n || std::isspace(static_cast<unsigned char>(s[after])) ||
                    is_phi_stop_delim(s[after])) {
                    if ((run % 2u) == 0u && (qrun % 2u) == 0u) {
                        if ((run % 4u) == 2u && run > 2u && qrun == 2u &&
                            !is_esc_strict_outer_close_boundary(s, n, after, '\0')) {
                            j += qrun;
                            continue;
                        }
                        return after;
                    }
                    return j + qrun - 1u;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) && !is_phi_stop_delim(s[i])) {
        if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end) ||
            is_restart_sensitive_field_at(s, n, i)) {
            break;
        }
        if (line_quote != '\0') {
            if (s[i] == '\\' && i + 1u < n &&
                (s[i + 1u] == '\\' || s[i + 1u] == line_quote)) {
                i += 2u;
                continue;
            }
            if (s[i] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, i)) {
                    ++i;
                    continue;
                }
                std::size_t qrun = 1u;
                while (i + qrun < n && s[i + qrun] == line_quote) ++qrun;
                const std::size_t after = i + qrun;
                if (after >= n || std::isspace(static_cast<unsigned char>(s[after])) ||
                    is_phi_stop_delim(s[after])) {
                    i += qrun - 1u;
                    break;
                }
                i += qrun;
                continue;
            }
        }
        ++i;
    }
    return i;
}

void scan_and_redact_message(const char* in, std::string* out, int64_t& redactions) {
    if (!in) return;
    const std::size_t n = std::strlen(in);
    if (out) out->reserve(n + 32);
    auto append_lit = [out](const char* lit) {
        if (out) (*out) += lit;
    };
    auto append_char = [out](char c) {
        if (out) out->push_back(c);
    };
    auto try_consume_embedded_id = [&](std::size_t next, std::size_t& io_i) -> bool {
        if (is_ssn_at(in, n, next) &&
            (next + 11 == n || !std::isalnum(static_cast<unsigned char>(in[next + 11])))) {
            append_lit(" [REDACTED_SSN]");
            ++redactions;
            io_i = next + 11;
            return true;
        }
        if (is_rrn_dash_at(in, n, next) &&
            (next + 14 == n || !std::isalnum(static_cast<unsigned char>(in[next + 14])))) {
            append_lit(" [REDACTED_RRN]");
            ++redactions;
            io_i = next + 14;
            return true;
        }
        if (is_kr_rrn13_at(in, n, next)) {
            append_lit(" [REDACTED_RRN]");
            ++redactions;
            io_i = next + 13;
            return true;
        }
        return false;
    };
    std::size_t i = 0;
    std::size_t esc_checked_end = 0u;
    std::size_t esc_key_skip_end = 0u;
    std::size_t plain_key_skip_end = 0u;
    char line_quote = '\0';
    while (i < n) {
        {
            StructuredJsonKey jk{};
            if (match_structured_json_sensitive_key(
                    in, n, i, line_quote, &jk, &esc_key_skip_end, &plain_key_skip_end)) {
                if (out) out->append(in + i, jk.after_colon - i);
                std::size_t v = jk.after_colon;
                while (v < n) {
                    if (in[v] == ' ' || in[v] == '\t' || in[v] == '\r' || in[v] == '\n') {
                        append_char(in[v]);
                        ++v;
                        continue;
                    }
                    if (jk.bs_run > 0u && in[v] == '\\') {
                        const std::size_t wstep = match_escaped_ws_unit(in, n, v);
                        if (wstep > 0u) {
                            if (out) out->append(in + v, wstep);
                            v += wstep;
                            continue;
                        }
                    }
                    break;
                }
                ++redactions;
                bool consumed_structured = false;
                std::size_t v_bs_run = jk.bs_run;
                char v_q = jk.quote;
                std::size_t v_q_mult = jk.q_mult;
                std::size_t v_tail_bs = jk.tail_bs;
                std::size_t v_tail_count = jk.tail_count;
                std::size_t v_unit_count = jk.unit_count;
                bool v_use_esc = (jk.bs_run > 0u && v < n && in[v] == '\\');
                if (!v_use_esc && jk.bs_run == 0u && v < n && in[v] == '\\') {
                    EscQuoteSpec vq_spec{};
                    if (parse_esc_quote_open_at(in, n, v, line_quote, true, vq_spec)) {
                        v_bs_run = vq_spec.bs_run;
                        v_q = vq_spec.esc_q;
                        v_q_mult = vq_spec.q_mult;
                        v_tail_bs = vq_spec.tail_bs;
                        v_tail_count = vq_spec.tail_count;
                        v_unit_count = vq_spec.unit_count;
                        if ((v_unit_count % 2u) == 0u) {
                            const std::size_t ap = skip_esc_ws_bounded(in, n, vq_spec.after_open);
                            if (ap >= n || in[ap] == '}' || in[ap] == ']' ||
                                in[ap] == '\r' || in[ap] == '\n' ||
                                is_closing_line_quote_at(in, n, ap, line_quote) ||
                                (in[ap] == ',' && is_after_delim_json_key(in, n, ap + 1u))) {
                                v_unit_count /= 2u;
                            }
                        }
                        v_use_esc = true;
                    }
                }
                if (v_use_esc) {
                    std::size_t open_end = v;
                    std::size_t matched_open = 0u;
                    for (std::size_t u = 0u; u < v_unit_count; ++u) {
                        bool extra = false;
                        const std::size_t nx = match_esc_quote_unit_at(
                            in, n, open_end, v_bs_run, true, v_q, v_q_mult,
                            v_tail_bs, v_tail_count, &extra);
                        if (nx == 0u || extra) break;
                        open_end = nx;
                        ++matched_open;
                    }
                    if (matched_open == v_unit_count) {
                        if (out) out->append(in + v, open_end - v);
                        append_lit(jk.tag);
                        std::size_t cur = open_end;
                        while (cur < n && in[cur] != '\r' && in[cur] != '\n') {
                            if (in[cur] == '\\') {
                                bool extra_q = false;
                                const std::size_t first_end = match_esc_quote_unit_at(
                                    in, n, cur, v_bs_run, false, v_q, v_q_mult,
                                    v_tail_bs, v_tail_count, &extra_q);
                                if (first_end > 0u) {
                                    std::size_t c_end = first_end;
                                    std::size_t close_units = 1u;
                                    const std::size_t emit_start = cur;
                                    if (!extra_q) {
                                        while (close_units < v_unit_count ||
                                               (v_unit_count > 1u && (close_units % (2u * v_unit_count)) != 0u)) {
                                            bool nx_extra = false;
                                            const std::size_t nx = match_esc_quote_unit_at(
                                                in, n, c_end, v_bs_run, false, v_q, v_q_mult,
                                                v_tail_bs, v_tail_count, &nx_extra);
                                            if (nx == 0u) break;
                                            c_end = nx;
                                            ++close_units;
                                            if (close_units == v_unit_count || nx_extra) {
                                                if (v_unit_count == 1u) break;
                                            }
                                        }
                                        if (v_unit_count > 1u) {
                                            for (;;) {
                                                bool nx_extra = false;
                                                const std::size_t nx = match_esc_quote_unit_at(
                                                    in, n, c_end, v_bs_run, false, v_q, v_q_mult,
                                                    v_tail_bs, v_tail_count, &nx_extra);
                                                if (nx == 0u) break;
                                                c_end = nx;
                                                ++close_units;
                                                if (nx_extra) break;
                                            }
                                        }
                                    }
                                    if (v_unit_count == 1u ||
                                        (close_units >= v_unit_count && (close_units % (2u * v_unit_count)) != 0u)) {
                                        if (out) {
                                            out->append(in + emit_start,
                                                        (v_unit_count == 1u) ? (first_end - cur)
                                                                             : (open_end - v));
                                        }
                                        cur = (v_unit_count == 1u) ? first_end : c_end;
                                        break;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                std::size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        in, n, cur, v_bs_run, v_q, v_q_mult,
                                        v_tail_bs, v_tail_count, v_unit_count, line_quote, false, next_cur)) {
                                    const std::size_t unit_span = open_end - v;
                                    if (out && next_cur >= cur + unit_span) {
                                        out->append(in + next_cur - unit_span, unit_span);
                                    }
                                    cur = next_cur;
                                    break;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (line_quote != '\0' && in[cur] == line_quote) {
                                std::size_t lq_run = 1u;
                                while (cur + lq_run < n && in[cur + lq_run] == line_quote) ++lq_run;
                                const std::size_t after = cur + lq_run;
                                const bool is_close = ((lq_run % 2u) == 1u)
                                    ? (after >= n || std::isspace(static_cast<unsigned char>(in[after])) ||
                                       is_phi_stop_delim(in[after]))
                                    : (after >= n || in[after] == '\r' || in[after] == '\n' ||
                                       is_phi_stop_delim(in[after]));
                                if (is_close) break;
                                cur = after;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = true;
                    }
                }
                if (!consumed_structured && v < n && (in[v] == '"' || in[v] == '\'')) {
                    const char vq = in[v];
                    std::size_t vrun = 0u;
                    while (v + vrun < n && in[v + vrun] == vq) ++vrun;
                    std::size_t vq_mult = 1u;
                    if (vq == jk.quote && jk.bs_run == 0u) {
                        vq_mult = jk.q_mult;
                    } else if (line_quote != '\0' && vq == line_quote) {
                        if (vrun >= 4u) {
                            vq_mult = 2u;
                        } else if (vrun == 2u) {
                            const std::size_t sp = skip_esc_ws_bounded(in, n, v + 2u);
                            if (sp < n && in[sp] != ',' && in[sp] != '}' &&
                                in[sp] != ']' && in[sp] != '\r' && in[sp] != '\n' &&
                                !is_closing_line_quote_at(in, n, sp, line_quote)) {
                                vq_mult = 2u;
                            }
                        }
                    }
                    if (vrun >= vq_mult) {
                        if (out) out->append(in + v, vq_mult);
                        append_lit(jk.tag);
                        const char inner_lq = (vq_mult == 1u && line_quote != vq) ? line_quote : '\0';
                        std::size_t cur = v + vq_mult;
                        while (cur < n && in[cur] != '\r' && in[cur] != '\n') {
                            if (in[cur] == '\\') {
                                cur = skip_plain_quote_backslash_run(in, n, cur, vq, vq_mult, inner_lq);
                                continue;
                            }
                            if (in[cur] == vq) {
                                std::size_t qrun = 0u;
                                while (cur + qrun < n && in[cur + qrun] == vq) ++qrun;
                                if (vq_mult == 1u) {
                                    append_char(in[cur]);
                                    cur += 1u;
                                    break;
                                }
                                if ((qrun % (2u * vq_mult)) == 0u) {
                                    cur += qrun;
                                    continue;
                                }
                                if (qrun >= vq_mult) {
                                    if (out) out->append(in + cur, vq_mult);
                                    cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                    break;
                                }
                                cur += qrun;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = true;
                    }
                }
                if (!consumed_structured && v < n && (in[v] == '{' || in[v] == '[')) {
                    append_lit(jk.tag);
                    std::size_t depth = 1u;
                    std::size_t cur = v + 1u;
                    std::size_t lq_scan_end = 0u;
                    bool lq_scan_boundary = false;
                    bool in_str = false;
                    char str_q = '\0';
                    while (cur < n && depth > 0u) {
                        if (in_str) {
                            if (jk.bs_run > 0u && in[cur] == '\\') {
                                std::size_t c_end = cur;
                                std::size_t close_units = 0u;
                                bool extra_q = false;
                                while (close_units < 2u * jk.unit_count) {
                                    const std::size_t nx = match_esc_quote_unit_at(
                                        in, n, c_end, jk.bs_run, true, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, &extra_q);
                                    if (nx == 0u || extra_q) break;
                                    c_end = nx;
                                    ++close_units;
                                }
                                if (close_units >= jk.unit_count) {
                                    if ((close_units % (2u * jk.unit_count)) != 0u) {
                                        std::size_t odd_end = cur;
                                        for (std::size_t u = 0u; u < jk.unit_count; ++u) {
                                            bool ex = false;
                                            odd_end = match_esc_quote_unit_at(
                                                in, n, odd_end, jk.bs_run, true, str_q, jk.q_mult,
                                                jk.tail_bs, jk.tail_count, &ex);
                                        }
                                        cur = odd_end;
                                        in_str = false;
                                        continue;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                std::size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        in, n, cur, jk.bs_run, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, jk.unit_count, line_quote, true, next_cur)) {
                                    if (next_cur == cur) {
                                        depth = 0u;
                                        break;
                                    }
                                    cur = next_cur;
                                    in_str = false;
                                    continue;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (jk.bs_run == 0u) {
                                if (in[cur] == '\\') {
                                    cur = skip_plain_quote_backslash_run(in, n, cur, str_q, jk.q_mult, '\0');
                                    continue;
                                }
                                if (in[cur] == str_q) {
                                    if (jk.q_mult == 1u) {
                                        cur += 1u;
                                        in_str = false;
                                        continue;
                                    }
                                    std::size_t qrun = 0u;
                                    while (cur + qrun < n && in[cur + qrun] == str_q) ++qrun;
                                    if ((qrun % (2u * jk.q_mult)) != 0u && qrun >= jk.q_mult) {
                                        cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                        in_str = false;
                                        continue;
                                    }
                                    cur += qrun;
                                    continue;
                                }
                            }
                            if (in[cur] == '\r' || in[cur] == '\n') break;
                            ++cur;
                            continue;
                        }
                        if (line_quote != '\0' && in[cur] == line_quote) {
                            if (cur >= lq_scan_end) {
                                lq_scan_end = cur;
                                while (lq_scan_end < n && in[lq_scan_end] == line_quote) ++lq_scan_end;
                                lq_scan_boundary =
                                    is_esc_strict_outer_close_boundary(in, n, lq_scan_end, '\0');
                            }
                            const std::size_t lq_run = lq_scan_end - cur;
                            if ((lq_run % 2u) == 1u && lq_scan_boundary) {
                                break;
                            }
                            if (jk.bs_run > 0u) {
                                cur = lq_scan_end;
                                continue;
                            }
                        }
                        if (jk.bs_run > 0u && in[cur] == '\\') {
                            std::size_t open_end = cur;
                            std::size_t matched_open = 0u;
                            bool extra_q = false;
                            for (std::size_t u = 0u; u < jk.unit_count; ++u) {
                                const std::size_t nx = match_esc_quote_unit_at(
                                    in, n, open_end, jk.bs_run, true, jk.quote, jk.q_mult,
                                    jk.tail_bs, jk.tail_count, &extra_q);
                                if (nx == 0u || extra_q) break;
                                open_end = nx;
                                ++matched_open;
                            }
                            if (matched_open == jk.unit_count) {
                                in_str = true;
                                str_q = jk.quote;
                                cur = open_end;
                                continue;
                            }
                            while (cur < n && in[cur] == '\\') ++cur;
                            continue;
                        } else if (jk.bs_run == 0u && (in[cur] == '"' || in[cur] == '\'')) {
                            const char cq = in[cur];
                            std::size_t qrun = 0u;
                            while (cur + qrun < n && qrun < jk.q_mult && in[cur + qrun] == cq) {
                                ++qrun;
                            }
                            if (qrun >= jk.q_mult) {
                                in_str = true;
                                str_q = cq;
                                cur += jk.q_mult;
                                continue;
                            }
                            cur += qrun;
                            continue;
                        }
                        if (in[cur] == '{' || in[cur] == '[') {
                            ++depth;
                        } else if (in[cur] == '}' || in[cur] == ']') {
                            --depth;
                        }
                        ++cur;
                    }
                    i = cur;
                    consumed_structured = true;
                }
                if (!consumed_structured) {
                    append_lit(jk.tag);
                    if (v >= n || in[v] == ',' || in[v] == '}' || in[v] == ']') {
                        i = v;
                    } else {
                        i = consume_token_value(in, n, v, line_quote, jk.is_ssn, &esc_checked_end);
                    }
                }
                continue;
            }
        }
        if (ci_starts_with(in + i, n - i, "phi:", 4) ||
            ci_starts_with(in + i, n - i, "patientname=", 12) ||
            ci_starts_with(in + i, n - i, "patient_name=", 13)) {
            const std::size_t prefix_len = ci_starts_with(in + i, n - i, "phi:", 4)
                ? 4u
                : (ci_starts_with(in + i, n - i, "patientname=", 12) ? 12u : 13u);
            const char outer_q = (line_quote != '\0')
                ? line_quote
                : ((i > 0u && (in[i - 1u] == '"' || in[i - 1u] == '\'')) ? in[i - 1u] : '\0');
            append_lit("[REDACTED_PHI]");
            ++redactions;
            i += prefix_len;
            std::size_t ws_pos = i;
            bool saw_esc_ws = false;
            bool saw_esc_non_tab = false;
            while (ws_pos < n) {
                if (in[ws_pos] == ' ' || in[ws_pos] == '\t') {
                    ++ws_pos;
                    continue;
                }
                if (in[ws_pos] == '\\') {
                    if (is_escaped_ws_sensitive_at(in, n, ws_pos, &esc_checked_end)) break;
                    const std::size_t wstep = match_escaped_ws_unit(in, n, ws_pos);
                    if (wstep > 0u) {
                        if (match_escaped_htab_unit(in, n, ws_pos) == 0u) saw_esc_non_tab = true;
                        saw_esc_ws = true;
                        ws_pos += wstep;
                        continue;
                    }
                }
                break;
            }
            if (saw_esc_ws) {
                bool stop_before_ws =
                    (ws_pos >= n || in[ws_pos] == '\r' || in[ws_pos] == '\n' ||
                     is_phi_stop_delim(in[ws_pos]) ||
                     is_escaped_ws_sensitive_at(in, n, ws_pos, &esc_checked_end) ||
                     is_restart_sensitive_field_at(in, n, ws_pos) ||
                     (saw_esc_non_tab && is_phi_next_field(in, n, ws_pos)));
                if (!stop_before_ws && outer_q != '\0' && in[ws_pos] == outer_q) {
                    std::size_t nrun = 1u;
                    while (ws_pos + nrun < n && in[ws_pos + nrun] == outer_q) ++nrun;
                    if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(in, n, ws_pos + nrun)) {
                        stop_before_ws = true;
                    }
                }
                if (stop_before_ws) {
                    continue;
                }
                i = ws_pos;
            }
            const std::size_t val_start = i;
            std::size_t first_non_ws = ws_pos;
            while (i < n) {
                const char ch = in[i];
                if (ch == ',' || ch == ';' || ch == '|' || ch == '\r' || ch == '\n' ||
                    is_escaped_ws_sensitive_at(in, n, i, &esc_checked_end) ||
                    is_restart_sensitive_field_at(in, n, i)) {
                    break;
                }
                if (ch == '\\') {
                    EscQuoteSpec spec{};
                    if (parse_esc_quote_open_at(in, n, i, outer_q, (i == first_non_ws), spec)) {
                        const bool is_outer_esc_open = (i == first_non_ws);
                        const bool at_esc_empty_close =
                            (spec.after_open >= n || in[spec.after_open] == '\r' ||
                             in[spec.after_open] == '\n' ||
                             is_closing_line_quote_at(in, n, spec.after_open, outer_q) ||
                             is_esc_strict_outer_close_boundary(in, n, spec.after_open, outer_q) ||
                             ((in[spec.after_open] == ',' || in[spec.after_open] == ';') &&
                              is_after_delim_json_key(in, n, spec.after_open + 1u)));
                        if (at_esc_empty_close) {
                            if ((spec.unit_count % 2u) == 1u) {
                                i = spec.last_unit_start;
                                break;
                            }
                            if (i > first_non_ws) break;
                            i = spec.after_open;
                            break;
                        }
                        i = spec.after_open;
                        const std::size_t span_start = i;
                        bool closed_outer = false;
                        while (i < n) {
                            const char qch = in[i];
                            if (qch == '\r' || qch == '\n' ||
                                is_escaped_ws_sensitive_at(in, n, i, &esc_checked_end)) {
                                break;
                            }
                            if (qch == '\\') {
                                bool extra_q = false;
                                const std::size_t first_end = match_esc_quote_unit_at(
                                    in, n, i, spec.bs_run, false, spec.esc_q, spec.q_mult,
                                    spec.tail_bs, spec.tail_count, &extra_q);
                                if (first_end > 0u) {
                                    std::size_t c_end = first_end;
                                    std::size_t last_close_start = i;
                                    std::size_t close_units = 1u;
                                    if (!extra_q) {
                                        for (;;) {
                                            bool nx_extra = false;
                                            const std::size_t next_end = match_esc_quote_unit_at(
                                                in, n, c_end, spec.bs_run, false, spec.esc_q,
                                                spec.q_mult, spec.tail_bs, spec.tail_count,
                                                &nx_extra);
                                            if (next_end == 0u) break;
                                            last_close_start = c_end;
                                            c_end = next_end;
                                            ++close_units;
                                            if (nx_extra) break;
                                        }
                                    }
                                    if (close_units >= spec.unit_count) {
                                        if ((spec.unit_count % 2u) == 1u) {
                                            if ((close_units % 2u) == 0u) {
                                                if (is_esc_strict_outer_close_boundary(in, n, c_end, outer_q)) {
                                                    i = last_close_start;
                                                    closed_outer = true;
                                                    break;
                                                }
                                                i = c_end;
                                                continue;
                                            }
                                            bool at_outer_close =
                                                is_esc_outer_close_boundary(in, n, c_end, outer_q);
                                            if (!at_outer_close && outer_q != '\0' &&
                                                c_end < n && in[c_end] == outer_q) {
                                                std::size_t qrun = 1u;
                                                while (c_end + qrun < n && in[c_end + qrun] == outer_q) ++qrun;
                                                if (is_phi_boundary_after_quote(in, n, c_end + qrun)) {
                                                    at_outer_close = true;
                                                }
                                            }
                                            i = c_end;
                                            closed_outer = is_outer_esc_open && at_outer_close;
                                            break;
                                        }
                                        if ((close_units % 2u) == 1u) {
                                            if (is_esc_outer_close_boundary(in, n, c_end, outer_q)) {
                                                i = last_close_start;
                                                closed_outer = true;
                                                break;
                                            }
                                            i = c_end;
                                            continue;
                                        }
                                        if ((close_units % (2u * spec.unit_count)) == 0u) {
                                            i = c_end;
                                            continue;
                                        }
                                        if ((close_units % spec.unit_count) != 0u) {
                                            if (is_esc_outer_close_boundary(in, n, c_end, outer_q)) {
                                                i = c_end;
                                                closed_outer = true;
                                                break;
                                            }
                                            i = c_end;
                                            continue;
                                        }
                                        if (is_esc_strict_outer_close_boundary(in, n, c_end, outer_q)) {
                                            i = c_end;
                                            closed_outer = is_outer_esc_open;
                                            break;
                                        }
                                        i = c_end;
                                        continue;
                                    }
                                    if (((spec.unit_count > 1u && (spec.unit_count % 2u) == 1u && close_units == 1u) ||
                                         (spec.unit_count > 2u && (spec.unit_count % 4u) == 2u && close_units == 2u)) &&
                                        is_esc_strict_outer_close_boundary(in, n, c_end, outer_q)) {
                                        i = c_end;
                                        closed_outer = is_outer_esc_open;
                                        break;
                                    }
                                    i = c_end;
                                    continue;
                                }
                                std::size_t next_i = i;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        in, n, i, spec.bs_run, spec.esc_q, spec.q_mult,
                                        spec.tail_bs, spec.tail_count, spec.unit_count, outer_q, false, next_i)) {
                                    i = next_i;
                                    closed_outer = true;
                                    break;
                                }
                                i = next_i;
                                continue;
                            }
                            if (outer_q != '\0' && qch == outer_q) {
                                if (qch == '\'' && is_phi_apostrophe_inner(in, n, i)) {
                                    ++i;
                                    continue;
                                }
                                std::size_t qrun = 1u;
                                while (i + qrun < n && in[i + qrun] == outer_q) ++qrun;
                                if ((qrun % 2u) == 1u &&
                                    is_phi_boundary_after_quote(in, n, i + qrun)) {
                                    i += qrun - 1u;
                                    closed_outer = true;
                                    break;
                                }
                                if ((qrun % 2u) == 0u &&
                                    is_phi_boundary_after_quote(in, n, i + qrun)) {
                                    i += qrun;
                                    closed_outer = true;
                                    break;
                                }
                                if (qrun > 1u) {
                                    i += qrun;
                                    continue;
                                }
                            }
                            if (qch == ' ' || qch == '\t' || i == span_start) {
                                std::size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                                while (next < n && (in[next] == ' ' || in[next] == '\t')) ++next;
                                if (try_consume_embedded_id(next, i)) continue;
                                if (qch == ' ' || qch == '\t') {
                                    i = next;
                                    continue;
                                }
                            }
                            ++i;
                        }
                        if (closed_outer) break;
                        continue;
                    }
                    std::size_t cbs = 0u;
                    while (i + cbs < n && in[i + cbs] == '\\') ++cbs;
                    if ((cbs % 2u) == 0u) {
                        i += cbs;
                        continue;
                    }
                    if (i + cbs < n && in[i + cbs] != '\r' && in[i + cbs] != '\n') {
                        i += cbs + 1u;
                        continue;
                    }
                    i += cbs;
                    continue;
                }
                if (ch == '"' || ch == '\'') {
                    const char q = ch;
                    if (q == '\'' && i > first_non_ws && is_phi_apostrophe_inner(in, n, i)) {
                        ++i;
                        continue;
                    }
                    if (q == '\'' && q != outer_q && i > val_start && is_preceded_by_phi_letter(in, i)) {
                        ++i;
                        continue;
                    }
                    std::size_t run = 1u;
                    while (i + run < n && in[i + run] == q) ++run;
                    bool is_csv_outer = false;
                    if (q == outer_q) {
                        const bool at_plain_empty_close = (i > first_non_ws)
                            ? is_phi_boundary_after_quote(in, n, i + run)
                            : (is_esc_strict_outer_close_boundary(in, n, i + run, outer_q) ||
                               (i + run < n && (in[i + run] == ',' || in[i + run] == ';') &&
                                (is_after_delim_json_key(in, n, i + run + 1u) ||
                                 (in[i + run] == ',' && i + run + 1u < n &&
                                  (in[i + run + 1u] == outer_q ||
                                   std::isdigit(static_cast<unsigned char>(in[i + run + 1u])) != 0)))));
                        if ((run % 2u) == 1u && at_plain_empty_close) {
                            i += run - 1u;
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(in, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                        if (run == 1u && i != first_non_ws) {
                            ++i;
                            continue;
                        }
                        if (run >= 2u && (run % 2u) == 0u) is_csv_outer = true;
                    } else {
                        if (run == 1u && i > first_non_ws &&
                            in[i - 1u] != ' ' && in[i - 1u] != '\t' &&
                            is_phi_boundary_after_quote(in, n, i + 1u)) {
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(in, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                    }
                    i += run;
                    const std::size_t span_start = i;
                    while (i < n) {
                        const char qch = in[i];
                        if (qch == '\r' || qch == '\n' ||
                            is_escaped_ws_sensitive_at(in, n, i, &esc_checked_end)) {
                            break;
                        }
                        if (qch == '\\') {
                            i = skip_plain_quote_backslash_run(in, n, i, q, run, outer_q);
                            continue;
                        }
                        if (!is_csv_outer && outer_q != '\0' && q != outer_q && qch == outer_q) {
                            if (qch == '\'' && is_phi_apostrophe_inner(in, n, i)) {
                                ++i;
                                continue;
                            }
                            std::size_t qrun = 1u;
                            while (i + qrun < n && in[i + qrun] == outer_q) ++qrun;
                            const std::size_t after = i + qrun;
                            if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(in, n, after)) {
                                i += qrun - 1u;
                                break;
                            }
                            if ((qrun % 2u) == 0u &&
                                (after >= n || in[after] == '\r' || in[after] == '\n' ||
                                 in[after] == '}' || in[after] == ']' || in[after] == ')')) {
                                break;
                            }
                            i += qrun;
                            continue;
                        }
                        if (qch == q) {
                            if (q == '\'' && is_phi_apostrophe_inner(in, n, i)) {
                                ++i;
                                continue;
                            }
                            std::size_t qrun = 1u;
                            while (i + qrun < n && in[i + qrun] == q) ++qrun;
                            if (is_csv_outer) {
                                if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(in, n, i + qrun)) {
                                    i += qrun - 1u;
                                    break;
                                }
                                if ((qrun % (2u * run)) == 0u) {
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run && (qrun % 2u) == 0u) {
                                    if ((qrun % run) != 0u) {
                                        if (is_phi_boundary_after_quote(in, n, i + qrun)) {
                                            i += qrun;
                                            break;
                                        }
                                    } else if (is_esc_strict_outer_close_boundary(in, n, i + qrun, outer_q)) {
                                        i += qrun;
                                        break;
                                    }
                                }
                                i += qrun;
                                continue;
                            } else if (q == outer_q) {
                                if ((qrun % 2u) == 0u) {
                                    if (is_phi_strict_outer_close(in, n, i + qrun)) {
                                        i += qrun - 1u;
                                        break;
                                    }
                                    i += qrun;
                                    continue;
                                }
                                i += qrun;
                                break;
                            } else {
                                if ((run % 2u) == 1u && (qrun % 2u) == 0u) {
                                    i += qrun;
                                    continue;
                                }
                                if ((run % 2u) == 0u) {
                                    if ((qrun % (2u * run)) == 0u) {
                                        i += qrun;
                                        continue;
                                    }
                                    if (qrun >= run) {
                                        if ((qrun % 2u) == 1u || (qrun % run) != 0u) {
                                            if (is_phi_boundary_after_quote(in, n, i + qrun)) {
                                                i += qrun;
                                                break;
                                            }
                                        } else if (is_esc_strict_outer_close_boundary(in, n, i + qrun, outer_q)) {
                                            i += qrun;
                                            break;
                                        }
                                    }
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run ||
                                    (run > 1u && (run % 2u) == 1u && qrun == 1u &&
                                     is_phi_strict_outer_close(in, n, i + 1u))) {
                                    i += qrun;
                                    break;
                                }
                                i += qrun;
                                continue;
                            }
                        }
                        if (qch == ' ' || qch == '\t' || i == span_start) {
                            std::size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                            while (next < n && (in[next] == ' ' || in[next] == '\t')) ++next;
                            if (try_consume_embedded_id(next, i)) continue;
                            if (qch == ' ' || qch == '\t') {
                                i = next;
                                continue;
                            }
                        }
                        ++i;
                    }
                    continue;
                }
                if (ch == ' ' || ch == '\t') {
                    std::size_t next = i;
                    while (next < n && (in[next] == ' ' || in[next] == '\t')) ++next;
                    if (next >= n || in[next] == ',' || in[next] == ';' || in[next] == '|' ||
                        in[next] == '\r' || in[next] == '\n') {
                        break;
                    }
                    if (outer_q != '\0' && in[next] == outer_q) {
                        std::size_t nrun = 1u;
                        while (next + nrun < n && in[next + nrun] == outer_q) ++nrun;
                        if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(in, n, next + nrun)) {
                            i = next + nrun - 1u;
                            break;
                        }
                    }
                    if (in[next] == '"' || in[next] == '\'') {
                        i = next;
                        continue;
                    }
                    if (is_phi_next_field(in, n, next) ||
                        is_escaped_ws_sensitive_at(in, n, next, &esc_checked_end) ||
                        is_restart_sensitive_field_at(in, n, next)) {
                        break;
                    }
                    if (try_consume_embedded_id(next, i)) {
                        continue;
                    }
                    i = next;
                    continue;
                }
                ++i;
            }
            continue;
        }
        if (is_hl7_start_boundary_at(in, n, i) &&
            (ci_starts_with(in + i, n - i, "pid|", 4) ||
             ci_starts_with(in + i, n - i, "nk1|", 4))) {
            append_lit("[REDACTED_PHI]");
            ++redactions;
            i += 4;
            while (i < n && in[i] != '\r' && in[i] != '\n') {
                if (line_quote != '\0') {
                    if (in[i] == '\\' && i + 1u < n &&
                        (in[i + 1u] == '\\' || in[i + 1u] == line_quote)) {
                        i += 2u;
                        continue;
                    }
                    if (in[i] == line_quote) {
                        if (line_quote == '\'' && is_phi_apostrophe_inner(in, n, i)) {
                            ++i;
                            continue;
                        }
                        std::size_t qrun = 1u;
                        while (i + qrun < n && in[i + qrun] == line_quote) ++qrun;
                        const std::size_t after = i + qrun;
                        if (after >= n ||
                            ((qrun % 2u) == 1u && is_hl7_outer_quote_close(in, n, after))) {
                            i += qrun - 1u;
                            break;
                        }
                        i += qrun;
                        continue;
                    }
                }
                ++i;
            }
            continue;
        }
        if (ci_starts_with(in + i, n - i, "bearer", 6)) {
            const std::size_t sep = match_auth_scheme_sep(in, n, i + 6u);
            if (sep > 0u) {
                append_lit("Bearer [REDACTED_TOKEN]");
                ++redactions;
                i = consume_token_value(in, n, i + 6u + sep, line_quote, false, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(in + i, n - i, "basic", 5)) {
            const std::size_t sep = match_auth_scheme_sep(in, n, i + 5u);
            if (sep > 0u) {
                append_lit("Basic [REDACTED_TOKEN]");
                ++redactions;
                i = consume_token_value(in, n, i + 5u + sep, line_quote, false, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(in + i, n - i, "ssn=", 4)) {
            append_lit("ssn=[REDACTED_SSN]");
            ++redactions;
            i = consume_token_value(in, n, i + 4u, line_quote, true, &esc_checked_end);
            continue;
        }
        if (ci_starts_with(in + i, n - i, "rrn=", 4) || ci_starts_with(in + i, n - i, "rrn:", 4)) {
            append_lit("[REDACTED_RRN]");
            ++redactions;
            i = consume_token_value(in, n, i + 4u, line_quote, false, &esc_checked_end);
            continue;
        }
        if (is_ssn_at(in, n, i)) {
            append_lit("[REDACTED_SSN]");
            ++redactions;
            i += 11;
            continue;
        }
        if (is_rrn_dash_at(in, n, i)) {
            append_lit("[REDACTED_RRN]");
            ++redactions;
            i += 14;
            continue;
        }
        if (is_kr_rrn13_at(in, n, i)) {
            append_lit("[REDACTED_RRN]");
            ++redactions;
            i += 13;
            continue;
        }
        if (in[i] == '\r' || in[i] == '\n') {
            line_quote = '\0';
        } else if (line_quote != '\0') {
            if (in[i] == '\\' && i + 1u < n &&
                (in[i + 1u] == '\\' || in[i + 1u] == line_quote)) {
                append_char(in[i]);
                append_char(in[i + 1u]);
                i += 2u;
                continue;
            }
            if (in[i] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(in, n, i)) {
                    append_char(in[i++]);
                    continue;
                }
                if (i + 1u < n && in[i + 1u] == line_quote &&
                    !is_phi_boundary_after_quote(in, n, i + 2u)) {
                    if (i + 2u < n &&
                        match_structured_json_sensitive_key(
                            in, n, i + 1u, line_quote, nullptr, &esc_key_skip_end,
                            &plain_key_skip_end)) {
                        append_char(in[i++]);
                        continue;
                    }
                    append_char(in[i]);
                    append_char(in[i + 1u]);
                    i += 2u;
                    continue;
                }
                line_quote = '\0';
            }
        } else if (in[i] == '"' ||
                   (in[i] == '\'' && !(i > 0u && is_preceded_by_phi_letter(in, i)))) {
            line_quote = in[i];
        }
        append_char(in[i++]);
    }
}

std::string redact_message(const char* in, int64_t& redactions) {
    std::string out;
    scan_and_redact_message(in, &out, redactions);
    return out;
}

kcenon::common::interfaces::log_level to_kcenon_level(int32_t level) noexcept {
    switch (level) {
        case SALUS_LOG_WARN:
            return kcenon::common::interfaces::log_level::warning;
        case SALUS_LOG_ERROR:
            return kcenon::common::interfaces::log_level::error;
        default:
            return kcenon::common::interfaces::log_level::info;
    }
}

static bool parse_canon_i64(const char* s, int64_t& out) noexcept {
    if (!s || s[0] == '\0') return false;
    const char* q = s;
    if (*q == '-') {
        ++q;
        if (*q < '1' || *q > '9') return false;
    } else {
        if (*q < '0' || *q > '9') return false;
        if (*q == '0' && q[1] != '\0') return false;
    }
    while (*q) {
        if (*q < '0' || *q > '9') return false;
        ++q;
    }
    errno = 0;
    char* endp = nullptr;
    long long v = std::strtoll(s, &endp, 10);
    if (errno != 0 || !endp || *endp != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

static bool parse_canon_hex256(const char* s) noexcept {
    if (!s || std::strlen(s) != 64) return false;
    for (int i = 0; i < 64; ++i) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

struct AuditSink {
    std::mutex mu;
    std::string path;
#if defined(__unix__) || defined(__APPLE__)
    bool has_dev_ino = false;
    dev_t dev = 0;
    ino_t ino = 0;
#endif
    std::FILE* fp = nullptr;
    int64_t seq = 0;
    std::string last_hash = std::string(64, '0');
    bool poisoned = false;
    bool closed = false;

    ~AuditSink() {
        if (fp) {
            std::fflush(fp);
            std::fclose(fp);
            fp = nullptr;
        }
    }
};

struct OpLogSink {
    std::mutex mu;
    std::string path;
#if defined(__unix__) || defined(__APPLE__)
    bool has_dev_ino = false;
    dev_t dev = 0;
    ino_t ino = 0;
#endif
    std::unique_ptr<kcenon::logger::file_writer> writer;
    std::atomic<int64_t> redactions{0};
    bool closed = false;

    ~OpLogSink() {
        if (writer) {
            (void)writer->flush();
            (void)writer->close();
        }
    }
};

struct ObsState {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<AuditSink>, kMaxSinks> audits;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<OpLogSink>, kMaxSinks> logs;
        std::vector<std::shared_ptr<AuditSink>> closing_audits;
        std::vector<std::shared_ptr<OpLogSink>> closing_logs;
        std::unordered_map<std::string, int64_t> counters;
        std::unordered_map<std::string, bool> hist_names;
        kcenon::monitoring::performance_profiler profiler;

        ~Inner() {
            std::array<std::shared_ptr<AuditSink>, kMaxSinks> rem_audits{};
            std::array<std::shared_ptr<OpLogSink>, kMaxSinks> rem_logs{};
            std::vector<std::shared_ptr<AuditSink>> rem_closing_audits;
            std::vector<std::shared_ptr<OpLogSink>> rem_closing_logs;
            {
                std::lock_guard<std::mutex> lock(mu);
                rem_audits = audits.drain_locked();
                rem_logs = logs.drain_locked();
                rem_closing_audits.swap(closing_audits);
                rem_closing_logs.swap(closing_logs);
                counters.clear();
                hist_names.clear();
            }
            rem_audits.fill({});
            rem_logs.fill({});
            rem_closing_audits.clear();
            rem_closing_logs.clear();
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
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<AuditSink>, kMaxSinks>& audits = storage.inner.audits;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<OpLogSink>, kMaxSinks>& logs = storage.inner.logs;
    std::vector<std::shared_ptr<AuditSink>>& closing_audits = storage.inner.closing_audits;
    std::vector<std::shared_ptr<OpLogSink>>& closing_logs = storage.inner.closing_logs;
    std::unordered_map<std::string, int64_t>& counters = storage.inner.counters;
    std::unordered_map<std::string, bool>& hist_names = storage.inner.hist_names;
    kcenon::monitoring::performance_profiler& profiler = storage.inner.profiler;

    ~ObsState();
};

std::atomic<bool> g_obs_state_destroyed{false};

ObsState::~ObsState() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_obs_state_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

ObsState& state() noexcept {
    static ObsState s;
    return s;
}

bool path_used_by_logs_locked(const ObsState& s, const std::string& path) {
    for (const auto& l : s.logs.slots) {
        if (l && l->path == path) return true;
    }
    for (const auto& l : s.closing_logs) {
        if (l && l->path == path) return true;
    }
    return false;
}

bool path_used_by_audits_locked(const ObsState& s, const std::string& path) {
    for (const auto& a : s.audits.slots) {
        if (a && a->path == path) return true;
    }
    for (const auto& a : s.closing_audits) {
        if (a && a->path == path) return true;
    }
    return false;
}

#if defined(__unix__) || defined(__APPLE__)
bool dev_ino_used_by_logs_locked(const ObsState& s, dev_t dev, ino_t ino) noexcept {
    for (const auto& l : s.logs.slots) {
        if (l && l->has_dev_ino && l->dev == dev && l->ino == ino) return true;
    }
    for (const auto& l : s.closing_logs) {
        if (l && l->has_dev_ino && l->dev == dev && l->ino == ino) return true;
    }
    return false;
}

bool dev_ino_used_by_audits_locked(const ObsState& s, dev_t dev, ino_t ino) noexcept {
    for (const auto& a : s.audits.slots) {
        if (a && a->has_dev_ino && a->dev == dev && a->ino == ino) return true;
    }
    for (const auto& a : s.closing_audits) {
        if (a && a->has_dev_ino && a->dev == dev && a->ino == ino) return true;
    }
    return false;
}
#endif

bool parse_hmac_key_hex(
    const char* hex,
    std::array<uint8_t, 128>& out_key,
    std::size_t& out_len) noexcept {
    out_len = 0u;
    if (!hex) return false;
    const std::size_t hlen = std::strlen(hex);
    if (hlen < 32u || hlen > 256u || (hlen % 2u) != 0u) return false;
    const std::size_t klen = hlen / 2u;
    if (!salus_sha256_from_hex(hex, hlen, out_key.data(), klen)) {
        salus_sha256_wipe(out_key.data(), klen);
        return false;
    }
    out_len = klen;
    return true;
}

void compute_checkpoint_mac(
    const uint8_t* key,
    std::size_t key_len,
    int64_t seq,
    const std::string& head_hash,
    uint8_t out_mac[32]) noexcept {
    char msg[128];
    const int n = std::snprintf(msg, sizeof(msg), "%lld|%s", static_cast<long long>(seq), head_hash.c_str());
    const std::size_t mlen = (n > 0 && static_cast<std::size_t>(n) < sizeof(msg))
        ? static_cast<std::size_t>(n)
        : 0u;
    salus_hmac_sha256_domain(
        key,
        key_len,
        reinterpret_cast<const uint8_t*>(kCheckpointDomain),
        std::strlen(kCheckpointDomain),
        reinterpret_cast<const uint8_t*>(msg),
        mlen,
        out_mac);
    salus_sha256_wipe(msg, sizeof(msg));
}

int32_t verify_audit_file_chain(
    const char* path,
    int64_t query_seq,
    bool* out_saw_query,
    std::string* out_query_hash,
    int64_t* out_last_seq,
    std::string* out_last_hash) {
    if (!path || !*path || std::strlen(path) >= kMaxPathLen) return SALUS_OBS_ERR_INVALID;
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) return SALUS_OBS_ERR_IO;
#if defined(__unix__) || defined(__APPLE__)
    const int fd = ::open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return SALUS_OBS_ERR_IO;
    std::FILE* fp = ::fdopen(fd, "rb");
    if (!fp) {
        ::close(fd);
        return SALUS_OBS_ERR_IO;
    }
#else
    std::FILE* fp = std::fopen(path, "rb");
    if (!fp) return SALUS_OBS_ERR_IO;
#endif

    char line[4096];
    int64_t expected_seq = 1;
    std::string expected_prev(64, '0');
    int64_t last_seq = 0;
    std::string last_hash(64, '0');
    if (out_saw_query) *out_saw_query = (query_seq == 0);
    if (out_query_hash) *out_query_hash = std::string(64, '0');

    int64_t line_no = 0;
    bool bad_line = false;
    bool io_err = false;
    while (read_audit_line_strict(fp, line, sizeof(line), bad_line, io_err)) {
        ++line_no;
        if (bad_line) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        std::size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
            line[--len] = '\0';
        }
        if (line_no == 1 && std::strcmp(line, kAuditMagic) == 0) continue;
        if (len == 0) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }

        char* fields[7];
        int count = 0;
        char* cur = line;
        fields[count++] = cur;
        while (*cur && count < 7) {
            if (*cur == '|') {
                *cur = '\0';
                fields[count++] = cur + 1;
            }
            ++cur;
        }
        if (count != 7 ||
            fields[2][0] == '\0' || fields[3][0] == '\0' || fields[4][0] == '\0' ||
            std::strlen(fields[2]) > 256 || std::strlen(fields[3]) > 256 || std::strlen(fields[4]) > 1024) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        int64_t lseq = 0;
        int64_t lts = 0;
        if (!parse_canon_i64(fields[0], lseq) ||
            !parse_canon_i64(fields[1], lts) ||
            !parse_canon_hex256(fields[5]) ||
            !parse_canon_hex256(fields[6]) ||
            lseq != expected_seq || expected_prev != fields[5]) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        const std::string recomputed = compute_record_hash(
            expected_prev, lseq, lts, fields[2], fields[3], fields[4]);
        if (recomputed != fields[6]) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        last_seq = lseq;
        last_hash = fields[6];
        if (query_seq > 0 && lseq == query_seq) {
            if (out_saw_query) *out_saw_query = true;
            if (out_query_hash) *out_query_hash = fields[6];
        }
        expected_prev = recomputed;
        ++expected_seq;
    }
    if (io_err || std::ferror(fp)) {
        std::fclose(fp);
        return SALUS_OBS_ERR_IO;
    }
    std::fclose(fp);
    if (out_last_seq) *out_last_seq = last_seq;
    if (out_last_hash) *out_last_hash = last_hash;
    return SALUS_OBS_OK;
}

} // namespace

extern "C" {

const char* salus_rt_obs_backend_name(void) {
    return "kcenon::logger+monitoring";
}

int32_t salus_rt_audit_open(const char* path) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!path || !*path || std::strlen(path) >= kMaxPathLen) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        const std::string p = normalize_path_key(path);
        if (path_used_by_logs_locked(st, p) || path_used_by_audits_locked(st, p)) {
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
#if defined(__unix__) || defined(__APPLE__)
        struct stat pre_st;
        if (stat(path, &pre_st) == 0 &&
            (dev_ino_used_by_logs_locked(st, pre_st.st_dev, pre_st.st_ino) ||
             dev_ino_used_by_audits_locked(st, pre_st.st_dev, pre_st.st_ino))) {
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
#endif

#if defined(__unix__) || defined(__APPLE__)
        const int fd = ::open(path, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
        if (fd < 0) return SALUS_OBS_ERR_IO;
        (void)::fchmod(fd, 0600);
        std::FILE* fp = ::fdopen(fd, "a+");
        if (!fp) {
            ::close(fd);
            return SALUS_OBS_ERR_IO;
        }
#else
        std::FILE* fp = std::fopen(path, "a+");
        if (!fp) return SALUS_OBS_ERR_IO;
#endif

#if defined(__unix__) || defined(__APPLE__)
        struct stat fd_st;
        if (fstat(fileno(fp), &fd_st) != 0) {
            std::fclose(fp);
            return SALUS_OBS_ERR_IO;
        }
        if (dev_ino_used_by_logs_locked(st, fd_st.st_dev, fd_st.st_ino) ||
            dev_ino_used_by_audits_locked(st, fd_st.st_dev, fd_st.st_ino)) {
            std::fclose(fp);
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
#endif

        int64_t expected_seq = 1;
        std::string expected_prev(64, '0');
        bool saw_magic = false;
        int64_t line_no = 0;
        std::rewind(fp);
        char line[4096];
        bool bad_line = false;
        bool io_err = false;
        while (read_audit_line_strict(fp, line, sizeof(line), bad_line, io_err)) {
            ++line_no;
            if (bad_line) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            std::size_t len = std::strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                line[--len] = '\0';
            }
            if (line_no == 1 && std::strcmp(line, kAuditMagic) == 0) {
                saw_magic = true;
                continue;
            }
            if (len == 0) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }

            char* fields[7];
            int count = 0;
            char* cur = line;
            fields[count++] = cur;
            while (*cur && count < 7) {
                if (*cur == '|') {
                    *cur = '\0';
                    fields[count++] = cur + 1;
                }
                ++cur;
            }
            if (count != 7 ||
                fields[2][0] == '\0' || fields[3][0] == '\0' || fields[4][0] == '\0' ||
                std::strlen(fields[2]) > 256 || std::strlen(fields[3]) > 256 || std::strlen(fields[4]) > 1024) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            int64_t lseq = 0;
            int64_t lts = 0;
            if (!parse_canon_i64(fields[0], lseq) ||
                !parse_canon_i64(fields[1], lts) ||
                !parse_canon_hex256(fields[5]) ||
                !parse_canon_hex256(fields[6]) ||
                lseq != expected_seq || expected_prev != fields[5]) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            const std::string recomputed = compute_record_hash(expected_prev, lseq, lts, fields[2], fields[3], fields[4]);
            if (recomputed != fields[6]) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            expected_prev = recomputed;
            expected_seq++;
        }
        if (io_err || std::ferror(fp)) {
            std::fclose(fp);
            return SALUS_OBS_ERR_IO;
        }
        if (std::fseek(fp, 0, SEEK_END) != 0) {
            std::fclose(fp);
            return SALUS_OBS_ERR_IO;
        }
        if (line_no == 0 && !saw_magic) {
            if (std::fprintf(fp, "%s\n", kAuditMagic) < 0 || std::fflush(fp) != 0) {
                std::fclose(fp);
                return SALUS_OBS_ERR_IO;
            }
#if defined(__unix__) || defined(__APPLE__)
            if (fsync(fileno(fp)) != 0) {
                std::fclose(fp);
                return SALUS_OBS_ERR_IO;
            }
#endif
        }

        auto sink = std::make_shared<AuditSink>();
        sink->path = p;
#if defined(__unix__) || defined(__APPLE__)
        sink->has_dev_ino = true;
        sink->dev = fd_st.st_dev;
        sink->ino = fd_st.st_ino;
#endif
        sink->fp = fp;
        sink->seq = expected_seq - 1;
        sink->last_hash = expected_prev;

        return st.audits.alloc_locked(std::move(sink), SALUS_OBS_ERR_FULL);
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_append(
    int32_t handle,
    const char* actor,
    const char* action,
    const char* resource_id,
    int64_t ts_ms) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_NOT_FOUND;
    if (has_ctrl_or_pipe(actor) || has_ctrl_or_pipe(action) || has_ctrl_or_pipe(resource_id)) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (std::strlen(actor) > 256 || std::strlen(action) > 256 || std::strlen(resource_id) > 1024) {
        return SALUS_OBS_ERR_INVALID;
    }
    try {
        int64_t sensitive_hits = 0;
        scan_and_redact_message(actor, nullptr, sensitive_hits);
        scan_and_redact_message(action, nullptr, sensitive_hits);
        scan_and_redact_message(resource_id, nullptr, sensitive_hits);
        if (sensitive_hits > 0) return SALUS_OBS_ERR_INVALID;
        std::shared_ptr<AuditSink> sink;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            sink = st.audits.get_locked(handle);
        }
        if (!sink) return SALUS_OBS_ERR_NOT_FOUND;

        std::lock_guard<std::mutex> slock(sink->mu);
        if (sink->closed || !sink->fp) return SALUS_OBS_ERR_NOT_FOUND;
        if (sink->poisoned) return SALUS_OBS_ERR_IO;
        const int64_t next_seq = sink->seq + 1;
        const std::string prev = sink->last_hash;
        const std::string next_hash = compute_record_hash(prev, next_seq, ts_ms, actor, action, resource_id);
        if (std::fprintf(sink->fp, "%lld|%lld|%s|%s|%s|%s|%s\n",
                         static_cast<long long>(next_seq),
                         static_cast<long long>(ts_ms),
                         actor,
                         action,
                         resource_id,
                         prev.c_str(),
                         next_hash.c_str()) < 0) {
            sink->poisoned = true;
            return SALUS_OBS_ERR_IO;
        }
        if (std::fflush(sink->fp) != 0) {
            sink->poisoned = true;
            return SALUS_OBS_ERR_IO;
        }
#if defined(__unix__) || defined(__APPLE__)
        if (fsync(fileno(sink->fp)) != 0) {
            sink->poisoned = true;
            return SALUS_OBS_ERR_IO;
        }
#endif
        sink->seq = next_seq;
        sink->last_hash = next_hash;
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_verify_chain(const char* path) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    try {
        return verify_audit_file_chain(path, -1, nullptr, nullptr, nullptr, nullptr);
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_write_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!audit_path || !*audit_path || std::strlen(audit_path) >= kMaxPathLen ||
        !checkpoint_path || !*checkpoint_path || std::strlen(checkpoint_path) >= kMaxPathLen) {
        return SALUS_OBS_ERR_INVALID;
    }
    std::array<uint8_t, 128> key{};
    std::size_t key_len = 0u;
    struct KeyGuard {
        std::array<uint8_t, 128>& k;
        ~KeyGuard() {
            salus_sha256_wipe(k.data(), k.size());
        }
    } key_guard{key};

    try {
        if (!parse_hmac_key_hex(hmac_key_hex, key, key_len)) {
            return SALUS_OBS_ERR_INVALID;
        }
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        const std::string na = normalize_path_key(audit_path);
        const std::string ncp = normalize_path_key(checkpoint_path);
        if (na == ncp ||
            path_used_by_audits_locked(st, ncp) ||
            path_used_by_logs_locked(st, ncp) ||
            file_has_audit_magic(checkpoint_path)) {
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
#if defined(__unix__) || defined(__APPLE__)
        struct stat a_st{};
        const bool has_a_st = (stat(audit_path, &a_st) == 0);
        struct stat cp_st{};
        if (stat(checkpoint_path, &cp_st) == 0) {
            if ((has_a_st && a_st.st_dev == cp_st.st_dev && a_st.st_ino == cp_st.st_ino) ||
                dev_ino_used_by_audits_locked(st, cp_st.st_dev, cp_st.st_ino) ||
                dev_ino_used_by_logs_locked(st, cp_st.st_dev, cp_st.st_ino)) {
                return SALUS_OBS_ERR_CHANNEL_COLLISION;
            }
        }
        struct stat cp_lst{};
        if (lstat(checkpoint_path, &cp_lst) == 0 &&
            (S_ISDIR(cp_lst.st_mode) || S_ISLNK(cp_lst.st_mode))) {
            return SALUS_OBS_ERR_IO;
        }
#endif

        int64_t head_seq = 0;
        std::string head_hash;
        const int32_t vrc = verify_audit_file_chain(audit_path, -1, nullptr, nullptr, &head_seq, &head_hash);
        if (vrc != SALUS_OBS_OK) return vrc;

        uint8_t mac[32];
        compute_checkpoint_mac(key.data(), key_len, head_seq, head_hash, mac);
        char mac_hex[65];
        salus_sha256_to_hex(mac, sizeof(mac), mac_hex);
        salus_sha256_wipe(mac, sizeof(mac));

#if defined(__unix__) || defined(__APPLE__)
        struct stat dst_st{};
        if (::lstat(checkpoint_path, &dst_st) == 0) {
            if (S_ISLNK(dst_st.st_mode)) return SALUS_OBS_ERR_IO;
            if ((has_a_st && a_st.st_dev == dst_st.st_dev && a_st.st_ino == dst_st.st_ino) ||
                dev_ino_used_by_audits_locked(st, dst_st.st_dev, dst_st.st_ino) ||
                dev_ino_used_by_logs_locked(st, dst_st.st_dev, dst_st.st_ino)) {
                return SALUS_OBS_ERR_CHANNEL_COLLISION;
            }
        } else if (errno != ENOENT) {
            return SALUS_OBS_ERR_IO;
        }
        static std::atomic<std::uint64_t> ckpt_tmp_seq{0};
        const std::uint64_t seq_id = ckpt_tmp_seq.fetch_add(1, std::memory_order_relaxed) + 1;
        const std::string tmp_path = std::string(checkpoint_path) + ".tmp." +
            std::to_string(static_cast<long>(::getpid())) + "." + std::to_string(seq_id);
        const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd < 0) return SALUS_OBS_ERR_IO;
        (void)::fchmod(fd, 0600);
        std::FILE* fp = ::fdopen(fd, "w");
        if (!fp) {
            ::close(fd);
            (void)::unlink(tmp_path.c_str());
            return SALUS_OBS_ERR_IO;
        }
#else
        std::FILE* fp = std::fopen(checkpoint_path, "w");
        if (!fp) return SALUS_OBS_ERR_IO;
#endif
        bool write_ok = std::fprintf(fp, "%s\n%lld|%s|%s\n",
                                     kCheckpointMagic,
                                     static_cast<long long>(head_seq),
                                     head_hash.c_str(),
                                     mac_hex) >= 0 &&
                        std::fflush(fp) == 0;
#if defined(__unix__) || defined(__APPLE__)
        if (write_ok && ::fsync(fileno(fp)) != 0) write_ok = false;
#endif
        if (std::fclose(fp) != 0) write_ok = false;
        if (!write_ok) {
#if defined(__unix__) || defined(__APPLE__)
            (void)::unlink(tmp_path.c_str());
#endif
            return SALUS_OBS_ERR_IO;
        }
#if defined(__unix__) || defined(__APPLE__)
        if (::rename(tmp_path.c_str(), checkpoint_path) != 0) {
            (void)::unlink(tmp_path.c_str());
            return SALUS_OBS_ERR_IO;
        }
        const std::string cp_str(checkpoint_path);
        const std::size_t slash = cp_str.find_last_of('/');
        const std::string dir_str = (slash == std::string::npos)
            ? std::string(".")
            : (slash == 0 ? std::string("/") : cp_str.substr(0, slash));
        const int dfd = ::open(dir_str.c_str(), O_RDONLY);
        if (dfd >= 0) {
            (void)::fsync(dfd);
            ::close(dfd);
        }
#endif
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_verify_with_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!audit_path || !*audit_path || std::strlen(audit_path) >= kMaxPathLen ||
        !checkpoint_path || !*checkpoint_path || std::strlen(checkpoint_path) >= kMaxPathLen) {
        return SALUS_OBS_ERR_INVALID;
    }
    std::array<uint8_t, 128> key{};
    std::size_t key_len = 0u;
    struct KeyGuard {
        std::array<uint8_t, 128>& k;
        ~KeyGuard() {
            salus_sha256_wipe(k.data(), k.size());
        }
    } key_guard{key};

    try {
        if (!parse_hmac_key_hex(hmac_key_hex, key, key_len)) {
            return SALUS_OBS_ERR_INVALID;
        }
#if defined(__unix__) || defined(__APPLE__)
        struct stat cp_lst{};
        if (lstat(checkpoint_path, &cp_lst) != 0 || S_ISDIR(cp_lst.st_mode) || S_ISLNK(cp_lst.st_mode)) {
            return SALUS_OBS_ERR_IO;
        }
        const int fd = ::open(checkpoint_path, O_RDONLY | O_NOFOLLOW);
        if (fd < 0) return SALUS_OBS_ERR_IO;
        std::FILE* fp = ::fdopen(fd, "rb");
        if (!fp) {
            ::close(fd);
            return SALUS_OBS_ERR_IO;
        }
#else
        std::FILE* fp = std::fopen(checkpoint_path, "rb");
        if (!fp) return SALUS_OBS_ERR_IO;
#endif

        char line1[256];
        char line2[512];
        char extra[64];
        bool bad_line = false;
        bool io_err = false;
        if (!read_audit_line_strict(fp, line1, sizeof(line1), bad_line, io_err) || bad_line) {
            std::fclose(fp);
            return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
        }
        std::size_t l1 = std::strlen(line1);
        while (l1 > 0 && (line1[l1 - 1] == '\r' || line1[l1 - 1] == '\n')) line1[--l1] = '\0';
        if (std::strcmp(line1, kCheckpointMagic) != 0) {
            std::fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        if (!read_audit_line_strict(fp, line2, sizeof(line2), bad_line, io_err) || bad_line) {
            std::fclose(fp);
            return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
        }
        if (read_audit_line_strict(fp, extra, sizeof(extra), bad_line, io_err) || io_err || bad_line) {
            std::fclose(fp);
            return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
        }
        std::fclose(fp);

        std::size_t l2 = std::strlen(line2);
        while (l2 > 0 && (line2[l2 - 1] == '\r' || line2[l2 - 1] == '\n')) line2[--l2] = '\0';
        char* cp_fields[3];
        int cp_count = 0;
        char* p = line2;
        cp_fields[cp_count++] = p;
        while (*p && cp_count < 3) {
            if (*p == '|') {
                *p = '\0';
                cp_fields[cp_count++] = p + 1;
            }
            ++p;
        }
        int64_t cp_seq = 0;
        uint8_t file_mac[32];
        if (cp_count != 3 ||
            !parse_canon_i64(cp_fields[0], cp_seq) || cp_seq < 0 ||
            !parse_canon_hex256(cp_fields[1]) ||
            !parse_canon_hex256(cp_fields[2]) ||
            !salus_sha256_from_hex(cp_fields[2], 64u, file_mac, sizeof(file_mac))) {
            return SALUS_OBS_ERR_TAMPERED;
        }
        uint8_t expected_mac[32];
        compute_checkpoint_mac(key.data(), key_len, cp_seq, cp_fields[1], expected_mac);
        const int mac_ok = salus_sha256_ct_eq(file_mac, expected_mac, sizeof(expected_mac));
        salus_sha256_wipe(file_mac, sizeof(file_mac));
        salus_sha256_wipe(expected_mac, sizeof(expected_mac));
        if (!mac_ok) return SALUS_OBS_ERR_TAMPERED;

        bool saw_cp = false;
        std::string actual_cp_hash;
        int64_t last_seq = 0;
        const int32_t vrc = verify_audit_file_chain(audit_path, cp_seq, &saw_cp, &actual_cp_hash, &last_seq, nullptr);
        if (vrc != SALUS_OBS_OK) return vrc;
        if (!saw_cp || last_seq < cp_seq || actual_cp_hash != cp_fields[1]) {
            return SALUS_OBS_ERR_TAMPERED;
        }
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_close(int32_t handle) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_NOT_FOUND;
    std::shared_ptr<AuditSink> removed;
    auto& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mu);
        if (!st.audits.take_locked(handle, removed)) return SALUS_OBS_ERR_NOT_FOUND;
        try {
            st.closing_audits.push_back(removed);
        } catch (...) {
            // Best-effort reservation; still drain removed->mu before closing.
        }
    }
    if (removed) {
        {
            std::lock_guard<std::mutex> slock(removed->mu);
            removed->closed = true;
            if (removed->fp) {
                (void)std::fflush(removed->fp);
                (void)std::fclose(removed->fp);
                removed->fp = nullptr;
            }
        }
        std::lock_guard<std::mutex> lock(st.mu);
        std::erase_if(st.closing_audits,
                      [&](const std::shared_ptr<AuditSink>& item) { return item == removed; });
    }
    return SALUS_OBS_OK;
}

int32_t salus_rt_log_open(const char* path) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!path || !*path || std::strlen(path) >= kMaxPathLen) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        const std::string p = normalize_path_key(path);
        if (path_used_by_audits_locked(st, p) || file_has_audit_magic(path)) return SALUS_OBS_ERR_CHANNEL_COLLISION;
#if defined(__unix__) || defined(__APPLE__)
        const int pre_fd = ::open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
        if (pre_fd < 0) return SALUS_OBS_ERR_IO;
        (void)::fchmod(pre_fd, 0600);
        struct stat fd_st;
        if (fstat(pre_fd, &fd_st) != 0) {
            ::close(pre_fd);
            return SALUS_OBS_ERR_IO;
        }
        ::close(pre_fd);
        if (dev_ino_used_by_audits_locked(st, fd_st.st_dev, fd_st.st_ino)) {
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
#endif

        auto sink = std::make_shared<OpLogSink>();
        sink->path = p;
        sink->writer = std::make_unique<kcenon::logger::file_writer>(std::string(path), true);
#if defined(__unix__) || defined(__APPLE__)
        struct stat post_st;
        if (stat(path, &post_st) != 0) {
            return SALUS_OBS_ERR_IO;
        }
        if (dev_ino_used_by_audits_locked(st, post_st.st_dev, post_st.st_ino)) {
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
        if (post_st.st_dev != fd_st.st_dev || post_st.st_ino != fd_st.st_ino) {
            return SALUS_OBS_ERR_IO;
        }
        sink->has_dev_ino = true;
        sink->dev = post_st.st_dev;
        sink->ino = post_st.st_ino;
#endif

        return st.logs.alloc_locked(std::move(sink), SALUS_OBS_ERR_FULL);
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_log_write(int32_t handle, int32_t level, const char* component, const char* message) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_NOT_FOUND;
    if (!component || !message || level < SALUS_LOG_INFO || level > SALUS_LOG_ERROR) {
        return SALUS_OBS_ERR_INVALID;
    }
    try {
        std::shared_ptr<OpLogSink> sink;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            sink = st.logs.get_locked(handle);
        }
        if (!sink) return SALUS_OBS_ERR_NOT_FOUND;

        int64_t comp_redacted = 0;
        int64_t msg_redacted = 0;
        const std::string clean_comp = redact_message(component, comp_redacted);
        const std::string clean_msg = redact_message(message, msg_redacted);
        const int64_t redacted_now = comp_redacted + msg_redacted;

        const std::string formatted =
            std::string("[") + escape_log_field(clean_comp.c_str()) + "] " + escape_log_field(clean_msg);
        kcenon::logger::log_entry entry(to_kcenon_level(level), formatted);

        std::lock_guard<std::mutex> slock(sink->mu);
        if (sink->closed || !sink->writer) return SALUS_OBS_ERR_NOT_FOUND;
        if (redacted_now > 0) {
            sink->redactions.fetch_add(redacted_now, std::memory_order_relaxed);
        }
        auto wres = sink->writer->write(entry);
        if (wres.is_err()) return SALUS_OBS_ERR_IO;
        (void)sink->writer->flush();
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int64_t salus_rt_log_redaction_count(int32_t handle) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) {
        return static_cast<int64_t>(SALUS_OBS_ERR_NOT_FOUND);
    }
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    const auto sink = st.logs.get_locked(handle);
    if (!sink) return static_cast<int64_t>(SALUS_OBS_ERR_NOT_FOUND);
    return sink->redactions.load(std::memory_order_relaxed);
}

int32_t salus_rt_log_close(int32_t handle) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_NOT_FOUND;
    std::shared_ptr<OpLogSink> removed;
    auto& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mu);
        if (!st.logs.take_locked(handle, removed)) return SALUS_OBS_ERR_NOT_FOUND;
        try {
            st.closing_logs.push_back(removed);
        } catch (...) {
        }
    }
    if (removed) {
        {
            std::lock_guard<std::mutex> slock(removed->mu);
            removed->closed = true;
            if (removed->writer) {
                (void)removed->writer->flush();
                (void)removed->writer->close();
                removed->writer.reset();
            }
        }
        std::lock_guard<std::mutex> lock(st.mu);
        std::erase_if(st.closing_logs,
                      [&](const std::shared_ptr<OpLogSink>& item) { return item == removed; });
    }
    return SALUS_OBS_OK;
}

int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!name || !*name || std::strlen(name) >= 128) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        auto it = st.counters.find(name);
        if (it == st.counters.end() && st.counters.size() >= 128) {
            return SALUS_OBS_ERR_FULL;
        }
        auto& cur = st.counters[name];
        if ((delta > 0 && cur > INT64_MAX - delta) ||
            (delta < 0 && cur < INT64_MIN - delta)) {
            return SALUS_OBS_ERR_INVALID;
        }
        cur += delta;
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_FULL;
    }
}

int64_t salus_rt_metric_counter_get(const char* name) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return 0;
    if (!name || !*name) return 0;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        auto it = st.counters.find(name);
        return (it == st.counters.end()) ? 0 : it->second;
    } catch (...) {
        return 0;
    }
}

int32_t salus_rt_metric_hist_observe_ms(const char* name, int64_t value_ms) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return SALUS_OBS_ERR_IO;
    if (!name || !*name || std::strlen(name) >= 128 ||
        value_ms < 0 || value_ms > kMaxHistMs) {
        return SALUS_OBS_ERR_INVALID;
    }
    try {
        auto& st = state();
        {
            std::lock_guard<std::mutex> lock(st.mu);
            if (st.hist_names.find(name) == st.hist_names.end()) {
                if (st.hist_names.size() >= 128) return SALUS_OBS_ERR_FULL;
                st.hist_names.emplace(name, true);
            }
        }
        auto res = st.profiler.record_sample(
            std::string(name),
            std::chrono::nanoseconds(value_ms * 1000000LL),
            true);
        return res.is_err() ? SALUS_OBS_ERR_FULL : SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_FULL;
    }
}

int64_t salus_rt_metric_hist_count(const char* name) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return 0;
    if (!name || !*name) return 0;
    try {
        auto& st = state();
        auto res = st.profiler.get_metrics(std::string(name));
        if (res.is_err()) return 0;
        return static_cast<int64_t>(res.value().call_count);
    } catch (...) {
        return 0;
    }
}

int64_t salus_rt_metric_hist_max_ms(const char* name) {
    if (g_obs_state_destroyed.load(std::memory_order_acquire)) return 0;
    if (!name || !*name) return 0;
    try {
        auto& st = state();
        auto res = st.profiler.get_metrics(std::string(name));
        if (res.is_err() || res.value().call_count == 0) return 0;
        return std::chrono::duration_cast<std::chrono::milliseconds>(res.value().max_duration).count();
    } catch (...) {
        return 0;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_LOGGER */
