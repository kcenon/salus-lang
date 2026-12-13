#include "salus_rt_observability.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unistd.h>

namespace {
std::string sanitize_cstr(const uint8_t* data, size_t len) {
    std::string s(reinterpret_cast<const char*>(data), len);
    for (char& c : s) {
        if (c == '\0') c = '_';
    }
    return s;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;

    static const std::string base = "/tmp/salus_obs_fuzz_" + std::to_string(getpid());
    const std::string audit_path = base + ".audit.jsonl";
    const std::string log_path = base + ".ops.jsonl";
    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());

    size_t mid = size / 2;
    std::string a = sanitize_cstr(data, mid);
    std::string b = sanitize_cstr(data + mid, size - mid);
    int32_t level = static_cast<int32_t>(data[0] % 4);

    int32_t ah = salus_rt_audit_open(audit_path.c_str());
    if (ah >= 1) {
        (void)salus_rt_audit_append(ah, a.c_str(), "FUZZ_ACT", b.c_str(), 1700000000000LL);
        (void)salus_rt_audit_close(ah);
        (void)salus_rt_audit_verify_chain(audit_path.c_str());
    }

    int32_t lh = salus_rt_log_open(log_path.c_str());
    if (lh >= 1) {
        (void)salus_rt_log_write(lh, level, a.c_str(), b.c_str());
        (void)salus_rt_log_redaction_count(lh);
        (void)salus_rt_log_close(lh);
    }

    // Metrics path with bounded name.
    std::string mname = a.substr(0, 32);
    (void)salus_rt_metric_counter_inc(mname.c_str(), 1);
    (void)salus_rt_metric_counter_get(mname.c_str());
    (void)salus_rt_metric_hist_observe_ms(mname.c_str(), static_cast<int64_t>(data[0]));
    (void)salus_rt_metric_hist_count(mname.c_str());
    (void)salus_rt_metric_hist_max_ms(mname.c_str());

    std::remove(audit_path.c_str());
    std::remove(log_path.c_str());
    return 0;
}
