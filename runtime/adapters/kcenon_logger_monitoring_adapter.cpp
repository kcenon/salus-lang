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
        if (ci_starts_with(in + i, n - i, "phi:", 4) ||
            ci_starts_with(in + i, n - i, "patientname=", 12) ||
            ci_starts_with(in + i, n - i, "patient_name=", 13)) {
            const std::size_t prefix_len = ci_starts_with(in + i, n - i, "phi:", 4)
                ? 4u
                : (ci_starts_with(in + i, n - i, "patientname=", 12) ? 12u : 13u);
            out += "[REDACTED_PHI]";
            ++redactions;
            i += prefix_len;
            while (i < n) {
                const char ch = in[i];
                if (ch == ',' || ch == ';' || ch == '|' || ch == '\r' || ch == '\n' || ch == '"' || ch == '\'') {
                    break;
                }
                if (ch == ' ' || ch == '\t') {
                    std::size_t next = i;
                    while (next < n && (in[next] == ' ' || in[next] == '\t')) ++next;
                    if (next >= n || in[next] == ',' || in[next] == ';' || in[next] == '|' ||
                        in[next] == '\r' || in[next] == '\n' || in[next] == '"' || in[next] == '\'') {
                        break;
                    }
                    std::size_t k = next;
                    while (k < n && (std::isalnum(static_cast<unsigned char>(in[k])) ||
                                     in[k] == '_' || in[k] == '.' || in[k] == '-')) {
                        ++k;
                    }
                    if ((k > next && k < n && in[k] == '=') ||
                        ci_starts_with(in + next, n - next, "phi:", 4) ||
                        ci_starts_with(in + next, n - next, "bearer ", 7) ||
                        ci_starts_with(in + next, n - next, "basic ", 6) ||
                        ci_starts_with(in + next, n - next, "pid|", 4)) {
                        break;
                    }
                    i = next;
                    continue;
                }
                ++i;
            }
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

bool parse_hmac_key_hex(const char* hex, std::vector<uint8_t>& out_key) noexcept {
    out_key.clear();
    if (!hex) return false;
    const std::size_t hlen = std::strlen(hex);
    if (hlen < 32u || hlen > 256u || (hlen % 2u) != 0u) return false;
    out_key.resize(hlen / 2u);
    if (!salus_sha256_from_hex(hex, hlen, out_key.data(), out_key.size())) {
        salus_sha256_wipe(out_key.data(), out_key.size());
        out_key.clear();
        return false;
    }
    return true;
}

void compute_checkpoint_mac(
    const std::vector<uint8_t>& key,
    int64_t seq,
    const std::string& head_hash,
    uint8_t out_mac[32]) noexcept {
    char msg[128];
    const int n = std::snprintf(msg, sizeof(msg), "%lld|%s", static_cast<long long>(seq), head_hash.c_str());
    const std::size_t mlen = (n > 0 && static_cast<std::size_t>(n) < sizeof(msg))
        ? static_cast<std::size_t>(n)
        : 0u;
    salus_hmac_sha256_domain(
        key.data(),
        key.size(),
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
    if (!audit_path || !*audit_path || std::strlen(audit_path) >= kMaxPathLen ||
        !checkpoint_path || !*checkpoint_path || std::strlen(checkpoint_path) >= kMaxPathLen) {
        return SALUS_OBS_ERR_INVALID;
    }
    std::vector<uint8_t> key;
    if (!parse_hmac_key_hex(hmac_key_hex, key)) {
        return SALUS_OBS_ERR_INVALID;
    }
    struct KeyGuard {
        std::vector<uint8_t>& k;
        ~KeyGuard() {
            if (!k.empty()) salus_sha256_wipe(k.data(), k.size());
        }
    } key_guard{key};

    try {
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
        compute_checkpoint_mac(key, head_seq, head_hash, mac);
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
    if (!audit_path || !*audit_path || std::strlen(audit_path) >= kMaxPathLen ||
        !checkpoint_path || !*checkpoint_path || std::strlen(checkpoint_path) >= kMaxPathLen) {
        return SALUS_OBS_ERR_INVALID;
    }
    std::vector<uint8_t> key;
    if (!parse_hmac_key_hex(hmac_key_hex, key)) {
        return SALUS_OBS_ERR_INVALID;
    }
    struct KeyGuard {
        std::vector<uint8_t>& k;
        ~KeyGuard() {
            if (!k.empty()) salus_sha256_wipe(k.data(), k.size());
        }
    } key_guard{key};

    try {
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
        compute_checkpoint_mac(key, cp_seq, cp_fields[1], expected_mac);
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
