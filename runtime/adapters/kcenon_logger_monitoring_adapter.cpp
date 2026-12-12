/* Opt-in kcenon::logger + kcenon::monitoring backend for runtime/abi/salus_rt_observability.h.
 *
 * Tracks kcenon/logger_system and kcenon/monitoring_system 'develop' branch by default
 * (configurable via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 *
 * Enforces CL-04 (zero plaintext PHI/tokens in operational logs) and CL-10 (strict
 * separation between tamper-evident hash-chained audit logs and operational logs)
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_observability.h"

#if defined(SALUS_USE_KCENON_LOGGER) && SALUS_USE_KCENON_LOGGER

#include <kcenon/logger/interfaces/log_entry.h>
#include <kcenon/logger/writers/file_writer.h>
#include <kcenon/monitoring/core/performance_monitor.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace {

constexpr std::size_t kMaxSinks = 64;

uint64_t fnv1a_update(uint64_t h, const char* data, std::size_t len) noexcept {
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint8_t>(data[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t compute_record_hash(
    uint64_t prev_hash,
    int64_t seq,
    int64_t ts_ms,
    const char* actor,
    const char* action,
    const char* resource_id) noexcept {
    char payload[1024];
    const int n = std::snprintf(
        payload,
        sizeof(payload),
        "%016llx|%lld|%lld|%s|%s|%s",
        static_cast<unsigned long long>(prev_hash),
        static_cast<long long>(seq),
        static_cast<long long>(ts_ms),
        actor ? actor : "",
        action ? action : "",
        resource_id ? resource_id : "");
    if (n <= 0) return prev_hash;
    const std::size_t len = (static_cast<std::size_t>(n) < sizeof(payload))
        ? static_cast<std::size_t>(n)
        : sizeof(payload) - 1;
    return fnv1a_update(14695981039346656037ULL, payload, len);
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
        if (i + 4 <= n && std::memcmp(in + i, "PHI:", 4) == 0) {
            out += "[REDACTED_PHI]";
            ++redactions;
            i += 4;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i])) && in[i] != ',' && in[i] != ';') {
                ++i;
            }
            continue;
        }
        if (i + 7 <= n && std::memcmp(in + i, "Bearer ", 7) == 0) {
            out += "Bearer [REDACTED_TOKEN]";
            ++redactions;
            i += 7;
            while (i < n && !std::isspace(static_cast<unsigned char>(in[i]))) {
                ++i;
            }
            continue;
        }
        if (i + 11 <= n &&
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

struct AuditSink {
    std::mutex mu;
    std::string path;
    std::FILE* fp = nullptr;
    int64_t seq = 0;
    uint64_t last_hash = 0;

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
    std::vector<std::shared_ptr<AuditSink>> audits{kMaxSinks};
    std::vector<std::shared_ptr<OpLogSink>> logs{kMaxSinks};
    std::unordered_map<std::string, int64_t> counters;
    kcenon::monitoring::performance_profiler profiler;
};

ObsState& state() noexcept {
    static auto* const s = new ObsState();
    return *s;
}

bool path_used_by_logs_locked(const ObsState& s, const std::string& path) {
    for (const auto& l : s.logs) {
        if (l && l->path == path) return true;
    }
    return false;
}

bool path_used_by_audits_locked(const ObsState& s, const std::string& path) {
    for (const auto& a : s.audits) {
        if (a && a->path == path) return true;
    }
    return false;
}

} // namespace

extern "C" {

const char* salus_rt_obs_backend_name(void) {
    return "kcenon::logger+monitoring";
}

int32_t salus_rt_audit_open(const char* path) {
    if (!path || !*path) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        const std::string p(path);
        if (path_used_by_logs_locked(st, p)) return SALUS_OBS_ERR_CHANNEL_COLLISION;

        std::FILE* fp = std::fopen(path, "a+");
        if (!fp) return SALUS_OBS_ERR_IO;

        int64_t expected_seq = 1;
        uint64_t expected_prev = 0;
        std::rewind(fp);
        char line[4096];
        while (std::fgets(line, sizeof(line), fp)) {
            std::size_t len = std::strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                line[--len] = '\0';
            }
            if (len == 0) continue;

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
            if (count != 7) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            const int64_t lseq = std::strtoll(fields[0], nullptr, 10);
            const int64_t lts = std::strtoll(fields[1], nullptr, 10);
            const uint64_t lprev = std::strtoull(fields[5], nullptr, 16);
            const uint64_t lhash = std::strtoull(fields[6], nullptr, 16);
            if (lseq != expected_seq || lprev != expected_prev) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            const uint64_t recomputed = compute_record_hash(lprev, lseq, lts, fields[2], fields[3], fields[4]);
            if (recomputed != lhash) {
                std::fclose(fp);
                return SALUS_OBS_ERR_TAMPERED;
            }
            expected_prev = lhash;
            expected_seq++;
        }
        std::fseek(fp, 0, SEEK_END);

        auto sink = std::make_shared<AuditSink>();
        sink->path = p;
        sink->fp = fp;
        sink->seq = expected_seq - 1;
        sink->last_hash = expected_prev;

        for (std::size_t i = 0; i < st.audits.size(); ++i) {
            if (!st.audits[i]) {
                st.audits[i] = std::move(sink);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_OBS_ERR_FULL;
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
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSinks) return SALUS_OBS_ERR_NOT_FOUND;
    if (has_ctrl_or_pipe(actor) || has_ctrl_or_pipe(action) || has_ctrl_or_pipe(resource_id)) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (std::strlen(actor) > 256 || std::strlen(action) > 256 || std::strlen(resource_id) > 1024) {
        return SALUS_OBS_ERR_INVALID;
    }
    try {
        std::shared_ptr<AuditSink> sink;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            sink = st.audits[static_cast<std::size_t>(handle - 1)];
        }
        if (!sink || !sink->fp) return SALUS_OBS_ERR_NOT_FOUND;

        std::lock_guard<std::mutex> slock(sink->mu);
        const int64_t next_seq = sink->seq + 1;
        const uint64_t prev = sink->last_hash;
        const uint64_t next_hash = compute_record_hash(prev, next_seq, ts_ms, actor, action, resource_id);
        if (std::fprintf(sink->fp, "%lld|%lld|%s|%s|%s|%016llx|%016llx\n",
                         static_cast<long long>(next_seq),
                         static_cast<long long>(ts_ms),
                         actor,
                         action,
                         resource_id,
                         static_cast<unsigned long long>(prev),
                         static_cast<unsigned long long>(next_hash)) < 0) {
            return SALUS_OBS_ERR_IO;
        }
        if (std::fflush(sink->fp) != 0) {
            return SALUS_OBS_ERR_IO;
        }
#if defined(__unix__) || defined(__APPLE__)
        if (fsync(fileno(sink->fp)) != 0) {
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
    if (!path || !*path) return SALUS_OBS_ERR_INVALID;
    try {
        std::ifstream in(path);
        if (!in.is_open()) return SALUS_OBS_ERR_IO;

        std::string line;
        int64_t expected_seq = 1;
        uint64_t expected_prev = 0;
        int32_t count = 0;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            int64_t lseq = 0;
            int64_t lts = 0;
            unsigned long long lprev = 0;
            unsigned long long lhash = 0;
            char actor[128], action[128], res[256];
            if (std::sscanf(line.c_str(), "%lld|%lld|%127[^|]|%127[^|]|%255[^|]|%llx|%llx",
                            &lseq, &lts, actor, action, res, &lprev, &lhash) != 7) {
                return SALUS_OBS_ERR_TAMPERED;
            }
            if (lseq != expected_seq || static_cast<uint64_t>(lprev) != expected_prev) {
                return SALUS_OBS_ERR_TAMPERED;
            }
            const uint64_t recomputed = compute_record_hash(expected_prev, lseq, lts, actor, action, res);
            if (recomputed != static_cast<uint64_t>(lhash)) {
                return SALUS_OBS_ERR_TAMPERED;
            }
            expected_prev = recomputed;
            ++expected_seq;
            ++count;
        }
        return count;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_audit_close(int32_t handle) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSinks) return SALUS_OBS_ERR_NOT_FOUND;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    const auto idx = static_cast<std::size_t>(handle - 1);
    if (!st.audits[idx]) return SALUS_OBS_ERR_NOT_FOUND;
    st.audits[idx].reset();
    return SALUS_OBS_OK;
}

int32_t salus_rt_log_open(const char* path) {
    if (!path || !*path) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        const std::string p(path);
        if (path_used_by_audits_locked(st, p)) return SALUS_OBS_ERR_CHANNEL_COLLISION;

        auto sink = std::make_shared<OpLogSink>();
        sink->path = p;
        sink->writer = std::make_unique<kcenon::logger::file_writer>(p, true);

        for (std::size_t i = 0; i < st.logs.size(); ++i) {
            if (!st.logs[i]) {
                st.logs[i] = std::move(sink);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_OBS_ERR_FULL;
    } catch (...) {
        return SALUS_OBS_ERR_IO;
    }
}

int32_t salus_rt_log_write(int32_t handle, int32_t level, const char* component, const char* message) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSinks) return SALUS_OBS_ERR_NOT_FOUND;
    if (!component || !message || level < SALUS_LOG_INFO || level > SALUS_LOG_ERROR) {
        return SALUS_OBS_ERR_INVALID;
    }
    try {
        std::shared_ptr<OpLogSink> sink;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            sink = st.logs[static_cast<std::size_t>(handle - 1)];
        }
        if (!sink || !sink->writer) return SALUS_OBS_ERR_NOT_FOUND;

        int64_t redacted_now = 0;
        const std::string clean_msg = redact_message(message, redacted_now);
        if (redacted_now > 0) {
            sink->redactions.fetch_add(redacted_now, std::memory_order_relaxed);
        }

        const std::string formatted = std::string("[") + component + "] " + clean_msg;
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
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSinks) {
        return static_cast<int64_t>(SALUS_OBS_ERR_NOT_FOUND);
    }
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    const auto& sink = st.logs[static_cast<std::size_t>(handle - 1)];
    if (!sink) return static_cast<int64_t>(SALUS_OBS_ERR_NOT_FOUND);
    return sink->redactions.load(std::memory_order_relaxed);
}

int32_t salus_rt_log_close(int32_t handle) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxSinks) return SALUS_OBS_ERR_NOT_FOUND;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    const auto idx = static_cast<std::size_t>(handle - 1);
    if (!st.logs[idx]) return SALUS_OBS_ERR_NOT_FOUND;
    st.logs[idx].reset();
    return SALUS_OBS_OK;
}

int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta) {
    if (!name || !*name) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        st.counters[name] += delta;
        return SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_FULL;
    }
}

int64_t salus_rt_metric_counter_get(const char* name) {
    if (!name || !*name) return static_cast<int64_t>(SALUS_OBS_ERR_INVALID);
    try {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        auto it = st.counters.find(name);
        return (it == st.counters.end()) ? 0 : it->second;
    } catch (...) {
        return static_cast<int64_t>(SALUS_OBS_ERR_INVALID);
    }
}

int32_t salus_rt_metric_hist_observe_ms(const char* name, int64_t value_ms) {
    if (!name || !*name || value_ms < 0) return SALUS_OBS_ERR_INVALID;
    try {
        auto& st = state();
        auto res = st.profiler.record_sample(
            std::string(name),
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::milliseconds(value_ms)),
            true);
        return res.is_err() ? SALUS_OBS_ERR_FULL : SALUS_OBS_OK;
    } catch (...) {
        return SALUS_OBS_ERR_FULL;
    }
}

int64_t salus_rt_metric_hist_count(const char* name) {
    if (!name || !*name) return static_cast<int64_t>(SALUS_OBS_ERR_INVALID);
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
    if (!name || !*name) return static_cast<int64_t>(SALUS_OBS_ERR_INVALID);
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
