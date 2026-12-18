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
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_LOGGER) && SALUS_USE_KCENON_LOGGER

#include <kcenon/logger/interfaces/log_entry.h>
#include <kcenon/logger/writers/file_writer.h>
#include <kcenon/monitoring/core/performance_monitor.h>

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

struct ObsSha256Ctx {
    uint32_t state[8];
    uint64_t bitlen = 0;
    uint8_t buf[64]{};
    std::size_t buflen = 0;
};

constexpr uint32_t kObsSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t obs_rotr32(uint32_t x, unsigned int n) noexcept {
    return (x >> n) | (x << (32u - n));
}

void obs_sha256_transform(ObsSha256Ctx& ctx, const uint8_t block[64]) noexcept {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = obs_rotr32(w[i - 15], 7) ^ obs_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = obs_rotr32(w[i - 2], 17) ^ obs_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx.state[0], b = ctx.state[1], c = ctx.state[2], d = ctx.state[3];
    uint32_t e = ctx.state[4], f = ctx.state[5], g = ctx.state[6], h = ctx.state[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = obs_rotr32(e, 6) ^ obs_rotr32(e, 11) ^ obs_rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + s1 + ch + kObsSha256K[i] + w[i];
        const uint32_t s0 = obs_rotr32(a, 2) ^ obs_rotr32(a, 13) ^ obs_rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx.state[0] += a; ctx.state[1] += b; ctx.state[2] += c; ctx.state[3] += d;
    ctx.state[4] += e; ctx.state[5] += f; ctx.state[6] += g; ctx.state[7] += h;
}

void obs_sha256_init(ObsSha256Ctx& ctx) noexcept {
    ctx.state[0] = 0x6a09e667u; ctx.state[1] = 0xbb67ae85u;
    ctx.state[2] = 0x3c6ef372u; ctx.state[3] = 0xa54ff53au;
    ctx.state[4] = 0x510e527fu; ctx.state[5] = 0x9b05688cu;
    ctx.state[6] = 0x1f83d9abu; ctx.state[7] = 0x5be0cd19u;
    ctx.bitlen = 0;
    ctx.buflen = 0;
}

void obs_sha256_update(ObsSha256Ctx& ctx, const uint8_t* data, std::size_t len) noexcept {
    for (std::size_t i = 0; i < len; ++i) {
        ctx.buf[ctx.buflen++] = data[i];
        if (ctx.buflen == 64u) {
            obs_sha256_transform(ctx, ctx.buf);
            ctx.bitlen += 512u;
            ctx.buflen = 0;
        }
    }
}

std::string obs_sha256_final(ObsSha256Ctx& ctx) {
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t digest[32];
    ctx.bitlen += static_cast<uint64_t>(ctx.buflen) * 8u;
    ctx.buf[ctx.buflen++] = 0x80u;
    if (ctx.buflen > 56u) {
        while (ctx.buflen < 64u) ctx.buf[ctx.buflen++] = 0;
        obs_sha256_transform(ctx, ctx.buf);
        ctx.buflen = 0;
    }
    while (ctx.buflen < 56u) ctx.buf[ctx.buflen++] = 0;
    for (int i = 7; i >= 0; --i) {
        ctx.buf[56 + (7 - i)] = static_cast<uint8_t>((ctx.bitlen >> (i * 8)) & 0xFFu);
    }
    obs_sha256_transform(ctx, ctx.buf);
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<uint8_t>((ctx.state[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<uint8_t>((ctx.state[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<uint8_t>((ctx.state[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<uint8_t>(ctx.state[i] & 0xFFu);
    }
    std::string out(64, '\0');
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = kHex[(digest[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    return out;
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
    ObsSha256Ctx ctx;
    obs_sha256_init(ctx);
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>(header), hlen);
    const char* a = actor ? actor : "";
    const char* act = action ? action : "";
    const char* res = resource_id ? resource_id : "";
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>(a), std::strlen(a));
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>("|"), 1);
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>(act), std::strlen(act));
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>("|"), 1);
    obs_sha256_update(ctx, reinterpret_cast<const uint8_t*>(res), std::strlen(res));
    return obs_sha256_final(ctx);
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

std::string redact_message(const char* in, int64_t& redactions) {
    std::string out;
    if (!in) return out;
    const std::size_t n = std::strlen(in);
    out.reserve(n + 32);
    std::size_t i = 0;
    while (i < n) {
        if (ci_starts_with(in + i, n - i, "phi:", 4)) {
            out += "[REDACTED_PHI]";
            ++redactions;
            i += 4;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') {
                ++i;
            }
            continue;
        }
        if (ci_starts_with(in + i, n - i, "patientname=", 12)) {
            out += "[REDACTED_PHI]";
            ++redactions;
            i += 12;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(in + i, n - i, "patient_name=", 13)) {
            out += "[REDACTED_PHI]";
            ++redactions;
            i += 13;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') ++i;
            continue;
        }
        if ((i == 0 || in[i - 1] == '\r' || in[i - 1] == '\n') &&
            (ci_starts_with(in + i, n - i, "pid|", 4) || ci_starts_with(in + i, n - i, "nk1|", 4))) {
            out += "[REDACTED_PHI]";
            ++redactions;
            i += 4;
            while (i < n && in[i] != '\r' && in[i] != '\n') ++i;
            continue;
        }
        if (ci_starts_with(in + i, n - i, "bearer ", 7)) {
            out += "Bearer [REDACTED_TOKEN]";
            ++redactions;
            i += 7;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i]))) {
                ++i;
            }
            continue;
        }
        if (ci_starts_with(in + i, n - i, "basic ", 6)) {
            out += "Basic [REDACTED_TOKEN]";
            ++redactions;
            i += 6;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i]))) {
                ++i;
            }
            continue;
        }
        if (ci_starts_with(in + i, n - i, "ssn=", 4)) {
            out += "ssn=[REDACTED_SSN]";
            ++redactions;
            i += 4;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(in + i, n - i, "rrn=", 4) || ci_starts_with(in + i, n - i, "rrn:", 4)) {
            out += "[REDACTED_RRN]";
            ++redactions;
            i += 4;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') ++i;
            continue;
        }
        if (i + 11 <= n &&
            (i == 0 || !std::isdigit(static_cast<unsigned char>(in[i - 1]))) &&
            (i + 11 == n || !std::isdigit(static_cast<unsigned char>(in[i + 11]))) &&
            std::isdigit(static_cast<unsigned char>(in[i])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 1])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 2])) &&
            in[i + 3] == '-' &&
            std::isdigit(static_cast<unsigned char>(in[i + 4])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 5])) &&
            in[i + 6] == '-' &&
            std::isdigit(static_cast<unsigned char>(in[i + 7])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 8])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 9])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 10]))) {
            out += "[REDACTED_SSN]";
            ++redactions;
            i += 11;
            continue;
        }
        if (i + 14 <= n &&
            (i == 0 || !std::isdigit(static_cast<unsigned char>(in[i - 1]))) &&
            (i + 14 == n || !std::isdigit(static_cast<unsigned char>(in[i + 14]))) &&
            std::isdigit(static_cast<unsigned char>(in[i])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 1])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 2])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 3])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 4])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 5])) &&
            in[i + 6] == '-' &&
            std::isdigit(static_cast<unsigned char>(in[i + 7])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 8])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 9])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 10])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 11])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 12])) &&
            std::isdigit(static_cast<unsigned char>(in[i + 13]))) {
            out += "[REDACTED_RRN]";
            ++redactions;
            i += 14;
            continue;
        }
        if (is_kr_rrn13_at(in, n, i)) {
            out += "[REDACTED_RRN]";
            ++redactions;
            i += 13;
            continue;
        }
        out.push_back(in[i++]);
    }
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

    ~OpLogSink() {
        if (writer) {
            (void)writer->flush();
            (void)writer->close();
        }
    }
};

struct ObsState {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<AuditSink>, kMaxSinks> audits;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<OpLogSink>, kMaxSinks> logs;
    std::unordered_map<std::string, int64_t> counters;
    std::unordered_map<std::string, bool> hist_names;
    kcenon::monitoring::performance_profiler profiler;
};

ObsState& state() noexcept {
    static auto* const s = new ObsState();
    return *s;
}

bool path_used_by_logs_locked(const ObsState& s, const std::string& path) {
    for (const auto& l : s.logs.slots) {
        if (l && l->path == path) return true;
    }
    return false;
}

bool path_used_by_audits_locked(const ObsState& s, const std::string& path) {
    for (const auto& a : s.audits.slots) {
        if (a && a->path == path) return true;
    }
    return false;
}

#if defined(__unix__) || defined(__APPLE__)
bool dev_ino_used_by_logs_locked(const ObsState& s, dev_t dev, ino_t ino) noexcept {
    for (const auto& l : s.logs.slots) {
        if (l && l->has_dev_ino && l->dev == dev && l->ino == ino) return true;
    }
    return false;
}

bool dev_ino_used_by_audits_locked(const ObsState& s, dev_t dev, ino_t ino) noexcept {
    for (const auto& a : s.audits.slots) {
        if (a && a->has_dev_ino && a->dev == dev && a->ino == ino) return true;
    }
    return false;
}
#endif

} // namespace

extern "C" {

const char* salus_rt_obs_backend_name(void) {
    return "kcenon::logger+monitoring";
}

int32_t salus_rt_audit_open(const char* path) {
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
    if (has_ctrl_or_pipe(actor) || has_ctrl_or_pipe(action) || has_ctrl_or_pipe(resource_id)) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (std::strlen(actor) > 256 || std::strlen(action) > 256 || std::strlen(resource_id) > 1024) {
        return SALUS_OBS_ERR_INVALID;
    }
    int64_t sensitive_hits = 0;
    (void)redact_message(actor, sensitive_hits);
    (void)redact_message(action, sensitive_hits);
    (void)redact_message(resource_id, sensitive_hits);
    if (sensitive_hits > 0) return SALUS_OBS_ERR_INVALID;
    try {
        std::shared_ptr<AuditSink> sink;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            sink = st.audits.get_locked(handle);
        }
        if (!sink || !sink->fp) return SALUS_OBS_ERR_NOT_FOUND;

        std::lock_guard<std::mutex> slock(sink->mu);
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
    if (!path || !*path || std::strlen(path) >= kMaxPathLen) return SALUS_OBS_ERR_INVALID;
    try {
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
            expected_prev = recomputed;
            ++expected_seq;
        }
        if (io_err || std::ferror(fp)) {
            std::fclose(fp);
            return SALUS_OBS_ERR_IO;
        }
        std::fclose(fp);
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_close(int32_t handle) {
    std::shared_ptr<AuditSink> removed;
    {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        if (!st.audits.take_locked(handle, removed)) return SALUS_OBS_ERR_NOT_FOUND;
    }
    return SALUS_OBS_OK;
}

int32_t salus_rt_log_open(const char* path) {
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
        if (!sink || !sink->writer) return SALUS_OBS_ERR_NOT_FOUND;

        int64_t comp_redacted = 0;
        int64_t msg_redacted = 0;
        const std::string clean_comp = redact_message(component, comp_redacted);
        const std::string clean_msg = redact_message(message, msg_redacted);
        const int64_t redacted_now = comp_redacted + msg_redacted;
        if (redacted_now > 0) {
            sink->redactions.fetch_add(redacted_now, std::memory_order_relaxed);
        }

        const std::string formatted =
            std::string("[") + escape_log_field(clean_comp.c_str()) + "] " + escape_log_field(clean_msg);
        kcenon::logger::log_entry entry(to_kcenon_level(level), formatted);

        std::lock_guard<std::mutex> slock(sink->mu);
        auto wres = sink->writer->write(entry);
        if (wres.is_err()) return SALUS_OBS_ERR_IO;
        (void)sink->writer->flush();
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int64_t salus_rt_log_redaction_count(int32_t handle) {
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    const auto sink = st.logs.get_locked(handle);
    if (!sink) return static_cast<int64_t>(SALUS_OBS_ERR_NOT_FOUND);
    return sink->redactions.load(std::memory_order_relaxed);
}

int32_t salus_rt_log_close(int32_t handle) {
    std::shared_ptr<OpLogSink> removed;
    {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        if (!st.logs.take_locked(handle, removed)) return SALUS_OBS_ERR_NOT_FOUND;
    }
    return SALUS_OBS_OK;
}

int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta) {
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
