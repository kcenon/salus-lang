/* Internal shared declarations for the modularized Salus observability C99 shim.
 * Supports both unity builds (via observability_shim.c with SALUS_OBS_UNITY_BUILD)
 * and standalone per-TU C99 compilation.
 */
#ifndef SALUS_OBS_SHIM_INTERNAL_H
#define SALUS_OBS_SHIM_INTERNAL_H

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_observability.h"
#include "../../runtime/abi/salus_rt_sha256.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef SALUS_OBS_UNITY_BUILD
#define SALUS_OBS_INTERNAL static
#else
#define SALUS_OBS_INTERNAL
#endif

#define MAX_SINKS 64
#define MAX_METRICS 128
#define MAX_PATH_LEN SALUS_OBS_MAX_PATH_LEN
#define AUDIT_MAGIC "#SALUS_AUDIT_V2"
#define CHECKPOINT_MAGIC "#SALUS_AUDIT_CHECKPOINT_V1"
#define CHECKPOINT_DOMAIN "SALUS_AUDIT_CHECKPOINT_V1"

typedef struct {
    int in_use;
    int poisoned;
    uint32_t gen;
    FILE* fp;
    char path[MAX_PATH_LEN];
    int has_dev_ino;
    dev_t dev;
    ino_t ino;
    char last_hash[65];
    int64_t seq;
} AuditSink;



typedef struct {
    int in_use;
    uint32_t gen;
    FILE* fp;
    char path[MAX_PATH_LEN];
    int has_dev_ino;
    dev_t dev;
    ino_t ino;
    int64_t redactions;
} LogSink;

typedef struct {
    int in_use;
    char name[128];
    int64_t value;
} CounterEntry;

typedef struct {
    int in_use;
    char name[128];
    int64_t count;
    int64_t max_ms;
} HistEntry;


typedef struct {
    char* data;
    size_t len;
    size_t cap;
} ObsStrBuf;

typedef struct {
    size_t bs_run;
    char esc_q;
    size_t q_mult;
    size_t tail_bs;
    size_t tail_count;
    size_t unit_count;
    size_t last_unit_start;
    size_t after_open;
} EscQuoteSpec;

typedef struct {
    size_t bs_run;
    char quote;
    size_t q_mult;
    size_t tail_bs;
    size_t tail_count;
    size_t unit_count;
    size_t after_colon;
    const char* tag;
    int is_ssn;
} StructuredJsonKey;

#ifndef SALUS_OBS_UNITY_BUILD
extern AuditSink g_audits[MAX_SINKS];
extern LogSink g_logs[MAX_SINKS];
extern CounterEntry g_counters[MAX_METRICS];
extern HistEntry g_hists[MAX_METRICS];
extern pthread_mutex_t g_obs_mu;
#endif

SALUS_OBS_INTERNAL int32_t encode_obs_handle(int idx, uint32_t gen);
SALUS_OBS_INTERNAL LogSink* get_log_locked(int32_t handle);
SALUS_OBS_INTERNAL int file_has_audit_magic(const char* path);
SALUS_OBS_INTERNAL void normalize_obs_path(const char* in, char* out, size_t out_cap);
SALUS_OBS_INTERNAL int path_in_audit_sinks(const char* norm_path);
SALUS_OBS_INTERNAL int dev_ino_in_audit_sinks(dev_t dev, ino_t ino);
SALUS_OBS_INTERNAL int ci_starts_with(const char* p, size_t rem, const char* lit, size_t lit_len);
SALUS_OBS_INTERNAL int is_kr_rrn13_at(const char* msg, size_t n, size_t i);
SALUS_OBS_INTERNAL int is_ssn_at(const char* s, size_t n, size_t i);
SALUS_OBS_INTERNAL int is_rrn_dash_at(const char* s, size_t n, size_t i);
SALUS_OBS_INTERNAL int obs_buf_append(ObsStrBuf* b, const char* s, size_t n);
SALUS_OBS_INTERNAL int obs_buf_append_cstr(ObsStrBuf* b, const char* lit);
SALUS_OBS_INTERNAL int is_preceded_by_phi_letter(const char* s, size_t pos);
SALUS_OBS_INTERNAL int is_phi_apostrophe_inner(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_phi_stop_delim(char ch);
SALUS_OBS_INTERNAL size_t match_escaped_htab_unit(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL size_t match_auth_scheme_sep(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL size_t match_spaced_ssn_at(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_phi_next_field(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_phi_boundary_after_quote(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_phi_strict_outer_close(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL size_t match_escaped_ws_unit(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_hl7_start_boundary_at(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_restart_sensitive_field_at(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_escaped_ws_sensitive_at(const char* s, size_t n, size_t pos, size_t* checked_end);
SALUS_OBS_INTERNAL int is_hl7_outer_quote_close(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int is_closing_line_quote_at(const char* s, size_t n, size_t pos, char line_quote);
SALUS_OBS_INTERNAL int is_esc_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote);
SALUS_OBS_INTERNAL int is_esc_strict_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote);
SALUS_OBS_INTERNAL int is_kv_assignment_at(const char* s, size_t n, size_t pos, char line_quote,
                               size_t* esc_checked_end);
SALUS_OBS_INTERNAL size_t match_esc_quote_unit_at(const char* s, size_t n, size_t pos, size_t min_bs,
                                      int exact_bs, char esc_q, size_t q_mult,
                                      size_t tail_bs, size_t tail_count,
                                      int* out_extra_quotes);
SALUS_OBS_INTERNAL int parse_esc_quote_open_at(const char* s, size_t n, size_t i, char line_quote,
                                   int allow_apostrophe_after_letter, EscQuoteSpec* out);
SALUS_OBS_INTERNAL size_t skip_esc_ws_bounded(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int skip_esc_quote_nonclose_backslash_run(const char* s, size_t n, size_t pos,
                                               size_t bs_run, char esc_q, size_t q_mult,
                                               size_t tail_bs, size_t tail_count,
                                               size_t unit_count, char line_quote,
                                               int in_container, size_t* out_next);
SALUS_OBS_INTERNAL size_t skip_plain_quote_backslash_run(const char* s, size_t n, size_t pos,
                                             char active_q, size_t run, char line_quote);
SALUS_OBS_INTERNAL int is_after_delim_json_key(const char* s, size_t n, size_t pos);
SALUS_OBS_INTERNAL int match_structured_json_sensitive_key(const char* s, size_t n, size_t pos,
                                               char line_quote, StructuredJsonKey* out,
                                               size_t* esc_key_skip_end,
                                               size_t* plain_key_skip_end);
SALUS_OBS_INTERNAL int is_token_quote_close_at(const char* s, size_t n, size_t pos, char line_quote,
                                   size_t* esc_checked_end);
SALUS_OBS_INTERNAL int scan_and_redact_text(const char* msg, char** out_alloc, int64_t* out_count);
SALUS_OBS_INTERNAL int64_t count_sensitive_patterns(const char* msg);

#endif /* SALUS_OBS_SHIM_INTERNAL_H */
