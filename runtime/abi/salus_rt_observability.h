#ifndef SALUS_RT_OBSERVABILITY_H
#define SALUS_RT_OBSERVABILITY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for separated audit, operational log, and metrics C ABI (CL-04, CL-10). */
enum salus_obs_status {
    SALUS_OBS_OK = 0,
    SALUS_OBS_ERR_INVALID = -1,
    SALUS_OBS_ERR_IO = -2,
    SALUS_OBS_ERR_CHANNEL_COLLISION = -3,
    SALUS_OBS_ERR_TAMPERED = -4,
    SALUS_OBS_ERR_FULL = -5,
    SALUS_OBS_ERR_NOT_FOUND = -6,
    SALUS_OBS_ERR_NUL = -7
};

/* Cross-backend observability limits enforced by both standalone C99 and kcenon adapters. */
#define SALUS_OBS_MAX_PATH_LEN 1024
#define SALUS_OBS_MAX_HIST_MS 9223372036854LL

/* Log severity levels. */
enum salus_log_level {
    SALUS_LOG_INFO = 0,
    SALUS_LOG_WARN = 1,
    SALUS_LOG_ERROR = 2
};

/* Returns active observability backend name ("standalone-obs" or "kcenon::logger+monitoring"). */
const char* salus_rt_obs_backend_name(void);

/* Tamper-evident hash-chained audit channel (separate from operational logs by path & (st_dev, st_ino)).
 * actor, action, and resource_id must be non-empty, free of CR/LF/'|', and within 256/256/1024 bytes. */
int32_t salus_rt_audit_open(const char* path);
int32_t salus_rt_audit_append(
    int32_t handle,
    const char* actor,
    const char* action,
    const char* resource_id,
    int64_t ts_ms);
int32_t salus_rt_audit_verify_chain(const char* path);
/* External HMAC-SHA256-signed audit chain checkpoint anchored in separate storage (CL-54).
 * Writes `#SALUS_AUDIT_CHECKPOINT_V1\n<seq>|<head_hash_64>|<hmac_sha256_64>\n` (mode 0600, O_NOFOLLOW).
 * hmac_key_hex must be 32..256 even-length hex chars (16..128 bytes).
 * Returns SALUS_OBS_ERR_CHANNEL_COLLISION (-3) on path/(dev,ino) collision with audit/log channels,
 * SALUS_OBS_ERR_TAMPERED (-4) on MAC/format/prefix/tail-truncation failure, or SALUS_OBS_OK (0). */
int32_t salus_rt_audit_write_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex);
int32_t salus_rt_audit_verify_with_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex);
int32_t salus_rt_audit_close(int32_t handle);

/* Structured operational log channel with automatic PHI/token redaction (CL-04, CL-10). */
int32_t salus_rt_log_open(const char* path);
int32_t salus_rt_log_write(int32_t handle, int32_t level, const char* component, const char* message);
/* Returns total redacted sensitive pattern occurrences (PHI:, Bearer, SSN, RRN) for handle. */
int64_t salus_rt_log_redaction_count(int32_t handle);
int32_t salus_rt_log_close(int32_t handle);

/* Diagnostic metrics channel (counters and millisecond latency histograms). */
int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta);
int64_t salus_rt_metric_counter_get(const char* name);
int32_t salus_rt_metric_hist_observe_ms(const char* name, int64_t value_ms);
int64_t salus_rt_metric_hist_count(const char* name);
int64_t salus_rt_metric_hist_max_ms(const char* name);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_OBSERVABILITY_H */
